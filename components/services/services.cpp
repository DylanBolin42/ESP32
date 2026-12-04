/**
 * @file services.cpp
 * @brief 系统服务层统一实现
 */

#include <cstring>
#include "services/services.h"
#include "services/UIService.h"
#include "services/NotificationService.h"
#include "services/BatteryService.h"
#include "services/RTCService.h"
#include "services/ButtonService.h"
#include "services/TimerService.h"
#include "services/MusicService.h"
#include "services/ui_input.h"
#include "services/ui_prompt.h"
#include "services/ui_draw.h"
#include "event_bus.h"
#include "hal_layer/hal.h"
#include "lvgl_adapter.h"
#include "board_config.h"
#include "lvgl.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

static const char *TAG = "SERVICES";

/** 显示输出是否点亮。PowerService 通过 EVENT_POWER_SCREEN_ON/OFF 维护它。 */
static bool s_display_on = true;

/* ========================================================================= */
/*                          内部状态变量                                     */
/* ========================================================================= */

/* App 画布登记表：容量 8，用于校验句柄与避免同一 App 叠出多张全屏画布。
   只在主任务访问（ui_service_update 路径），因此不需要加锁。 */
#define UI_CANVAS_MAX       8
#define UI_CANVAS_NAME_MAX  32

typedef struct {
    lv_obj_t *obj;                          /**< NULL 表示该槽位空闲 */
    char      app_name[UI_CANVAS_NAME_MAX]; /**< 创建者名称，用于复用与日志 */
} ui_canvas_entry_t;

static ui_canvas_entry_t s_canvases[UI_CANVAS_MAX];

/* ========================================================================= */
/*                          UIService 实现                                   */
/* ========================================================================= */

/* ---- 内部事件回调 ---- */

static void ui_on_notification_event(const event_message_t *event_msg, void *user_ctx) {
    if (!event_msg->data || event_msg->data_len < sizeof(notification_payload_t)) return;
    const notification_payload_t *notif = (const notification_payload_t *)event_msg->data;
    ESP_LOGI(TAG, "[UIService] 收到通知事件 → Toast: [%s] %s", notif->title, notif->body);
    ui_service_show_toast(notif->title, notif->body, 3000, UI_TOAST_POS_TOP);
}

/** PowerService 关闭显示后，主循环不再驱动 LVGL 与 QSPI 传输。 */
static void ui_on_screen_off(const event_message_t *event_msg, void *user_ctx) {
    (void)event_msg;
    (void)user_ctx;
    s_display_on = false;
}

/**
 * PowerService 点亮显示后恢复渲染。
 * 载荷为 true 时表示这次唤醒来自触摸/按键，第一次输入必须吞掉。
 */
static void ui_on_screen_on(const event_message_t *event_msg, void *user_ctx) {
    (void)user_ctx;
    bool swallow = true;
    if (event_msg->data != NULL && event_msg->data_len >= sizeof(bool)) {
        swallow = *(const bool *)event_msg->data;
    }
    s_display_on = true;
    lvgl_adapter_suppress_input(swallow);
    /* 面板 sleep-in 后显存可能已丢，唤醒时把最后一帧重新推一次。 */
    lvgl_adapter_request_full_refresh();
}

/* ---- 对外接口实现 ---- */

esp_err_t ui_service_init(void) {
    ESP_LOGI(TAG, "[UIService] 正在初始化 LVGL 界面框架...");

    // 初始化 LVGL 适配器（分配缓冲区并绑定 display_hal_flush 刷屏回调）
    esp_err_t ret = lvgl_adapter_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "[UIService] LVGL 适配器初始化失败: %s", esp_err_to_name(ret));
        return ret;
    }

    // 建立空闲底屏（黑）。没有弹窗时屏幕保持这个状态，而不是黑得与"没开机"无从区分。
    ui_prompt_init();


    // 通过 EventBus 订阅全局通知发布事件
    event_bus_subscribe(EVENT_NOTIFICATION_POSTED, ui_on_notification_event, NULL);

    // 电源服务控制显示开关：熄屏后停止 LVGL 与刷屏，唤醒后恢复。
    event_bus_subscribe(EVENT_POWER_SCREEN_OFF, ui_on_screen_off, NULL);
    event_bus_subscribe(EVENT_POWER_SCREEN_ON, ui_on_screen_on, NULL);

    ESP_LOGI(TAG, "[UIService] LVGL 界面框架就绪，事件订阅已注册");
    return ESP_OK;
}

