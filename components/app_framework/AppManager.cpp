/**
 * @file AppManager.cpp
 * @brief 应用程序生命周期与全局事件路由实现
 */

#include "AppManager.h"
#include "esp_log.h"
#include <cstring>

static const char *TAG = "APP_MANAGER";

namespace AppFramework {

esp_err_t AppManager::registerApp(std::shared_ptr<App> app) {
    if (!app) return ESP_ERR_INVALID_ARG;

    /* 同名注册会让 switchToApp() 的语义变成"切到第一个匹配的"，而菜单里
       会出现两个一样的条目。宁可拒绝，也不制造这种含糊。 */
    for (const auto &existing : m_apps) {
        if (strcmp(existing->getName(), app->getName()) == 0) {
            ESP_LOGE(TAG, "App 名称重复，拒绝注册: %s", app->getName());
            return ESP_ERR_INVALID_ARG;
        }
    }

    m_apps.push_back(app);
    ESP_LOGI(TAG, "App 已注册: %s", app->getName());
    return ESP_OK;
}

esp_err_t AppManager::beginEventRouting() {
    if (m_routing_started) {
        return ESP_OK;
    }

    static const uint32_t routed_events[] = {
        EVENT_UI_TOUCH_DOWN,
        EVENT_UI_TOUCH_MOVE,
        EVENT_UI_TOUCH_UP,
        EVENT_UI_TOUCH_LONG_PRESS,
        EVENT_KEY_BOOT_DOWN,
        EVENT_KEY_BOOT_UP,
        EVENT_KEY_BOOT_LONG,
        EVENT_UI_SWIPE_DOWN,
        EVENT_UI_SWIPE_RIGHT,
    };

    for (uint32_t event_id : routed_events) {
        esp_err_t err = event_bus_subscribe(event_id, onGlobalEvent, nullptr);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "订阅事件 0x%04X 失败: %s",
                     (unsigned)event_id, esp_err_to_name(err));
            return err;
        }
    }

    /* 闹钟事件不属于"触摸/按键/手势"的默认路由，但同样必须由管理器统一
       处理：触发时强制切到 ring，关闭后切回原界面。订阅放在这里，保证
       apps_register_all() 已经把所有 App 注册完毕。 */
    esp_err_t alarm_err = event_bus_subscribe(EVENT_TIMER_ALARM_FIRED,
                                              onTimerAlarmEvent, nullptr);
    if (alarm_err == ESP_OK) {
        alarm_err = event_bus_subscribe(EVENT_TIMER_ALARM_DISMISSED,
                                        onTimerAlarmEvent, nullptr);
    }
    if (alarm_err != ESP_OK) {
        ESP_LOGE(TAG, "订阅闹钟事件失败: %s", esp_err_to_name(alarm_err));
        return alarm_err;
    }

    m_routing_started = true;

    /* 默认界面是时钟主页；把它挂成挂起切换，等第一次 update() 执行。 */
    if (findApp(AppNames::HOME) != nullptr) {
        m_pending_app = AppNames::HOME;
    } else {
        ESP_LOGW(TAG, "未注册名为 \"%s\" 的 App——开机不会有默认界面",
                 AppNames::HOME);
    }

    ESP_LOGI(TAG, "全局事件路由已启动（触摸 / BOOT / 手势 / 闹钟）");
    return ESP_OK;
}

esp_err_t AppManager::switchToApp(const std::string &app_name) {
    std::shared_ptr<App> target = findApp(app_name);
    if (!target) {
        ESP_LOGE(TAG, "未找到 App: %s", app_name.c_str());
        return ESP_ERR_NOT_FOUND;
    }
    if (m_active_app == target) {
        return ESP_OK;   /* 已经在前台，不重复 destroy/init */
    }

    if (m_active_app) {
        m_active_app->destroy();
        m_active_app->m_state = AppState::DESTROYED;
        m_active_app.reset();
    }

    esp_err_t err = target->init();
    if (err != ESP_OK) {
        /* 画布或资源申请失败：不要留一个半初始化的 App 在前台。 */
        ESP_LOGE(TAG, "App 初始化失败: %s (%s)", app_name.c_str(), esp_err_to_name(err));
        target->m_state = AppState::UNINITIALIZED;
        return err;
    }

    target->m_state = AppState::RUNNING;
    m_active_app = target;
    ESP_LOGI(TAG, "已切换到 App: %s", app_name.c_str());
    return ESP_OK;
}

void AppManager::requestSwitchTo(const std::string &app_name) {
    if (findApp(app_name) == nullptr) {
        ESP_LOGW(TAG, "请求切换到未注册的 App，已忽略: %s", app_name.c_str());
        return;
    }
    if (m_active_app && app_name == m_active_app->getName() && m_pending_app.empty()) {
        return;   /* 已经在前台且没有别的挂起切换，避免无意义的 destroy/init */
    }
    m_pending_app = app_name;
}

std::shared_ptr<App> AppManager::findApp(const std::string &app_name) const {
    for (const auto &app : m_apps) {
        if (app_name == app->getName()) {
            return app;
        }
    }
    return nullptr;
}

std::string AppManager::activeAppName() const {
    return m_active_app ? std::string(m_active_app->getName()) : std::string();
}

esp_err_t AppManager::pauseCurrentApp() {
    if (!m_active_app || m_active_app->m_state != AppState::RUNNING) {
        return ESP_ERR_INVALID_STATE;
    }
    m_active_app->m_state = AppState::PAUSED;
    return ESP_OK;
}

esp_err_t AppManager::resumeCurrentApp() {
    if (!m_active_app || m_active_app->m_state != AppState::PAUSED) {
        return ESP_ERR_INVALID_STATE;
    }
    m_active_app->m_state = AppState::RUNNING;
    return ESP_OK;
}

