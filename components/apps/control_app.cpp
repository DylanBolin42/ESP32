/**
 * @file control_app.cpp
 * @brief 下拉控制中心应用实现（亮度 / 音量 / 电池 / 蓝牙）
 *
 * @details
 * 线程纪律：本文件的所有 ui_draw_* 调用都发生在 init()/update()/draw() 里，
 * 而这三个入口只由主任务经 AppManager 调用。onEvent() 虽然在 event_bus 的
 * 同步分发中执行，但发布方 ui_input_poll() 同样在主任务上，因此它只改状态
 * 与调用服务，不直接碰绘制对象——脏标志由下一帧 update() 消费。
 *
 * 蓝牙功能是本 App 的第二个视图：面板里的 Bluetooth 行切到全屏蓝牙页，
 * 页面里的蓝牙状态每帧经服务层轮询（服务内部每秒节流），只在状态变化时
 * 就地更新文本或刷新列表，不在 update() 路径上重建界面。
 */

#include "ControlApp.h"

#include <cstdio>
#include <cstring>

#include "AppManager.h"
#include "board_config.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "services/BatteryService.h"
#include "services/BleService.h"
#include "services/DeviceService.h"
#include "services/SettingsService.h"
#include "services/ui_events.h"

static const char *TAG = "CONTROL_APP";

namespace {

/** NVS 键名；命名空间由 SettingsService 固定为 "settings"。 */
constexpr const char *KEY_BRIGHTNESS = DEVICE_SERVICE_KEY_BRIGHTNESS;
constexpr const char *KEY_VOLUME     = DEVICE_SERVICE_KEY_VOLUME;

/**
 * @brief 把当前亮度与音量写入 NVS
 *
 * @details
 * 传入参数：
 *   - brightness: [in] 当前亮度百分比
 *   - volume: [in] 当前音量百分比
 * 做哪些处理：两个值都会尝试写入，即使前一个失败也不跳过后一个；
 *             失败只警告——设置没保存不该影响当前界面的操作。
 * 返回哪些值：无
 */
void save_values(uint8_t brightness, uint8_t volume) {
    esp_err_t err = settings_service_set_u8(KEY_BRIGHTNESS, brightness);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "保存亮度失败: %s", esp_err_to_name(err));
    }
    err = settings_service_set_u8(KEY_VOLUME, volume);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "保存音量失败: %s", esp_err_to_name(err));
    }
}

/* ---- 布局（像素） ---- */
constexpr int32_t PANEL_H            = 400;  /**< 控制面板高度；下方留出关闭区 */
constexpr int32_t TRACK_X            = 24;   /**< 滑条轨道左端 */
constexpr int32_t TRACK_W            = BOARD_LCD_WIDTH - 2 * TRACK_X;
constexpr int32_t TRACK_H            = 12;   /**< 滑条轨道高度 */
constexpr int32_t TRACK_RADIUS       = 6;
constexpr int32_t BRIGHTNESS_TRACK_Y = 148;  /**< 亮度轨道顶部 y */
constexpr int32_t VOLUME_TRACK_Y     = 258;  /**< 音量轨道顶部 y */

/** 命中滑条时允许的纵向容差：手指比 12 px 的轨道粗得多 */
constexpr int32_t SLIDER_HIT_TOL_Y   = 24;
/** 起拖时允许的横向容差 */
constexpr int32_t SLIDER_HIT_TOL_X   = 12;

/* ---- 面板里的蓝牙入口 ---- */
constexpr int32_t BT_ROW_X      = 24;
constexpr int32_t BT_ROW_Y      = 352;
constexpr int32_t BT_ROW_W      = 320;
constexpr int32_t BT_ROW_H      = 40;
constexpr int32_t BT_ROW_RADIUS = 10;

/* ---- 蓝牙全屏页布局 ---- */
constexpr int32_t BLE_TITLE_Y    = 20;   /**< 页面标题 */
constexpr int32_t BLE_STATUS_Y   = 54;   /**< 状态行（Off/Scanning/Connecting...） */
constexpr int32_t BLE_NAME_Y     = 80;   /**< 已连接设备名 */
constexpr int32_t BLE_BTN_Y      = 100;  /**< Scan/Stop 与 Disconnect 的顶边 */
constexpr int32_t BLE_BTN_H      = 40;
constexpr int32_t BLE_SCAN_X     = 24;
constexpr int32_t BLE_SCAN_W     = 140;
constexpr int32_t BLE_DISC_X     = 184;
constexpr int32_t BLE_DISC_W     = 140;
constexpr int32_t BLE_LIST_X     = 8;
constexpr int32_t BLE_LIST_Y     = 150;
constexpr int32_t BLE_LIST_W     = 280;
constexpr int32_t BLE_LIST_H     = 240;
constexpr int32_t BLE_ROW_H      = 48;
constexpr int32_t BLE_VISIBLE    = 5;    /**< 240 / 48 = 5 行 */
constexpr int32_t BLE_BACK_X     = 296;
constexpr int32_t BLE_BACK_Y     = 150;
constexpr int32_t BLE_BACK_W     = 64;
constexpr int32_t BLE_BACK_H     = 48;
constexpr int32_t BLE_HINT_Y     = 402;

/** 蓝牙页刷新设备快照的间隔（毫秒）；服务层也已节流，这里再兜底 */
constexpr uint32_t BLE_DEVICE_REFRESH_MS = 1000;

/* ---- 配色（与 ui_prompt.c 保持一致） ---- */
constexpr uint32_t COLOR_PANEL  = 0x000000;
constexpr uint32_t COLOR_TEXT   = 0xFFFFFF;
constexpr uint32_t COLOR_MUTED  = 0x9CA3AF;
constexpr uint32_t COLOR_ACCENT = 0x3B82F6;
constexpr uint32_t COLOR_TRACK  = 0x1F2937;
constexpr uint32_t COLOR_ROW    = 0x171A20;  /**< 蓝牙设备行底色 */
constexpr uint32_t COLOR_BUTTON = 0x26303A;  /**< 次级按钮底色 */