esp_err_t ui_service_update(void) {
    /* 触摸控制器每帧只读一次：ui_input_poll() 先刷新 touch_hal 的缓存，
       lvgl_adapter_tick() 里的 LVGL 输入回调只读缓存，不再走 I2C。
       button_service_poll() 同样在主任务上按 ~10 ms 节拍做去抖与边沿检测。

       熄屏期间仍要轮询输入：两个服务靠 EVENT_POWER_WAKE_REQUEST 唤醒屏幕，
       事件被屏蔽到手指/按键松开为止，不会把唤醒动作当成界面操作。 */
    ui_input_poll();
    button_service_poll();

    if (!s_display_on) {
        return ESP_OK;
    }
    lvgl_adapter_tick();
    ui_prompt_update();
    return ESP_OK;
}

esp_err_t ui_service_show_toast(const char *title, const char *message,
                                 uint32_t duration_ms, ui_toast_position_t pos) {
    if (!title || !message) return ESP_ERR_INVALID_ARG;
    const char *pos_str = (pos == UI_TOAST_POS_TOP) ? "TOP" : "BOTTOM";
    ESP_LOGI(TAG, "[UIService] 弹出 Toast [%s]（%s，%ld 毫秒）: %s", title, pos_str, (long)duration_ms, message);
    return ESP_OK;
}