void AppManager::applyPendingSwitch() {
    if (m_pending_app.empty()) {
        return;
    }
    /* 先取出来再切换：switchToApp() 失败时不要在下一帧无限重试同一次切换，
       否则一个画布申请失败的 App 会让主循环持续打日志。 */
    std::string target = m_pending_app;
    m_pending_app.clear();
    esp_err_t err = switchToApp(target);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "挂起的应用切换失败: %s", target.c_str());
    }
}

void AppManager::update() {
    applyPendingSwitch();

    if (m_active_app && m_active_app->getState() == AppState::RUNNING) {
        m_active_app->update();
        m_active_app->draw();
    }
}

void AppManager::onGlobalEvent(const event_message_t *event_msg, void *user_ctx) {
    (void)user_ctx;
    getInstance().handleGlobalEvent(event_msg);
}

void AppManager::onTimerAlarmEvent(const event_message_t *event_msg, void *user_ctx) {
    (void)user_ctx;
    getInstance().handleTimerAlarmEvent(event_msg);
}

void AppManager::handleTimerAlarmEvent(const event_message_t *event_msg) {
    if (event_msg == nullptr) {
        return;
    }

    const std::string active = activeAppName();

    if (event_msg->event_id == EVENT_TIMER_ALARM_FIRED) {
        if (active == AppNames::RING) {
            /* 已经覆盖着响铃界面：不要用 "ring" 覆盖记住的返回目标，
               也不要重复销毁/重建界面。 */
            return;
        }
        /* 记住响铃前是谁在前台；空串表示开机尚未切换过，关闭后回 home。
           事件可能由 TimerService 的任务发布，这里只写字符串，真正的
           切换在下一帧 update() 里完成（与 BOOT 事件相同）。 */
        m_ring_return_app = active;
        requestSwitchTo(AppNames::RING);
        return;
    }

    if (event_msg->event_id == EVENT_TIMER_ALARM_DISMISSED) {
        if (active != AppNames::RING) {
            return;
        }
        const std::string target = m_ring_return_app.empty()
                                       ? std::string(AppNames::HOME)
                                       : m_ring_return_app;
        m_ring_return_app.clear();
        requestSwitchTo(target);
    }
}

void AppManager::handleGlobalEvent(const event_message_t *event_msg) {
    if (event_msg == nullptr) {
        return;
    }

    /* 0. BOOT 长按独立于前台 App 处理：它是全局的"回到主界面"。
       短按由各 App 拿去做开始/暂停/计次，若没有这条逃逸路径，进了倒计时这类
       把 BOOT 全部消费掉的界面就没有鼠标、没有返回键可用——这正是实机验证时
       暴露的问题。长按处理完，紧跟的那次 BOOT_UP 必须被吞掉，否则会在主页上
       又被当成一次短按打开菜单。 */
    if (event_msg->event_id == EVENT_KEY_BOOT_UP && m_boot_long_consumed) {
        m_boot_long_consumed = false;
        return;
    }
    if (event_msg->event_id == EVENT_KEY_BOOT_LONG) {
        m_boot_long_consumed = true;
        const std::string active = activeAppName();
        if (active == AppNames::RING) {
            /* 响铃界面是模态的：长按不回主界面。否则铃声还在响、界面已经
               切走，用户既看不到也关不掉，只能等下一次闹钟事件。
               关闭方式只有两个：Dismiss 按钮与短按 BOOT。 */
            ESP_LOGI(TAG, "响铃中忽略 BOOT 长按（先关闭闹钟）");
            return;
        }
        if (active != AppNames::HOME) {
            ESP_LOGI(TAG, "BOOT 长按：回到主界面");
            requestSwitchTo(AppNames::HOME);
        }
        return;
    }

    /* 1. 前台 App 优先。它说"我处理了"，就不再走默认路由。 */
    if (m_active_app && m_active_app->getState() == AppState::RUNNING) {
        if (m_active_app->onEvent(event_msg)) {
            return;
        }
    }

    /* 2. 默认导航路由。只认三个约定名称，不 include 任何具体 App 的头文件；
       目标没注册时 requestSwitchTo() 只打一条警告。 */
    const std::string active = activeAppName();

    switch (event_msg->event_id) {
        case EVENT_KEY_BOOT_UP:
            /* 主页短按 = 打开应用菜单；别的界面短按 = 回主页。
               用 BOOT 做暂停/计次的 App 会在第 1 步消费掉它。
               导航放在"松开"而不是"按下"，是为了让长按不被误判成一次短按。 */
            if (active == AppNames::HOME) {
                requestSwitchTo(AppNames::MENU);
            } else {
                requestSwitchTo(AppNames::HOME);
            }
            break;

        case EVENT_UI_SWIPE_DOWN:
            /* 从顶部下拉 = 控制中心。控制中心自己消费该手势时可以借此关闭。 */
            if (active != AppNames::CONTROL) {
                requestSwitchTo(AppNames::CONTROL);
            }
            break;

        case EVENT_UI_SWIPE_RIGHT:
            /* 横向右滑 = 返回主界面。原来是"从底部上滑"，改成右滑是因为上滑
               落在音乐列表、滚轮这些可以纵向拖动的控件上会互相抢手势。
               带水平拖动的界面（控制中心滑条）必须在前台 App 里消费该事件。 */
            if (active != AppNames::HOME) {
                requestSwitchTo(AppNames::HOME);
            }
            break;

        default:
            /* 触摸点事件没有默认语义：App 不消费就什么也不发生。 */
            break;
    }
}

} // namespace AppFramework