/** 电池状态的刷新间隔：PMIC 走 I2C，不该每帧都读 */
constexpr uint32_t BATTERY_REFRESH_MS = 1000;

/**
 * @brief 构造一个填充矩形描述
 *
 * @details
 * 传入参数：
 *   - x / y / w / h: [in] 几何
 *   - radius: [in] 圆角半径
 *   - color: [in] 0xRRGGBB
 * 做哪些处理：opacity 固定为不透明（255）。
 * 返回哪些值：ui_rect_t 描述
 */
ui_rect_t makeRect(int32_t x, int32_t y, int32_t w, int32_t h,
                   int32_t radius, uint32_t color) {
    ui_rect_t r = {};
    r.x       = x;
    r.y       = y;
    r.w       = w;
    r.h       = h;
    r.radius  = radius;
    r.color   = color;
    r.opacity = 255;
    return r;
}

/**
 * @brief 构造一个文本描述
 *
 * @details
 * 传入参数：
 *   - x / y: [in] 锚点与顶部位置
 *   - font: [in] 字号
 *   - align: [in] 对齐方式
 *   - color: [in] 0xRRGGBB
 * 做哪些处理：只填结构体，不创建对象。
 * 返回哪些值：ui_text_t 描述
 */
ui_text_t makeText(int32_t x, int32_t y, ui_font_t font,
                   ui_align_t align, uint32_t color) {
    ui_text_t t = {};
    t.x     = x;
    t.y     = y;
    t.font  = font;
    t.align = align;
    t.color = color;
    return t;
}

/**
 * @brief 把 0–100 的百分比格式化成 "87%" 文本
 *
 * @details
 * 传入参数：
 *   - buf / len: [out] 输出缓冲
 *   - value: [in] 百分比
 * 做哪些处理：snprintf 写入 NUL 结尾文本。
 * 返回哪些值：无
 */
void formatPercent(char *buf, size_t len, uint8_t value) {
    snprintf(buf, len, "%u%%", (unsigned)value);
}

/**
 * @brief 就地更新滑条已填充部分
 *
 * @details
 * 传入参数：
 *   - item: [in] 填充矩形句柄
 *   - track_y: [in] 轨道顶部 y
 *   - value: [in] 0–100 百分比
 * 做哪些处理：只改几何，不销毁重建对象；宽度为 0 时圆角同步收到 0。
 * 返回哪些值：
 *   - ESP_OK: 更新成功
 *   - ESP_ERR_INVALID_ARG / ESP_ERR_INVALID_STATE: 句柄无效或对象已销毁
 */
esp_err_t updateFill(ui_item_handle_t item, int32_t track_y, uint8_t value) {
    if (item == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    int32_t w = (TRACK_W * static_cast<int32_t>(value)) / 100;
    int32_t radius = (w < TRACK_H) ? (w / 2) : TRACK_RADIUS;
    ui_rect_t r = makeRect(TRACK_X, track_y, w, TRACK_H, radius, COLOR_ACCENT);
    return ui_draw_rect_update(item, &r);
}

/**
 * @brief 从事件载荷里拷出触摸坐标
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件消息
 *   - x / y: [out] 拷贝出的屏幕坐标
 * 做哪些处理：校验载荷长度后立即拷贝。event_bus 的载荷指针只在回调期间
 *            有效，**绝不允许**把指针留到回调之外。
 * 返回哪些值：
 *   - true: 载荷有效，坐标已写出
 *   - false: 载荷为空或长度不足
 */
bool readTouch(const event_message_t *event_msg, int32_t *x, int32_t *y) {
    if (event_msg->data == nullptr ||
        event_msg->data_len < sizeof(ui_touch_payload_t)) {
        return false;
    }
    const ui_touch_payload_t *p =
        static_cast<const ui_touch_payload_t *>(event_msg->data);
    *x = p->x;
    *y = p->y;
    return true;
}

}  // namespace

namespace Apps {

const char *ControlApp::getName() const {
    /* 必须与 AppNames::CONTROL 完全一致，否则 AppManager 的默认路由找不到本 App。 */
    return AppFramework::AppNames::CONTROL;
}

esp_err_t ControlApp::init() {
    m_canvas = ui_service_create_app_canvas(getName());
    if (m_canvas == nullptr) {
        ESP_LOGE(TAG, "申请 App 画布失败");
        return ESP_FAIL;
    }

    /* 用户保存的值已由服务装配点（services_init_all）读回并下发，
       本 App 只负责在交互结束时落盘。 */
    m_brightness        = device_service_get_brightness();
    m_volume            = device_service_get_volume();

    /* 每次进入控制中心都从面板开始；上一轮可能停在蓝牙页。 */
    m_view = View::PANEL;
    resetPanelHandles();
    resetBluetoothHandles();
    m_bt_state       = ble_service_get_state();
    m_bt_state_known = true;

    esp_err_t err = buildUi();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "建立控制中心界面失败: %s", esp_err_to_name(err));
        esp_err_t destroy_err = ui_service_destroy_app_canvas(m_canvas);
        if (destroy_err != ESP_OK) {
            ESP_LOGW(TAG, "回滚画布失败: %s", esp_err_to_name(destroy_err));
        }
        m_canvas = nullptr;
        return ESP_FAIL;
    }

    /* 首次电池查询放在界面就绪之后：查询失败也要有一块文本对象可更新。 */
    refreshBattery(true);

    ESP_LOGI(TAG, "控制中心已打开（亮度 %u%%，音量 %u%%）",
             (unsigned)m_brightness, (unsigned)m_volume);
    return ESP_OK;
}

