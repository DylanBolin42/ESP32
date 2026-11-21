/**
 * @file MusicApp.h
 * @brief 音乐播放器界面 App（注册名 "music"）
 *
 * @details
 * 本 App 只做两件事：把 `MusicService` 的状态画成界面，把触摸/BOOT 事件翻译成
 * 服务控制调用。它**不包含** `lvgl.h`、`hal_layer/` 或 `drivers/` 头文件。
 *
 * 界面分两页：
 *   - 列表页：可拖动的曲目滚动列表（`Apps::UiScrollList`，每屏 5 条）、顶部
 *     筛选按钮、扫描进度 / 无卡提示、右下角 "Now" 返回播放页；
 *   - 播放页：曲名、艺术家、`MM:SS / MM:SS` 进度、进度条、上一首/播放暂停/
 *     下一首、播放模式、返回列表。
 *
 * 列表的拖动、吸附与高亮由 `UiScrollList` 自己完成：滚动不触发整页 rebuild，
 * 只有扫描阶段 / 筛选视图变化才重建界面。
 *
 * 所有绘制都在主任务（`AppManager::update()` → `update()/draw()` 路径）执行。
 * `update()` 每帧只读取服务状态并比较缓存，只有值变了才改文本或重建界面。
 */

#ifndef MUSIC_APP_H
#define MUSIC_APP_H

#include "App.h"
#include "UiWidgets.h"
#include "services/MusicService.h"
#include "services/ui_draw.h"
#include "services/ui_events.h"

namespace Apps {

/**
 * @brief 音乐播放器 App
 */
class MusicApp : public AppFramework::App {
public:
    /**
     * @brief 申请画布并复位界面状态
     *
     * @details
     * 传入参数：无
     * 做哪些处理：调用 ui_service_create_app_canvas("music")；把视图复位到
     *            列表页，并置位首次重建标志。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     *   - ESP_FAIL: 画布创建失败
     */
    esp_err_t init() override;

    /**
     * @brief 轮询服务状态（每帧调用）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：读取扫描/播放状态快照，与缓存比较；状态、曲目、扫描阶段
     *            变化时置位重建标志，其余交给 draw() 做就地文本更新。
     * 返回哪些值：无
     */
    void update() override;

    /**
     * @brief 应用界面变更（每帧调用）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：有重建标志时 ui_draw_reset() 后整体重建；否则只就地更新
     *            进度、时间、播放/暂停标签等高频变化文本。
     * 返回哪些值：无
     */
    void draw() override;

    /**
     * @brief 处理触摸与 BOOT 事件
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息；触摸载荷只在回调期间有效，这里立即拷走坐标
     * 做哪些处理：按下/移动记录坐标，抬起时按坐标做命中判定并调用服务；
     *            BOOT 按下切换播放/暂停并**消费**该事件（返回 true）。
     * 返回哪些值：
     *   - true: 事件已消费
     *   - false: 交给 AppManager 默认路由
     */
    bool onEvent(const event_message_t *event_msg) override;

    /**
     * @brief 释放画布
     *
     * @details
     * 传入参数：无
     * 做哪些处理：调用 ui_service_destroy_app_canvas()。**不停止播放**——
     *            切到别的 App 时音乐可以继续在后台播放。
     * 返回哪些值：无
     */
    void destroy() override;

    /**
     * @brief 返回注册名（必须恰好是 "music"，菜单按注册名枚举）
     */
    const char *getName() const override { return "music"; }

private:
    enum class View {
        LIST = 0,
        PLAYER,
    };

    enum class Overlay {
        NONE = 0,
        TYPE_MENU,
        GROUP_MENU,
    };

    void rebuild();
    void build_list();
    void build_player();
    void build_type_menu();
    void build_group_menu();
    void apply_inplace_updates();
    void reset_inplace_cache();
    void reset_player_cache();

    void handle_tap(int16_t x, int16_t y);
    void handle_list_tap(int16_t x, int16_t y);
    void handle_player_tap(int16_t x, int16_t y);
    void handle_type_menu_tap(int16_t x, int16_t y);
    void handle_group_menu_tap(int16_t x, int16_t y);

    /**
     * @brief 滚动列表的行文本回调
     *
     * @details
     * 传入参数：
     *   - ctx: [in] MusicApp 实例
     *   - index: [in] 当前视图里的曲目下标
     *   - primary / secondary: [out] 主/次文本缓冲
     * 做哪些处理：从 MusicService 取一条曲目，主行写曲名、次行写艺术家；
     *            取不到时两行都写空串（每帧都会调用，不能打日志）。
     * 返回哪些值：无
     */
    static void list_binder(void *ctx, int index, char *primary, size_t primary_cap,
                            char *secondary, size_t secondary_cap);

    void toggle_play_pause();
    void cycle_mode();
    void open_player_from_list();
    void play_track(uint16_t index);
    void sync_list_state();
    int  current_view_index() const;
    bool has_now_track() const;
    void set_notice(const char *text, uint32_t duration_ms);
    uint16_t group_page_count() const;

    ui_canvas_handle_t m_canvas{nullptr};

    View    m_view{View::LIST};
    Overlay m_overlay{Overlay::NONE};

    music_status_t      m_last_status{};
    music_scan_status_t m_last_scan{};
    bool                m_have_status{false};
    bool                m_have_scan{false};
    bool                m_service_available{true};

    /* 列表状态 */
    int                 m_group_page{0};
    music_filter_type_t m_menu_type{MUSIC_FILTER_ARTIST};

    /* 曲目滚动列表（只在列表页、扫描完成后创建） */
    UiScrollList m_list;
    bool         m_list_active{false};
    bool         m_list_gesture{false};         /**< 当前手势由列表接管 */
    bool         m_pending_scroll_to_current{false};

    /* 只在重建时创建、之后就地更新的对象 */
    ui_item_handle_t m_h_filter_label{nullptr};
    ui_item_handle_t m_h_page_label{nullptr};
    ui_item_handle_t m_h_scan_label{nullptr};
    ui_item_handle_t m_h_notice{nullptr};
    ui_item_handle_t m_h_now_bg{nullptr};
    ui_item_handle_t m_h_now_label{nullptr};
    ui_item_handle_t m_h_time{nullptr};
    ui_item_handle_t m_h_progress{nullptr};
    ui_item_handle_t m_h_play_label{nullptr};
    ui_item_handle_t m_h_mode_label{nullptr};

    /* 就地更新用的“上次画上去的值” */
    uint32_t              m_disp_pos_sec{0xFFFFFFFFu};
    uint32_t              m_disp_dur_sec{0xFFFFFFFFu};
    int32_t               m_disp_progress_w{-1};
    music_playback_state_t m_disp_state{MUSIC_STATE_STOPPED};
    music_play_mode_t     m_disp_mode{MUSIC_MODE_SEQUENTIAL};
    uint32_t              m_disp_scan_count{0xFFFFFFFFu};
    uint32_t              m_disp_list_count{0xFFFFFFFFu};
    bool                  m_disp_has_now{false};

    /* 提示条（M4A 不支持等） */
    char     m_notice[64]{};
    uint32_t m_notice_until_ms{0};

    /* 触摸：载荷指针只在回调期间有效，必须立即拷贝 */
    int16_t m_down_x{0};
    int16_t m_down_y{0};
    int16_t m_last_x{0};
    int16_t m_last_y{0};
    bool    m_down{false};

    bool m_need_rebuild{false};
};

}  // namespace Apps

#endif // MUSIC_APP_H
