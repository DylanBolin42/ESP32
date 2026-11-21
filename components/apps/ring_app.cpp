/**
 * @file ring_app.cpp
 * @brief 闹钟响铃覆盖界面实现
 *
 * @details
 * 界面是静态的：进入时一次性画好，update()/draw() 不再改对象。关闭动作
 * 走 TimerService 的 dismiss：服务在锁外发布 EVENT_TIMER_ALARM_DISMISSED，
 * AppManager 的订阅回调把"切回哪个 App"记成一次挂起切换，真正的切换发生
 * 在下一帧（与 BOOT 事件的处理方式一致）。
 */

#include "RingApp.h"

#include <cstdio>
#include <cstring>

#include "AppManager.h"
#include "board_config.h"
#include "esp_log.h"

static const char *TAG = "RING_APP";

namespace Apps {

/* ---- 布局（屏幕 368 × 448） ---- */
constexpr int32_t RING_TITLE_Y  = 92;
constexpr int32_t RING_TIME_Y   = 164;
constexpr int32_t RING_SOUND_Y  = 244;
constexpr int32_t RING_BTN_X    = 84;
constexpr int32_t RING_BTN_Y    = 304;
constexpr int32_t RING_BTN_W    = 200;
constexpr int32_t RING_BTN_H    = 72;
constexpr int32_t RING_HINT_Y   = 404;
constexpr uint32_t RING_BG_COLOR = 0x111827;

esp_err_t RingApp::init() {
    m_canvas = ui_service_create_app_canvas(getName());
    if (m_canvas == nullptr) {
        ESP_LOGE(TAG, "申请画布失败");
        return ESP_FAIL;
    }

    m_touch_valid = false;
    if (build_ui() != ESP_OK) {
        ESP_LOGE(TAG, "构建响铃界面失败");
        destroy();
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t RingApp::build_ui() {
    if (m_canvas == nullptr) {
        return ESP_FAIL;
    }

    esp_err_t err = ui_draw_reset(m_canvas);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "清空画布失败: %s", esp_err_to_name(err));
    }

    ui_rect_t bg{};
    bg.x = 0;
    bg.y = 0;
    bg.w = BOARD_LCD_WIDTH;
    bg.h = BOARD_LCD_HEIGHT;
    bg.radius = 0;
    bg.color = RING_BG_COLOR;
    bg.opacity = 255;
    m_bg = ui_draw_rect(m_canvas, &bg);
    if (m_bg == nullptr) {
        return ESP_FAIL;
    }

    const int32_t center_x = BOARD_LCD_WIDTH / 2;

    m_title = TimerUi::make_label(m_canvas, center_x, RING_TITLE_Y, UI_FONT_HUGE,
                                  UI_ALIGN_CENTER, TimerUi::kColorDanger, "Alarm");
    if (m_title == nullptr) {
        return ESP_FAIL;
    }

    /* 时间与铃声来自"等待关闭"的那个闹钟；理论上 init() 时一定存在，
       取不到时也要画出可关闭的界面，而不是留一张空白画布。 */
    uint8_t index = timer_service_alarm_ringing_index();
    timer_alarm_t config{};
    const bool has_alarm =
        (index < TIMER_SERVICE_ALARM_COUNT) &&
        (timer_service_alarm_get(index, &config) == ESP_OK);

    char time_text[8];
    char ring_text[64];
    if (has_alarm) {
        TimerUi::format_alarm_time(config.hours, config.minutes, time_text,
                                   sizeof(time_text));
        TimerUi::ringtone_display_name(config.ringtone, ring_text, sizeof(ring_text));
    } else {
        TimerUi::copy_fit(time_text, sizeof(time_text), "--:--");
        TimerUi::copy_fit(ring_text, sizeof(ring_text), "Default");
    }

    m_time_label = TimerUi::make_label(m_canvas, center_x, RING_TIME_Y, UI_FONT_HUGE,
                                       UI_ALIGN_CENTER, TimerUi::kColorText, time_text);
    m_ring_label = TimerUi::make_label(m_canvas, center_x, RING_SOUND_Y, UI_FONT_BODY,
                                       UI_ALIGN_CENTER, TimerUi::kColorMuted, ring_text);
    if (m_time_label == nullptr || m_ring_label == nullptr) {
        return ESP_FAIL;
    }

    if (TimerUi::make_button(m_canvas, &m_dismiss, RING_BTN_X, RING_BTN_Y, RING_BTN_W,
                             RING_BTN_H, TimerUi::kColorDanger, "Dismiss",
                             UI_FONT_BODY) != ESP_OK) {
        return ESP_FAIL;
    }

    m_hint = TimerUi::make_label(m_canvas, center_x, RING_HINT_Y, UI_FONT_SMALL,
                                 UI_ALIGN_CENTER, TimerUi::kColorMuted,
                                 "Tap Dismiss or press BOOT");
    if (m_hint == nullptr) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

void RingApp::update() {
    /* 静态界面：没有每帧逻辑。 */
}

void RingApp::draw() {
    /* 对象由 ui_draw 保留模式维护，无需逐帧重画。 */
}

bool RingApp::onEvent(const event_message_t *event_msg) {
    if (event_msg == nullptr) {
        return false;
    }

    ui_touch_payload_t touch{};

    switch (event_msg->event_id) {
        case EVENT_UI_TOUCH_DOWN:
        case EVENT_UI_TOUCH_MOVE:
            if (TimerUi::read_touch_payload(event_msg, &touch)) {
                m_touch_x = touch.x;
                m_touch_y = touch.y;
                m_touch_valid = true;
            }
            return true;

        case EVENT_UI_TOUCH_UP:
            if (TimerUi::read_touch_payload(event_msg, &touch) && m_touch_valid) {
                m_touch_valid = false;
                if (m_dismiss.contains(m_touch_x, m_touch_y)) {
                    dismiss();
                }
            }
            m_touch_valid = false;
            return true;
        case EVENT_KEY_BOOT_UP:
            /* 短按 BOOT = Dismiss。长按由 AppManager 当作"回主界面"处理，
               它会在事件到达本 App 之前就切走，这里不用管。 */
            dismiss();
            return true;

        case EVENT_KEY_BOOT_DOWN:
        case EVENT_KEY_BOOT_LONG:
            return true;

        case EVENT_UI_SWIPE_RIGHT:
        case EVENT_UI_SWIPE_DOWN:
            /* 响铃界面覆盖所有界面：消费返回手势与下拉手势，避免用户
               在闹钟还在响时误切走。关闭只走 Dismiss / BOOT。 */
            return true;

        default:
            return false;
    }
}

void RingApp::dismiss() {
    esp_err_t err = timer_service_alarm_dismiss(0xFF);
    if (err != ESP_OK) {
        /* 正常路径下服务一定还在"等待关闭"状态；万一已被其它路径清掉，
           DISMISSED 事件不会发布，AppManager 也就不会切回去。为了不把
           用户困在响铃页，这里直接请求回主界面。 */
        ESP_LOGW(TAG, "关闭闹钟失败(%s)，直接返回主界面", esp_err_to_name(err));
        AppFramework::AppManager::getInstance().requestSwitchTo(
            AppFramework::AppNames::HOME);
        return;
    }
    /* 成功时由 EVENT_TIMER_ALARM_DISMISSED 触发 AppManager 切回原界面。 */
}

void RingApp::destroy() {
    if (m_canvas != nullptr) {
        esp_err_t err = ui_service_destroy_app_canvas(m_canvas);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "销毁画布失败: %s", esp_err_to_name(err));
        }
        m_canvas = nullptr;
    }

    m_bg = nullptr;
    m_title = nullptr;
    m_time_label = nullptr;
    m_ring_label = nullptr;
    m_hint = nullptr;
    m_dismiss = TimerUi::Button{};
    m_touch_valid = false;
}

}  // namespace Apps