esp_err_t ControlApp::buildUi() {
    /* 画布可能因上一次 destroy 失败而被复用，先清空避免叠出两套对象。 */
    esp_err_t err = ui_draw_reset(m_canvas);
    if (err != ESP_OK) {
        return err;
    }

    /* 面板底色：纯黑，与设备整体风格一致；下方区域是关闭区。 */
    ui_rect_t panel = makeRect(0, 0, BOARD_LCD_WIDTH, PANEL_H, 0, COLOR_PANEL);
    if (ui_draw_rect(m_canvas, &panel) == nullptr) {
        ESP_LOGE(TAG, "创建面板底色失败");
        return ESP_FAIL;
    }

    /* 面板与关闭区之间的一条分隔线。 */
    ui_rect_t sep = makeRect(0, PANEL_H, BOARD_LCD_WIDTH, 1, 0, COLOR_TRACK);
    if (ui_draw_rect(m_canvas, &sep) == nullptr) {
        ESP_LOGE(TAG, "创建分隔线失败");
        return ESP_FAIL;
    }

    ui_text_t title_style =
        makeText(TRACK_X, 26, UI_FONT_TITLE, UI_ALIGN_LEFT, COLOR_TEXT);
    if (ui_draw_text(m_canvas, &title_style, "Controls") == nullptr) {
        ESP_LOGE(TAG, "创建标题失败");
        return ESP_FAIL;
    }

    ui_text_t hint_style =
        makeText(BOARD_LCD_WIDTH - TRACK_X, 40, UI_FONT_SMALL, UI_ALIGN_RIGHT, COLOR_MUTED);
    if (ui_draw_text(m_canvas, &hint_style, "Swipe down or BOOT to close") == nullptr) {
        ESP_LOGE(TAG, "创建关闭提示失败");
        return ESP_FAIL;
    }

    /* ---- 亮度 ---- */
    ui_text_t label_style =
        makeText(TRACK_X, 104, UI_FONT_BODY, UI_ALIGN_LEFT, COLOR_TEXT);
    if (ui_draw_text(m_canvas, &label_style, "Brightness") == nullptr) {
        ESP_LOGE(TAG, "创建亮度标题失败");
        return ESP_FAIL;
    }

    char value_buf[8];
    formatPercent(value_buf, sizeof(value_buf), m_brightness);
    ui_text_t value_style =
        makeText(BOARD_LCD_WIDTH - TRACK_X, 104, UI_FONT_BODY, UI_ALIGN_RIGHT, COLOR_TEXT);
    m_brightness_value = ui_draw_text(m_canvas, &value_style, value_buf);
    if (m_brightness_value == nullptr) {
        ESP_LOGE(TAG, "创建亮度数值失败");
        return ESP_FAIL;
    }

    ui_rect_t brightness_track =
        makeRect(TRACK_X, BRIGHTNESS_TRACK_Y, TRACK_W, TRACK_H, TRACK_RADIUS, COLOR_TRACK);
    if (ui_draw_rect(m_canvas, &brightness_track) == nullptr) {
        ESP_LOGE(TAG, "创建亮度轨道失败");
        return ESP_FAIL;
    }

    int32_t brightness_w = (TRACK_W * static_cast<int32_t>(m_brightness)) / 100;
    int32_t brightness_radius =
        (brightness_w < TRACK_H) ? (brightness_w / 2) : TRACK_RADIUS;
    ui_rect_t brightness_fill =
        makeRect(TRACK_X, BRIGHTNESS_TRACK_Y, brightness_w, TRACK_H,
                 brightness_radius, COLOR_ACCENT);
    m_brightness_fill = ui_draw_rect(m_canvas, &brightness_fill);
    if (m_brightness_fill == nullptr) {
        ESP_LOGE(TAG, "创建亮度填充失败");
        return ESP_FAIL;
    }

    /* ---- 音量 ---- */
    ui_text_t volume_label =
        makeText(TRACK_X, 214, UI_FONT_BODY, UI_ALIGN_LEFT, COLOR_TEXT);
    if (ui_draw_text(m_canvas, &volume_label, "Volume") == nullptr) {
        ESP_LOGE(TAG, "创建音量标题失败");
        return ESP_FAIL;
    }

    formatPercent(value_buf, sizeof(value_buf), m_volume);
    ui_text_t volume_value_style =
        makeText(BOARD_LCD_WIDTH - TRACK_X, 214, UI_FONT_BODY, UI_ALIGN_RIGHT, COLOR_TEXT);
    m_volume_value = ui_draw_text(m_canvas, &volume_value_style, value_buf);
    if (m_volume_value == nullptr) {
        ESP_LOGE(TAG, "创建音量数值失败");
        return ESP_FAIL;
    }

    ui_rect_t volume_track =
        makeRect(TRACK_X, VOLUME_TRACK_Y, TRACK_W, TRACK_H, TRACK_RADIUS, COLOR_TRACK);
    if (ui_draw_rect(m_canvas, &volume_track) == nullptr) {
        ESP_LOGE(TAG, "创建音量轨道失败");
        return ESP_FAIL;
    }

    int32_t volume_w = (TRACK_W * static_cast<int32_t>(m_volume)) / 100;
    int32_t volume_radius = (volume_w < TRACK_H) ? (volume_w / 2) : TRACK_RADIUS;
    ui_rect_t volume_fill =
        makeRect(TRACK_X, VOLUME_TRACK_Y, volume_w, TRACK_H, volume_radius, COLOR_ACCENT);
    m_volume_fill = ui_draw_rect(m_canvas, &volume_fill);
    if (m_volume_fill == nullptr) {
        ESP_LOGE(TAG, "创建音量填充失败");
        return ESP_FAIL;
    }

    /* ---- 电池 ---- */
    ui_text_t battery_label =
        makeText(TRACK_X, 324, UI_FONT_BODY, UI_ALIGN_LEFT, COLOR_TEXT);
    if (ui_draw_text(m_canvas, &battery_label, "Battery") == nullptr) {
        ESP_LOGE(TAG, "创建电池标题失败");
        return ESP_FAIL;
    }

    ui_text_t battery_value_style =
        makeText(BOARD_LCD_WIDTH - TRACK_X, 324, UI_FONT_BODY, UI_ALIGN_RIGHT, COLOR_TEXT);
    m_battery_value = ui_draw_text(m_canvas, &battery_value_style, "Battery --");
    if (m_battery_value == nullptr) {
        ESP_LOGE(TAG, "创建电池状态失败");
        return ESP_FAIL;
    }

    /* ---- 蓝牙入口：整行可点，右侧显示当前状态 ---- */
    ui_rect_t bt_row =
        makeRect(BT_ROW_X, BT_ROW_Y, BT_ROW_W, BT_ROW_H, BT_ROW_RADIUS, COLOR_TRACK);
    if (ui_draw_rect(m_canvas, &bt_row) == nullptr) {
        ESP_LOGE(TAG, "创建蓝牙入口背景失败");
        return ESP_FAIL;
    }

    ui_text_t bt_label =
        makeText(BT_ROW_X + 12, BT_ROW_Y + 8, UI_FONT_BODY, UI_ALIGN_LEFT, COLOR_TEXT);
    if (ui_draw_text(m_canvas, &bt_label, "Bluetooth") == nullptr) {
        ESP_LOGE(TAG, "创建蓝牙入口文字失败");
        return ESP_FAIL;
    }

    char bt_status[32];
    if (ble_service_get_status_text(bt_status, sizeof(bt_status)) != ESP_OK) {
        snprintf(bt_status, sizeof(bt_status), "Off");
    }
    ui_text_t bt_status_style = makeText(BT_ROW_X + BT_ROW_W - 12, BT_ROW_Y + 8,
                                         UI_FONT_BODY, UI_ALIGN_RIGHT, COLOR_MUTED);
    m_panel_bt_status = ui_draw_text(m_canvas, &bt_status_style, bt_status);
    if (m_panel_bt_status == nullptr) {
        ESP_LOGE(TAG, "创建蓝牙状态文字失败");
        return ESP_FAIL;
    }

    /* ---- 面板外的关闭区提示 ---- */
    ui_text_t close_style =
        makeText(BOARD_LCD_WIDTH / 2, PANEL_H + 18, UI_FONT_SMALL,
                 UI_ALIGN_CENTER, COLOR_MUTED);
    if (ui_draw_text(m_canvas, &close_style, "Tap here to close") == nullptr) {
        ESP_LOGE(TAG, "创建关闭区提示失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t ControlApp::buildBluetoothUi() {
    /* 调用方已经 ui_draw_reset() 清过画布；这里只作废旧句柄。 */
    m_list.destroy();
    m_list_created = false;

    ui_text_t title =
        makeText(TRACK_X, BLE_TITLE_Y, UI_FONT_TITLE, UI_ALIGN_LEFT, COLOR_TEXT);
    if (ui_draw_text(m_canvas, &title, "Bluetooth") == nullptr) {
        ESP_LOGE(TAG, "创建蓝牙页标题失败");
        return ESP_FAIL;
    }

    char status[32];
    if (ble_service_get_status_text(status, sizeof(status)) != ESP_OK) {
        snprintf(status, sizeof(status), "Off");
    }
    ui_text_t status_style =
        makeText(TRACK_X, BLE_STATUS_Y, UI_FONT_BODY, UI_ALIGN_LEFT, COLOR_TEXT);
    m_page_status = ui_draw_text(m_canvas, &status_style, status);
    if (m_page_status == nullptr) {
        ESP_LOGE(TAG, "创建蓝牙状态行失败");
        return ESP_FAIL;
    }

    char conn_name[BLE_SERVICE_NAME_MAX] = {};
    if (ble_service_get_state() == BLE_SERVICE_CONNECTED) {
        (void)ble_service_get_connected_name(conn_name, sizeof(conn_name));
    }
    ui_text_t name_style =
        makeText(TRACK_X, BLE_NAME_Y, UI_FONT_SMALL, UI_ALIGN_LEFT, COLOR_MUTED);
    m_page_conn_name = ui_draw_text(m_canvas, &name_style, conn_name);
    if (m_page_conn_name == nullptr) {
        ESP_LOGE(TAG, "创建蓝牙连接名失败");
        return ESP_FAIL;
    }

    /* ---- Scan / Stop ---- */
    ui_rect_t scan_bg =
        makeRect(BLE_SCAN_X, BLE_BTN_Y, BLE_SCAN_W, BLE_BTN_H, 10, COLOR_ACCENT);
    if (ui_draw_rect(m_canvas, &scan_bg) == nullptr) {
        ESP_LOGE(TAG, "创建扫描按钮背景失败");
        return ESP_FAIL;
    }
    const bool scanning = (m_bt_state == BLE_SERVICE_SCANNING);
    ui_text_t scan_text = makeText(BLE_SCAN_X + BLE_SCAN_W / 2, BLE_BTN_Y + 6,
                                   UI_FONT_BODY, UI_ALIGN_CENTER, COLOR_TEXT);
    m_scan_label = ui_draw_text(m_canvas, &scan_text, scanning ? "Stop" : "Scan");
    if (m_scan_label == nullptr) {
        ESP_LOGE(TAG, "创建扫描按钮文字失败");
        return ESP_FAIL;
    }

    /* ---- Disconnect ---- */
    ui_rect_t disc_bg =
        makeRect(BLE_DISC_X, BLE_BTN_Y, BLE_DISC_W, BLE_BTN_H, 10, COLOR_BUTTON);
    if (ui_draw_rect(m_canvas, &disc_bg) == nullptr) {
        ESP_LOGE(TAG, "创建断开按钮背景失败");
        return ESP_FAIL;
    }
    ui_text_t disc_text = makeText(BLE_DISC_X + BLE_DISC_W / 2, BLE_BTN_Y + 6,
                                   UI_FONT_BODY, UI_ALIGN_CENTER, COLOR_TEXT);
    if (ui_draw_text(m_canvas, &disc_text, "Disconnect") == nullptr) {
        ESP_LOGE(TAG, "创建断开按钮文字失败");
        return ESP_FAIL;
    }

    /* ---- 设备列表 ---- */
    UiScrollList::Config cfg{};
    cfg.x                  = BLE_LIST_X;
    cfg.y                  = BLE_LIST_Y;
    cfg.w                  = BLE_LIST_W;
    cfg.h                  = BLE_LIST_H;
    cfg.row_h              = BLE_ROW_H;
    cfg.visible_rows       = BLE_VISIBLE;
    cfg.color_row          = COLOR_ROW;
    cfg.color_row_selected = COLOR_BUTTON;
    cfg.color_text         = COLOR_TEXT;
    cfg.color_text_muted   = COLOR_MUTED;
    cfg.color_scrollbar    = COLOR_ACCENT;
    cfg.binder             = &ControlApp::bindDeviceRow;
    cfg.ctx                = this;

    esp_err_t err = m_list.create(m_canvas, cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "创建设备列表失败: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    m_list_created = true;
    m_list.set_count(0);
    m_list_count = 0;

    /* ---- Back（放在列表右侧，避免与滚动列表的纵向拖动抢手势） ---- */
    ui_rect_t back_bg =
        makeRect(BLE_BACK_X, BLE_BACK_Y, BLE_BACK_W, BLE_BACK_H, 10, COLOR_BUTTON);
    if (ui_draw_rect(m_canvas, &back_bg) == nullptr) {
        ESP_LOGE(TAG, "创建返回按钮背景失败");
        return ESP_FAIL;
    }
    ui_text_t back_text = makeText(BLE_BACK_X + BLE_BACK_W / 2, BLE_BACK_Y + 10,
                                   UI_FONT_BODY, UI_ALIGN_CENTER, COLOR_TEXT);
    if (ui_draw_text(m_canvas, &back_text, "Back") == nullptr) {
        ESP_LOGE(TAG, "创建返回按钮文字失败");
        return ESP_FAIL;
    }

    ui_text_t hint_style = makeText(BOARD_LCD_WIDTH / 2, BLE_HINT_Y, UI_FONT_SMALL,
                                    UI_ALIGN_CENTER, COLOR_MUTED);
    if (ui_draw_text(m_canvas, &hint_style, "Tap a device to connect") == nullptr) {
        ESP_LOGE(TAG, "创建蓝牙页提示失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}

void ControlApp::enterBluetoothPage() {
    if (m_canvas == nullptr) {
        return;
    }

    resetPanelHandles();
    esp_err_t err = ui_draw_reset(m_canvas);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "清空画布失败，无法打开蓝牙页: %s", esp_err_to_name(err));
        enterPanel();
        return;
    }

    m_bt_state       = ble_service_get_state();
    m_bt_state_known = true;

    if (buildBluetoothUi() != ESP_OK) {
        ESP_LOGE(TAG, "建立蓝牙页失败，返回控制面板");
        enterPanel();
        return;
    }

    m_view = View::BLUETOOTH;
    refreshDevices(true);
}

void ControlApp::enterPanel() {
    if (m_canvas == nullptr) {
        return;
    }

    resetBluetoothHandles();
    esp_err_t err = ui_draw_reset(m_canvas);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "清空画布失败，无法返回控制面板: %s", esp_err_to_name(err));
        return;
    }

    m_view           = View::PANEL;
    m_bt_state       = ble_service_get_state();
    m_bt_state_known = true;

    if (buildUi() != ESP_OK) {
        ESP_LOGE(TAG, "重建控制面板失败");
        return;
    }

    /* 面板对象是新建的，强制读一次电池，避免显示占位文本。 */
    refreshBattery(true);
}

void ControlApp::pollBluetooth() {
    ble_service_poll();

    const ble_service_state_t state = ble_service_get_state();
    if (!m_bt_state_known || state != m_bt_state) {
        m_bt_state       = state;
        m_bt_state_known = true;
        updateBluetoothTexts();
        if (m_view == View::BLUETOOTH) {
            /* 进入/离开扫描、连接成功/断开都可能改变设备列表。 */
            refreshDevices(true);
        }
    }
}

void ControlApp::updateBluetoothTexts() {
    char status[32];
    if (ble_service_get_status_text(status, sizeof(status)) != ESP_OK) {
        snprintf(status, sizeof(status), "Off");
    }

    if (m_panel_bt_status != nullptr) {
        esp_err_t err = ui_draw_text_update(m_panel_bt_status, status);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "更新面板蓝牙状态失败: %s", esp_err_to_name(err));
        }
    }

    if (m_page_status != nullptr) {
        esp_err_t err = ui_draw_text_update(m_page_status, status);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "更新蓝牙页状态失败: %s", esp_err_to_name(err));
        }
    }

    if (m_scan_label != nullptr) {
        const char *label = (m_bt_state == BLE_SERVICE_SCANNING) ? "Stop" : "Scan";
        esp_err_t err = ui_draw_text_update(m_scan_label, label);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "更新扫描按钮文字失败: %s", esp_err_to_name(err));
        }
    }

    if (m_page_conn_name != nullptr) {
        char name[BLE_SERVICE_NAME_MAX] = {};
        if (m_bt_state == BLE_SERVICE_CONNECTED) {
            (void)ble_service_get_connected_name(name, sizeof(name));
        }
        esp_err_t err = ui_draw_text_update(m_page_conn_name, name);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "更新连接设备名失败: %s", esp_err_to_name(err));
        }
    }
}