ui_canvas_handle_t ui_service_create_app_canvas(const char *app_name) {
    if (!app_name) return NULL;

    /* 同一 App 已经有画布时复用旧句柄：AppManager::switchToApp() 会先
       destroy() 再 init()，但重复 init() 不应在本已全屏的黑底上再叠一张。 */
    for (int i = 0; i < UI_CANVAS_MAX; i++) {
        if (s_canvases[i].obj != NULL &&
            strncmp(s_canvases[i].app_name, app_name, UI_CANVAS_NAME_MAX) == 0) {
            ESP_LOGW(TAG, "[UIService] App '%s' 的画布已存在，复用旧句柄", app_name);
            return (ui_canvas_handle_t)s_canvases[i].obj;
        }
    }

    /* 必须挂在 ui_prompt 的底屏上：弹窗显示时 lv_screen_active() 是弹窗，
       画布挂上去会随弹窗一起被销毁。 */
    lv_obj_t *base = (lv_obj_t *)ui_prompt_get_base_screen();
    if (base == NULL) {
        ESP_LOGE(TAG, "[UIService] 底屏尚未就绪，无法为 App 创建画布: %s", app_name);
        return NULL;
    }

    int slot = -1;
    for (int i = 0; i < UI_CANVAS_MAX; i++) {
        if (s_canvases[i].obj == NULL) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        ESP_LOGE(TAG, "[UIService] 画布登记表已满（上限 %d），无法为 App 创建画布: %s",
                 UI_CANVAS_MAX, app_name);
        return NULL;
    }

    lv_obj_t *canvas = lv_obj_create(base);
    if (canvas == NULL) {
        ESP_LOGE(TAG, "[UIService] LVGL 画布对象创建失败: %s", app_name);
        return NULL;
    }

    /* 全屏、纯黑、无边框、无滚动、无内边距：去掉主题给的默认样式后逐项设定。 */
    lv_obj_remove_style_all(canvas);
    lv_obj_set_pos(canvas, 0, 0);
    lv_obj_set_size(canvas, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    lv_obj_set_style_bg_color(canvas, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(canvas, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(canvas, 0, 0);
    lv_obj_set_style_radius(canvas, 0, 0);
    lv_obj_set_style_pad_all(canvas, 0, 0);
    lv_obj_set_scrollable(canvas, false);

    s_canvases[slot].obj = canvas;
    strncpy(s_canvases[slot].app_name, app_name, UI_CANVAS_NAME_MAX - 1);
    s_canvases[slot].app_name[UI_CANVAS_NAME_MAX - 1] = '\0';

    ESP_LOGI(TAG, "[UIService] 已为 App 创建全屏画布: %s（槽位 %d）", app_name, slot);
    return (ui_canvas_handle_t)canvas;
}

esp_err_t ui_service_destroy_app_canvas(ui_canvas_handle_t canvas) {
    if (!canvas) return ESP_ERR_INVALID_ARG;

    for (int i = 0; i < UI_CANVAS_MAX; i++) {
        if (s_canvases[i].obj == (lv_obj_t *)canvas) {
            ESP_LOGI(TAG, "[UIService] 销毁 App 画布: %s", s_canvases[i].app_name);
            /* 先释放本模块分配的像素层缓冲区（LVGL 只删对象，不会释放外部缓冲），
               再删除画布对象树。 */
            ui_draw_canvas_cleanup(canvas);
            lv_obj_delete(s_canvases[i].obj);
            s_canvases[i].obj = NULL;
            s_canvases[i].app_name[0] = '\0';
            return ESP_OK;
        }
    }

    /* 不在登记表里的句柄不是本服务发出去的，销毁它等于让别处持有悬空指针。 */
    ESP_LOGW(TAG, "[UIService] 画布句柄不在登记表中，拒绝销毁");
    return ESP_ERR_INVALID_ARG;
}

bool ui_service_security_prompt_active(void) {
    return ui_prompt_is_active();
}

/* ========================================================================= */
/*                        NotificationService 实现                           */
/* ========================================================================= */

esp_err_t notification_service_init(void) {
    ESP_LOGI(TAG, "[NotificationService] 已初始化");
    return ESP_OK;
}

esp_err_t notification_service_post(const char *title, const char *body,
                                     notification_priority_t prio) {
    if (!title || !body) return ESP_ERR_INVALID_ARG;

    notification_payload_t payload;
    strncpy(payload.title, title, sizeof(payload.title) - 1);
    payload.title[sizeof(payload.title) - 1] = '\0';
    strncpy(payload.body, body, sizeof(payload.body) - 1);
    payload.body[sizeof(payload.body) - 1] = '\0';
    payload.prio = prio;

    ESP_LOGI(TAG, "[NotificationService] 正在广播通知: '%s'", title);
    return event_bus_publish(EVENT_NOTIFICATION_POSTED, 0x6001, &payload, sizeof(payload));
}

/* ========================================================================= */
/*                          BatteryService 实现                              */
/* ========================================================================= */

esp_err_t battery_service_init(void) {
    ESP_LOGI(TAG, "[BatteryService] 已初始化");
    return ESP_OK;
}

esp_err_t battery_service_get_info(uint8_t *percent, bool *is_charging) {
    if (percent == NULL || is_charging == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    /* 先写安全默认值：读取失败时调用方不会拿到未初始化的栈内容。 */
    *percent     = 0;
    *is_charging = false;

    /* 电量读取失败必须上报：没接电池时驱动返回 ESP_ERR_NOT_FOUND，
       界面据此显示 "No battery"，而不是一个看似可信的 0%。
       旧实现忽略错误码，会把"没电池"与"电量 0%"混为一谈。 */
    esp_err_t err = battery_hal_get_percentage(percent);
    if (err != ESP_OK) {
        *percent = 0;
        return err;
    }

    bool usb_plugged = false;
    err = battery_hal_get_status(is_charging, &usb_plugged);
    if (err != ESP_OK) {
        *is_charging = false;
        return err;
    }

    return ESP_OK;
}

/* ========================================================================= */
/*                           RTCService 实现                                 */
/* ========================================================================= */

esp_err_t rtc_service_init(void) {
    ESP_LOGI(TAG, "[RTCService] 已初始化");
    return ESP_OK;
}

esp_err_t rtc_service_get_datetime(rtc_time_t *datetime) {
    return rtc_hal_get_time(datetime);
}

esp_err_t rtc_service_get_datetime_checked(rtc_time_t *datetime, bool *oscillator_stopped) {
    return rtc_hal_get_time_checked(datetime, oscillator_stopped);
}

esp_err_t rtc_service_set_datetime(const rtc_time_t *datetime) {
    return rtc_hal_set_time(datetime);
}

/* ========================================================================= */
/*                      全系统 Service 统一初始化                            */
/* ========================================================================= */

esp_err_t services_init_all(void) {
    ESP_LOGI(TAG, "========== 正在初始化全部系统服务 ==========");

    if (ui_service_init()          != ESP_OK) { ESP_LOGE(TAG, "UIService 初始化失败");       return ESP_FAIL; }
    /* 必须排在 UIService 之后：它要订阅 UIService 的空闲/活动事件。 */
    if (power_service_init()       != ESP_OK) { ESP_LOGW(TAG, "PowerService 初始化失败：熄屏/深睡不可用"); }
    if (notification_service_init() != ESP_OK) { ESP_LOGE(TAG, "NotificationService 初始化失败");  return ESP_FAIL; }
    if (battery_service_init()     != ESP_OK) { ESP_LOGE(TAG, "BatteryService 初始化失败");  return ESP_FAIL; }
    if (rtc_service_init()         != ESP_OK) { ESP_LOGE(TAG, "RTCService 初始化失败");      return ESP_FAIL; }

    /* IMU 只服务尘埃动画的重力方向。设备可能没有 IMU（或芯片坏掉），
       那时 App 退化为固定向下重力，其它功能不受影响，因此失败只告警。 */
    if (imu_service_init() != ESP_OK) {
        ESP_LOGW(TAG, "ImuService 初始化失败——重力方向将退化为固定向下");
    }

    /* 设置持久化：失败只警告。NVS 里还有与凭据相关的状态，settings_service_init()
       明确拒绝擦除分区；存储坏掉时设备应降级继续工作，而不是整机起不来。 */
    if (settings_service_init() != ESP_OK) {
        ESP_LOGW(TAG, "SettingsService 初始化失败——设置将无法持久化");
    }

    /* 亮度/音量服务只负责下发，自己不读 NVS（服务之间不得互相调用）。
       这里是**装配点**：由它把 SettingsService 里保存的值注入 DeviceService。
       不在这里做的话，用户保存的亮度/音量要等打开一次控制中心才生效。 */
    if (device_service_init() != ESP_OK) {
        ESP_LOGW(TAG, "DeviceService 初始化失败——亮度/音量可能未应用");
    }
    uint8_t saved_brightness = DEVICE_SERVICE_DEFAULT_BRIGHTNESS;
    uint8_t saved_volume     = DEVICE_SERVICE_DEFAULT_VOLUME;
    if (settings_service_get_u8(DEVICE_SERVICE_KEY_BRIGHTNESS, &saved_brightness,
                                DEVICE_SERVICE_DEFAULT_BRIGHTNESS) != ESP_OK) {
        ESP_LOGW(TAG, "读取已保存的亮度失败，使用默认值 %u%%",
                 (unsigned)saved_brightness);
    }
    if (settings_service_get_u8(DEVICE_SERVICE_KEY_VOLUME, &saved_volume,
                                DEVICE_SERVICE_DEFAULT_VOLUME) != ESP_OK) {
        ESP_LOGW(TAG, "读取已保存的音量失败，使用默认值 %u%%",
                 (unsigned)saved_volume);
    }
    if (device_service_set_brightness(saved_brightness) != ESP_OK) {
        ESP_LOGW(TAG, "下发已保存的亮度失败");
    }
    if (device_service_set_volume(saved_volume) != ESP_OK) {
        ESP_LOGW(TAG, "下发已保存的音量失败");
    }

    /* 蓝牙：失败只告警。控制中心的蓝牙页会显示 Off，认证器与其余界面照常工作。 */
    if (ble_service_init() != ESP_OK) {
        ESP_LOGW(TAG, "BleService 初始化失败——控制中心蓝牙不可用");
    }

    /* BOOT 键服务：button_hal 已在 hal_init_all() 里就绪。 */
    if (button_service_init() != ESP_OK) {
        ESP_LOGW(TAG, "ButtonService 初始化失败——BOOT 键事件不可用");
    }

    /* 计时服务：放在 SettingsService 之后——它直接读写同一个 NVS 命名空间
       以持久化闹钟。失败只警告，认证器与其余界面照常工作。 */
    if (timer_service_init() != ESP_OK) {
        ESP_LOGW(TAG, "TimerService 初始化失败——倒计时/秒表/闹钟不可用");
    }

    /* 手势识别：只在主任务轮询，失败只影响下拉/上滑手势。 */
    if (ui_input_init() != ESP_OK) {
        ESP_LOGW(TAG, "手势输入初始化失败——顶部下拉将不可用");
    }

    /* 音乐服务：没插 SD 卡是正常状态（扫描进入 FAILED 并提示 "No SD card"），
       初始化失败也只降级为“播放器不可用”，不能阻止设备启动。
       本服务不碰 NVS——音量持久化归控制中心的 ControlApp。 */
    if (music_service_init() != ESP_OK) {
        ESP_LOGW(TAG, "MusicService 初始化失败——音乐播放器不可用");
    }

    ESP_LOGI(TAG, "全部系统服务初始化完成（内部 RAM 空闲 %u，最大连续块 %u；PSRAM 空闲 %u）",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return ESP_OK;
}
