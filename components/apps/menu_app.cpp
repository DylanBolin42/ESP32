/**
 * @file menu_app.cpp
 * @brief 应用菜单实现：按注册表枚举、两列网格、触摸切换
 *
 * @details
 * 条目来源是 `AppManager::getApps()`，不是一份手写清单——别的分支注册新
 * App 后菜单自动包含它。界面静态：只在 init() 里创建一次，update()/draw()
 * 不做任何绘制工作。
 */

#include "MenuApp.h"

#include <cstring>

#include "AppManager.h"
#include "board_config.h"
#include "event_bus.h"
#include "services/ui_events.h"
#include "esp_log.h"

static const char *TAG = "MENU_APP";

namespace {

constexpr int32_t kWidth  = BOARD_LCD_WIDTH;

/* 两列网格布局；4 行 × 2 列刚好落在 448 px 高度内。 */
constexpr int32_t kMargin   = 16;
constexpr int32_t kGap      = 12;
constexpr int32_t kItemH    = 84;
constexpr int32_t kItemW    = (kWidth - 2 * kMargin - kGap) / 2;
constexpr int32_t kGridTop  = 64;
constexpr int32_t kTitleY   = 18;
constexpr int     kMaxItems = 8;

constexpr uint32_t kColorBackground = 0x1E2A38;
constexpr uint32_t kColorTitle      = 0xFFFFFF;
constexpr uint32_t kColorLabel      = 0xFFFFFF;

/**
 * @brief 在画布上创建一段居中对齐的文本
 *
 * @details
 * 传入参数：
 *   - canvas: [in] App 画布
 *   - x / y: [in] 锚点坐标
 *   - font: [in] 字号
 *   - color: [in] 颜色
 *   - text: [in] 文本
 * 做哪些处理：组装 ui_text_t 后调用 ui_draw_text()；失败只告警。
 * 返回哪些值：文本对象句柄，失败为 NULL
 */
ui_item_handle_t add_centered_text(ui_canvas_handle_t canvas, int32_t x, int32_t y,
                                   ui_font_t font, uint32_t color, const char *text) {
    ui_text_t t = {};
    t.x     = x;
    t.y     = y;
    t.font  = font;
    t.align = UI_ALIGN_CENTER;
    t.color = color;

    ui_item_handle_t item = ui_draw_text(canvas, &t, text);
    if (item == nullptr) {
        ESP_LOGW(TAG, "创建文本失败: %s", (text != nullptr) ? text : "(null)");
    }
    return item;
}

} // namespace

namespace Apps {

const char *MenuApp::getName() const {
    return AppFramework::AppNames::MENU;
}

const char *MenuApp::display_name(const char *app_name) {
    static const struct {
        const char *id;
        const char *label;
    } kNames[] = {
        {"home",    "Clock"},
        {"menu",    "Apps"},
        {"control", "Control"},
        {"timers",  "Timers"},
        {"audio",   "Music"},
    };

    if (app_name == nullptr) {
        return "";
    }
    for (const auto &entry : kNames) {
        if (strcmp(entry.id, app_name) == 0) {
            return entry.label;
        }
    }
    /* 未知名称（其它分支新注册的 App）直接显示注册名，不隐藏它。 */
    return app_name;
}

esp_err_t MenuApp::init() {
    m_entries.clear();

    m_canvas = ui_service_create_app_canvas(getName());
    if (m_canvas == nullptr) {
        ESP_LOGE(TAG, "申请画布失败，应用菜单无法显示");
        return ESP_FAIL;
    }

    esp_err_t err = ui_draw_reset(m_canvas);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "清空画布失败: %s", esp_err_to_name(err));
    }

    add_centered_text(m_canvas, kWidth / 2, kTitleY, UI_FONT_TITLE,
                      kColorTitle, "Applications");

    int drawn = 0;
    for (const auto &app : AppFramework::AppManager::getInstance().getApps()) {
        const char *name = (app != nullptr) ? app->getName() : nullptr;
        if (name == nullptr || name[0] == '\0') {
            continue;
        }
        /* 跳过自己；控制中心由下拉手势打开，不属于应用菜单条目；
           "ring" 是闹钟触发时的整屏覆盖界面，也不是用户可点的入口。 */
        if (strcmp(name, getName()) == 0 ||
            strcmp(name, AppFramework::AppNames::CONTROL) == 0 ||
            strcmp(name, AppFramework::AppNames::RING) == 0) {
            continue;
        }

        if (drawn >= kMaxItems) {
            ESP_LOGW(TAG, "菜单条目超过 %d 个，其余 App 本屏不显示", kMaxItems);
            break;
        }

        const int col = drawn % 2;
        const int row = drawn / 2;
        const int32_t x = kMargin + col * (kItemW + kGap);
        const int32_t y = kGridTop + row * (kItemH + kGap);

        ui_rect_t box = {x, y, kItemW, kItemH, 16, kColorBackground, 255};
        if (ui_draw_rect(m_canvas, &box) == nullptr) {
            ESP_LOGW(TAG, "创建菜单条目背景失败: %s", name);
        }
        add_centered_text(m_canvas, x + kItemW / 2, y + 28, UI_FONT_BODY,
                          kColorLabel, display_name(name));

        m_entries.push_back(Entry{std::string(name), x, y, kItemW, kItemH});
        ++drawn;
    }

    ESP_LOGI(TAG, "应用菜单已生成，共 %d 个条目", drawn);
    return ESP_OK;
}

void MenuApp::update() {
    /* 静态界面，无逻辑更新。 */
}

void MenuApp::draw() {
    /* 对象由 ui_draw 保留模式维护，无需逐帧重画。 */
}

bool MenuApp::onEvent(const event_message_t *event_msg) {
    if (event_msg == nullptr) {
        return false;
    }

    auto &mgr = AppFramework::AppManager::getInstance();

    switch (event_msg->event_id) {
        case EVENT_KEY_BOOT_UP:
            /* 菜单里 BOOT 短按 = 回主页，并消费事件，避免默认路由再切一次。
               用"松开"是为了不与长按（AppManager 用它回主界面）冲突。 */
            mgr.requestSwitchTo(AppFramework::AppNames::HOME);
            return true;

        case EVENT_UI_TOUCH_DOWN: {
            if (event_msg->data == nullptr ||
                event_msg->data_len < sizeof(ui_touch_payload_t)) {
                return false;
            }
            /* 载荷只在本次回调期间有效，先拷走坐标。 */
            ui_touch_payload_t p = {};
            memcpy(&p, event_msg->data, sizeof(p));

            for (const auto &entry : m_entries) {
                if (p.x >= entry.x && p.x < entry.x + entry.w &&
                    p.y >= entry.y && p.y < entry.y + entry.h) {
                    mgr.requestSwitchTo(entry.name);
                    return true;
                }
            }

            /* 点空白处 = 回主页。 */
            mgr.requestSwitchTo(AppFramework::AppNames::HOME);
            return true;
        }

        case EVENT_UI_TOUCH_MOVE:
        case EVENT_UI_TOUCH_UP:
            return true;

        default:
            return false;
    }
}

void MenuApp::destroy() {
    if (m_canvas != nullptr) {
        esp_err_t err = ui_service_destroy_app_canvas(m_canvas);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "销毁画布失败: %s", esp_err_to_name(err));
        }
    }
    m_canvas = nullptr;
    m_entries.clear();
}

} // namespace Apps