void ControlApp::refreshDevices(bool force) {
    if (!m_list_created) {
        return;
    }

    const uint32_t now = nowMs();
    if (!force && (now - m_last_device_refresh_ms) < BLE_DEVICE_REFRESH_MS) {
        return;
    }
    m_last_device_refresh_ms = now;

    ble_service_device_t next[kMaxDevices] = {};
    size_t count = 0;
    esp_err_t err = ble_service_get_scan_results(next, kMaxDevices, &count);
    if (err != ESP_OK) {
        return;
    }

    bool changed = (count != m_device_count);
    for (size_t i = 0; !changed && i < count; i++) {
        if (next[i].addr_type != m_devices[i].addr_type ||
            next[i].rssi != m_devices[i].rssi ||
            memcmp(next[i].addr, m_devices[i].addr, sizeof(next[i].addr)) != 0 ||
            strcmp(next[i].name, m_devices[i].name) != 0) {
            changed = true;
        }
    }
    if (!changed) {
        return;
    }

    memcpy(m_devices, next, count * sizeof(next[0]));
    m_device_count = count;

    if (static_cast<int>(count) != m_list_count) {
        m_list.set_count(static_cast<int>(count));
        m_list_count = static_cast<int>(count);
    } else if (count > 0) {
        /* 条目数没变但内容变了（例如扫描响应补上了名称、RSSI 更新）。
           UiScrollList 没有暴露 invalidate，set_count() 只在数量变化时置脏；
           这里用 +1 / 回原值强制它重排一次。中间态不会被布局（同一帧内
           两次调用之后才 update），滚动偏移也不会被改动。 */
        m_list.set_count(static_cast<int>(count) + 1);
        m_list.set_count(static_cast<int>(count));
    }
}

