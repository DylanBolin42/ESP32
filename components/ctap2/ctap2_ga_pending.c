/**
 * @file ctap2_ga_pending.c
 * @brief authenticatorGetNextAssertion 状态机的实现
 *
 * @details
 * 单任务假设与失效条件见头文件说明。本文件不做任何 I/O，也不读时钟：
 * 时刻由调用方传入，所以"超时"这条分支可以在宿主机上一行代码就跑到。
 */

#include "ctap2_ga_pending.h"

#include <string.h>

/** 待取状态。静态的理由见头文件：CTAPHID 层保证同一时刻只有一个在途请求。 */
static ctap2_ga_pending_t s_pending;

void ctap2_ga_pending_clear(void) {
    /* 整体清零：cred_ids 是凭据标识，不能留在内存里 */
    volatile uint8_t *v = (volatile uint8_t *)&s_pending;
    for (size_t i = 0; i < sizeof(s_pending); i++) {
        v[i] = 0;
    }
}

void ctap2_ga_pending_arm(const ctap2_ga_pending_t *p, int64_t now_us) {
    if (p == NULL) {
        ctap2_ga_pending_clear();
        return;
    }

    /* 只有一条时平台没有"下一条"可取，建立状态只会让它多拿到一个 NOT_ALLOWED。
       直接不建立，调用方也就不会宣告 numberOfCredentials。 */
    if (!p->active || p->count < 2 || p->count > CTAP2_MAX_PENDING_ASSERTIONS) {
        ctap2_ga_pending_clear();
        return;
    }

    s_pending = *p;
    s_pending.active      = true;
    s_pending.next        = p->next;
    s_pending.deadline_us = now_us + CTAP2_GA_PENDING_TIMEOUT_US;

    /* next 必须落在已填写的区间内，否则这条状态从建立的瞬间就是坏的 */
    if (s_pending.next >= s_pending.count) {
        ctap2_ga_pending_clear();
    }
}

/**
 * @brief 判断待取状态是否仍然有效（顺带处理超时）
 * 内部工具：超时即清空并返回 false。
 */
static bool pending_alive(int64_t now_us) {
    if (!s_pending.active) {
        return false;
    }
    if (now_us >= s_pending.deadline_us) {
        ctap2_ga_pending_clear();
        return false;
    }
    return true;
}

bool ctap2_ga_pending_get(int64_t now_us, ctap2_ga_pending_t *out) {
    if (out == NULL) {
        return false;
    }
    if (!pending_alive(now_us)) {
        return false;
    }
    *out = s_pending;
    return true;
}

bool ctap2_ga_pending_take_next(int64_t now_us, uint8_t out_cred_id[16]) {
    if (out_cred_id == NULL) {
        return false;
    }
    if (!pending_alive(now_us)) {
        return false;
    }
    if (s_pending.next >= s_pending.count) {
        ctap2_ga_pending_clear();
        return false;
    }

    memcpy(out_cred_id, s_pending.cred_ids[s_pending.next], 16);
    s_pending.next++;

    /* 取走最后一条后立刻失效：不能让平台在取完之后再拿到一条，
       否则一次早已结束的操作还能继续产出签名。 */
    if (s_pending.next >= s_pending.count) {
        ctap2_ga_pending_clear();
    }

    return true;
}