void ControlApp::bindDeviceRow(void *ctx, int index, char *primary, size_t primary_cap,
                               char *secondary, size_t secondary_cap) {
    if (primary != nullptr && primary_cap > 0) {
        primary[0] = '\0';
    }
    if (secondary != nullptr && secondary_cap > 0) {
        secondary[0] = '\0';
    }

    ControlApp *self = static_cast<ControlApp *>(ctx);
    if (self == nullptr || index < 0 ||
        static_cast<size_t>(index) >= self->m_device_count) {
        return;
    }

    const ble_service_device_t &dev = self->m_devices[index];
    if (primary != nullptr && primary_cap > 0) {
        snprintf(primary, primary_cap, "%s",
                 (dev.name[0] != '\0') ? dev.name : "(unnamed)");
    }
    if (secondary != nullptr && secondary_cap > 0) {
        /* 地址是小端：显示地址的末尾 4 位 = addr[1]:addr[0]。 */
        snprintf(secondary, secondary_cap, "%02X:%02X  %d dBm",
                 (unsigned)dev.addr[1], (unsigned)dev.addr[0], (int)dev.rssi);
    }
}

bool ControlApp::inRect(int32_t x, int32_t y, int32_t rx, int32_t ry,
                        int32_t rw, int32_t rh) {
    return x >= rx && x < (rx + rw) && y >= ry && y < (ry + rh);
}

void ControlApp::resetPanelHandles() {
    m_brightness_value = nullptr;
    m_brightness_fill  = nullptr;
    m_volume_value     = nullptr;
    m_volume_fill      = nullptr;
    m_battery_value    = nullptr;
    m_panel_bt_status  = nullptr;

    m_drag              = DragTarget::NONE;
    m_slider_swiped     = false;
    m_consume_panel_swipe = false;
    m_brightness_dirty  = false;
    m_volume_dirty      = false;
    m_battery_dirty     = false;
    m_battery_loaded    = false;
    m_battery_text[0]   = '\0';
    m_last_battery_ms   = 0;
}

void ControlApp::resetBluetoothHandles() {
    m_list.destroy();
    m_list_created = false;
    m_list_count   = 0;

    m_page_status    = nullptr;
    m_page_conn_name = nullptr;
    m_scan_label     = nullptr;

    m_device_count          = 0;
    m_last_device_refresh_ms = 0;
}

void ControlApp::update() {
    if (m_canvas == nullptr) {
        return;
    }

    /* 蓝牙状态轮询：服务内部每秒节流，状态变化时才更新文本/快照。 */
    pollBluetooth();

    if (m_view == View::BLUETOOTH) {
        if (m_bt_state == BLE_SERVICE_SCANNING) {
            refreshDevices(false);
        }
        (void)m_list.update();
        return;
    }

    refreshBattery(false);

    char buf[8];

    if (m_brightness_dirty) {
        formatPercent(buf, sizeof(buf), m_brightness);
        esp_err_t text_err = ui_draw_text_update(m_brightness_value, buf);
        esp_err_t fill_err = updateFill(m_brightness_fill, BRIGHTNESS_TRACK_Y, m_brightness);
        if (text_err != ESP_OK || fill_err != ESP_OK) {
            ESP_LOGW(TAG, "更新亮度界面失败（文本 %s，填充 %s）",
                     esp_err_to_name(text_err), esp_err_to_name(fill_err));
        }
        m_brightness_dirty = false;
    }

    if (m_volume_dirty) {
        formatPercent(buf, sizeof(buf), m_volume);
        esp_err_t text_err = ui_draw_text_update(m_volume_value, buf);
        esp_err_t fill_err = updateFill(m_volume_fill, VOLUME_TRACK_Y, m_volume);
        if (text_err != ESP_OK || fill_err != ESP_OK) {
            ESP_LOGW(TAG, "更新音量界面失败（文本 %s，填充 %s）",
                     esp_err_to_name(text_err), esp_err_to_name(fill_err));
        }
        m_volume_dirty = false;
    }

    if (m_battery_dirty) {
        esp_err_t text_err = ui_draw_text_update(m_battery_value, m_battery_text);
        if (text_err != ESP_OK) {
            ESP_LOGW(TAG, "更新电池状态失败: %s", esp_err_to_name(text_err));
        }
        m_battery_dirty = false;
    }
}

void ControlApp::draw() {
    /* 所有对象都是保留模式的：init() 建一次，update() 就地改。
       这里再建对象会在 100 Hz 的主循环里持续吃堆内存。 */
}

void ControlApp::refreshBattery(bool force) {
    /* 蓝牙页里电池文本对象已随面板一起销毁；没有句柄就不要更新。 */
    if (m_battery_value == nullptr) {
        return;
    }

    const uint32_t now = nowMs();
    if (!force && m_battery_loaded &&
        (now - m_last_battery_ms) < BATTERY_REFRESH_MS) {
        return;
    }
    m_last_battery_ms = now;

    uint8_t percent = 0;
    bool charging = false;
    esp_err_t err = battery_service_get_info(&percent, &charging);

    char buf[sizeof(m_battery_text)];
    if (err == ESP_OK) {
        snprintf(buf, sizeof(buf), "%u%%  %s", (unsigned)percent,
                 charging ? "Charging" : "On battery");
    } else if (err == ESP_ERR_NOT_FOUND) {
        /* 没接电池：驱动明确报告电池不在位，别显示成 0%。 */
        snprintf(buf, sizeof(buf), "No battery");
    } else {
        /* I2C 故障或 PMIC 未就绪：显示不可用，而不是一个假数字。 */
        snprintf(buf, sizeof(buf), "Battery --");
    }

    if (!m_battery_loaded || strcmp(buf, m_battery_text) != 0) {
        strncpy(m_battery_text, buf, sizeof(m_battery_text) - 1);
        m_battery_text[sizeof(m_battery_text) - 1] = '\0';
        m_battery_loaded = true;
        m_battery_dirty = true;
    }
}

void ControlApp::applyBrightnessFromX(int32_t x) {
    uint8_t value = percentFromX(x);
    if (value == m_brightness) {
        return;
    }

    esp_err_t err = device_service_set_brightness(value);
    if (err != ESP_OK) {
        /* DeviceService 已记录错误；界面保持旧值，不显示硬件并未接受的值。 */
        return;
    }

    m_brightness = value;
    m_brightness_dirty = true;
}

void ControlApp::applyVolumeFromX(int32_t x) {
    uint8_t value = percentFromX(x);
    if (value == m_volume) {
        return;
    }

    esp_err_t err = device_service_set_volume(value);
    if (err != ESP_OK) {
        return;
    }

    m_volume = value;
    m_volume_dirty = true;
}

uint8_t ControlApp::percentFromX(int32_t x) const {
    int32_t rel = x - TRACK_X;
    if (rel < 0) {
        rel = 0;
    } else if (rel > TRACK_W) {
        rel = TRACK_W;
    }
    return static_cast<uint8_t>(((rel * 100) + TRACK_W / 2) / TRACK_W);
}

bool ControlApp::inSliderZone(int32_t track_y, int32_t y) {
    return y >= (track_y - SLIDER_HIT_TOL_Y) &&
           y <= (track_y + TRACK_H + SLIDER_HIT_TOL_Y);
}

bool ControlApp::inTrackX(int32_t x) {
    return x >= (TRACK_X - SLIDER_HIT_TOL_X) &&
           x <= (TRACK_X + TRACK_W + SLIDER_HIT_TOL_X);
}

uint32_t ControlApp::nowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

bool ControlApp::onEvent(const event_message_t *event_msg) {
    if (event_msg == nullptr) {
        return false;
    }

    /* ---- 蓝牙全屏页 ---- */
    if (m_view == View::BLUETOOTH) {
        switch (event_msg->event_id) {
            case EVENT_UI_TOUCH_DOWN: {
                int32_t x = 0;
                int32_t y = 0;
                if (!readTouch(event_msg, &x, &y)) {
                    return true;
                }

                if (inRect(x, y, BLE_BACK_X, BLE_BACK_Y, BLE_BACK_W, BLE_BACK_H)) {
                    /* 右滑手势在松手后才发；标记让面板吃掉随之而来的那一次。 */
                    m_consume_panel_swipe = true;
                    enterPanel();
                    return true;
                }

                if (inRect(x, y, BLE_SCAN_X, BLE_BTN_Y, BLE_SCAN_W, BLE_BTN_H)) {
                    esp_err_t err;
                    if (m_bt_state == BLE_SERVICE_SCANNING) {
                        err = ble_service_stop_scan();
                    } else {
                        err = ble_service_start_scan();
                    }
                    if (err != ESP_OK) {
                        ESP_LOGW(TAG, "切换扫描状态失败: %s", esp_err_to_name(err));
                    }
                    pollBluetooth();
                    return true;
                }

                if (inRect(x, y, BLE_DISC_X, BLE_BTN_Y, BLE_DISC_W, BLE_BTN_H)) {
                    esp_err_t err = ble_service_disconnect();
                    if (err != ESP_OK) {
                        ESP_LOGW(TAG, "断开蓝牙失败: %s", esp_err_to_name(err));
                    }
                    pollBluetooth();
                    return true;
                }

                if (m_list.contains(x, y)) {
                    m_list.on_touch_down(x, y);
                }
                /* 蓝牙页是整屏的：其余空白区域也消费，不给默认路由留歧义。 */
                return true;
            }

            case EVENT_UI_TOUCH_MOVE: {
                int32_t x = 0;
                int32_t y = 0;
                if (readTouch(event_msg, &x, &y)) {
                    m_list.on_touch_move(x, y);
                }
                return true;
            }

            case EVENT_UI_TOUCH_UP: {
                m_list.on_touch_up();
                const int tap = m_list.take_tap_index();
                if (tap >= 0 && static_cast<size_t>(tap) < m_device_count) {
                    esp_err_t err = ble_service_connect(&m_devices[tap]);
                    if (err != ESP_OK) {
                        ESP_LOGW(TAG, "连接蓝牙设备失败: %s", esp_err_to_name(err));
                    }
                    pollBluetooth();
                }
                return true;
            }

            case EVENT_UI_SWIPE_RIGHT:
            case EVENT_KEY_BOOT_UP:
                /* 两级返回：先回控制面板，而不是直接回主界面。 */
                enterPanel();
                return true;

            case EVENT_UI_SWIPE_DOWN:
                /* 蓝牙页里下拉不关闭，避免误触把用户送回 home。 */
                return true;

            default:
                return false;
        }
    }

    /* ---- 控制面板 ---- */
    switch (event_msg->event_id) {
        case EVENT_UI_TOUCH_DOWN: {
            int32_t x = 0;
            int32_t y = 0;
            if (!readTouch(event_msg, &x, &y)) {
                return false;
            }

            /* 新的一次触摸开始：上一次拖动是否触发过右滑返回的标记作废。 */
            m_slider_swiped = false;
            m_consume_panel_swipe = false;

            /* 面板下方的关闭区：点一下即回主界面。 */
            if (y >= PANEL_H) {
                AppFramework::AppManager::getInstance()
                    .requestSwitchTo(AppFramework::AppNames::HOME);
                return true;
            }

            /* 蓝牙入口整行可点，进入本 App 的第二个视图。 */
            if (inRect(x, y, BT_ROW_X, BT_ROW_Y, BT_ROW_W, BT_ROW_H)) {
                enterBluetoothPage();
                return true;
            }

            if (inSliderZone(BRIGHTNESS_TRACK_Y, y) && inTrackX(x)) {
                m_drag = DragTarget::BRIGHTNESS;
                applyBrightnessFromX(x);
                return true;
            }

            if (inSliderZone(VOLUME_TRACK_Y, y) && inTrackX(x)) {
                m_drag = DragTarget::VOLUME;
                applyVolumeFromX(x);
                return true;
            }

            return false;
        }

        case EVENT_UI_TOUCH_MOVE: {
            if (m_drag == DragTarget::NONE) {
                return false;
            }
            int32_t x = 0;
            int32_t y = 0;
            if (!readTouch(event_msg, &x, &y)) {
                return false;
            }
            if (m_drag == DragTarget::BRIGHTNESS) {
                applyBrightnessFromX(x);
            } else {
                applyVolumeFromX(x);
            }
            return true;
        }

        case EVENT_UI_TOUCH_UP: {
            if (m_drag == DragTarget::NONE) {
                return false;
            }
            int32_t x = 0;
            int32_t y = 0;
            if (readTouch(event_msg, &x, &y)) {
                if (m_drag == DragTarget::BRIGHTNESS) {
                    applyBrightnessFromX(x);
                } else {
                    applyVolumeFromX(x);
                }
            }
            /* 松手之后 ui_input 才判定手势：刚拖完滑条的那一次右滑要被吃掉，
               标记由随后的 EVENT_UI_SWIPE_RIGHT 分支消费一次。 */
            m_slider_swiped = true;
            m_drag = DragTarget::NONE;

            /* 一次交互结束后才落盘：拖动过程中 setter 不写 NVS。 */
            save_values(m_brightness, m_volume);
            return true;
        }

        case EVENT_UI_SWIPE_DOWN:
        case EVENT_KEY_BOOT_UP:
            /* 再下拉一次或短按 BOOT 都关闭面板。消费事件，避免默认路由再切一次。
               用"松开"是为了不与长按（AppManager 用它回主界面）冲突。 */
            AppFramework::AppManager::getInstance()
                .requestSwitchTo(AppFramework::AppNames::HOME);
            return true;

        case EVENT_UI_SWIPE_RIGHT:
            /* 刚从蓝牙页点 Back 回来：这一次右滑是那次按压的尾巴，吃掉。 */
            if (m_consume_panel_swipe) {
                m_consume_panel_swipe = false;
                return true;
            }
            /* 滑条本身要横向拖动：往右拖到一半被当成"返回"会很恼人。
               刚拖完滑条的那次右滑在这里吃掉；其余位置右滑照常回主界面。 */
            if (m_slider_swiped) {
                m_slider_swiped = false;
                return true;
            }
            return false;

        default:
            return false;
    }
}

void ControlApp::destroy() {
    /* 列表句柄先作废；LVGL 对象随画布一起销毁。 */
    resetBluetoothHandles();

    if (m_canvas != nullptr) {
        esp_err_t err = ui_service_destroy_app_canvas(m_canvas);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "销毁 App 画布失败: %s", esp_err_to_name(err));
        }
        m_canvas = nullptr;
    }

    resetPanelHandles();

    m_view           = View::PANEL;
    m_bt_state       = BLE_SERVICE_OFF;
    m_bt_state_known = false;
}

}  // namespace Apps
