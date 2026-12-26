#pragma once

#include "core/widget.hpp"
#include "core/audio_mixer.hpp"
#include "core/weather_service.hpp"

#include <memory>
#include <vector>

namespace dw {

class App;
class ClockWidget;
class SystemStatsWidget;
class MediaWidget;
class CalendarWidget;

// Sleek macOS-style top bar with a seamless, pitch-black morphing Dynamic Notch drawer.
// Reserves top screen space via SHAppBarMessage, stays pinned above Win+D / 4-finger gestures,
// and smoothly animates (60 FPS) into wide horizontal notch cards for Media, Clock, and System Stats.
class TopBar {
public:
    explicit TopBar(App& app);
    ~TopBar();

    TopBar(const TopBar&) = delete;
    TopBar& operator=(const TopBar&) = delete;

    static bool register_window_classes(HINSTANCE hinstance);

    bool create(HINSTANCE hinstance);
    void destroy();
    void close_popover();
    void refresh_layout();
    void apply_reserve_space();
    void apply_style_and_redraw();
    void ensure_on_top();
    void handle_explorer_restart();
    bool is_active() const { return bar_hwnd_ != nullptr; }

    static constexpr float kLogicalBarHeight = 28.0f;

private:
    enum class BarZone {
        None,
        Brand,
        Media,
        Calendar,
        Weather,
        Clock,
        Stats,
        Volume,
        Battery,
    };

    enum class NotchBtn {
        None,
        Prev,
        PlayPause,
        Next,
    };

    static LRESULT CALLBACK bar_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK popover_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    LRESULT handle_bar_msg(UINT msg, WPARAM wparam, LPARAM lparam);
    LRESULT handle_popover_msg(UINT msg, WPARAM wparam, LPARAM lparam);

    void register_appbar();
    void unregister_appbar();
    void position_appbar();

    void compute_zones();
    BarZone hit_test_zone(float lx, float ly) const;
    void target_notch_edges(BarZone zone, float& out_left, float& out_right, float& out_h) const;
    void open_popover(BarZone zone);
    void step_animation();
    void begin_high_res_timer();
    void end_high_res_timer();
    void show_brand_menu();
    void show_popover_menu(POINT screen_pt);

    void update_bar_art(ID2D1RenderTarget* rt);
    void update_notch_art(ID2D1RenderTarget* rt);
    void ensure_planet_bitmaps(ID2D1RenderTarget* rt);
    bool render_bar();
    bool render_notch();
    void render_media_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off);
    void render_calendar_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off);
    void render_weather_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off);
    void render_clock_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off);
    void render_stats_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off);
    void render_volume_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off);
    void render_battery_notch(ID2D1RenderTarget* rt, float left, float width, float height, float alpha, float y_off);
    NotchBtn hit_test_media_btn(float lx, float ly) const;
    bool handle_calendar_click(float lx, float ly);
    bool handle_weather_click(float lx, float ly);
    bool handle_volume_down(float lx, float ly);
    void handle_volume_drag(float lx);
    void sync_audio_state(bool include_sessions);
    void sync_calendar_anim_items(bool snap);
    bool step_calendar_animations(float dt);
    void step_bar_transition();
    void reschedule_notch_timer();

    bool ensure_surface(
        HDC& dc,
        HBITMAP& bmp,
        HGDIOBJ& old_bmp,
        ComPtr<ID2D1DCRenderTarget>& rt,
        UINT& cur_w,
        UINT& cur_h,
        UINT target_w,
        UINT target_h);
    void release_surface(HDC& dc, HBITMAP& bmp, HGDIOBJ& old_bmp, ComPtr<ID2D1DCRenderTarget>& rt, UINT& cur_w, UINT& cur_h);

    App& app_;
    HINSTANCE hinstance_ = nullptr;
    HWND bar_hwnd_ = nullptr;
    HWND popover_hwnd_ = nullptr;
    UINT dpi_ = 96;
    UINT bar_w_px_ = 1280;
    UINT bar_h_px_ = 28;
    int bar_x_ = 0;
    int bar_y_ = 0;
    bool appbar_registered_ = false;
    bool hidden_for_fs_ = false;
    bool yielded_to_overlay_ = false;
    UINT appbar_callback_msg_ = 0;

    // Shared widget instances (zero duplicate WinRT/polling overhead).
    std::unique_ptr<ClockWidget> clock_widget_;
    std::unique_ptr<SystemStatsWidget> stats_widget_;
    std::unique_ptr<MediaWidget> media_widget_;
    std::unique_ptr<CalendarWidget> calendar_widget_;

    // Interactive bar hit zones (96-DPI logical coordinates).
    D2D1_RECT_F zone_brand_{};
    D2D1_RECT_F zone_media_{};
    D2D1_RECT_F zone_calendar_{};
    D2D1_RECT_F zone_weather_{};
    D2D1_RECT_F zone_clock_{};
    D2D1_RECT_F zone_stats_{};
    D2D1_RECT_F zone_volume_{};
    D2D1_RECT_F zone_battery_{};
    bool media_chip_visible_ = false;
    float media_vis_t_ = 0.0f;         // smooth 0..1 bar chip transition when music starts/stops
    bool bar_anim_active_ = false;
    int64_t bar_last_qpc_ = 0;
    BarZone hovered_zone_ = BarZone::None;
    bool tracking_bar_leave_ = false;

    // Morphing Dynamic Notch animation state (tracks exact left/right edges for corner-aware opening!).
    BarZone active_zone_ = BarZone::None;     // logical open tab (None when closing/closed)
    BarZone visual_zone_ = BarZone::None;     // tab currently being drawn (persists during close fade!)
    bool notch_visible_ = false;
    bool notch_closing_ = false;
    bool high_res_timer_active_ = false;
    float open_t_ = 0.0f;                     // 0..1 open/close progress
    float content_t_ = 0.0f;                  // 0..1 cross-fade when switching tabs
    float cur_left_ = 0.0f;                   // current morphed notch left edge (bar logical coords)
    float cur_right_ = 200.0f;                // current morphed notch right edge (bar logical coords)
    float cur_h_ = 0.0f;                      // current morphed notch height (logical px)
    float start_left_ = 0.0f;
    float start_right_ = 200.0f;
    float target_left_ = 0.0f;
    float target_right_ = 420.0f;
    float target_h_ = 114.0f;
    int64_t qpc_freq_ = 0;
    int64_t last_qpc_ = 0;

    // Fixed max-size notch overlay surface (zero DIB reallocations during animation).
    int notch_wnd_x_ = 0;
    int notch_wnd_y_ = 0;
    UINT notch_wnd_w_ = 480;
    UINT notch_wnd_h_ = 140;

    // Interactive media button hit positions (inside notch window logical coords).
    D2D1_POINT_2F prev_btn_c_{};
    D2D1_POINT_2F play_btn_c_{};
    D2D1_POINT_2F next_btn_c_{};
    NotchBtn hovered_btn_ = NotchBtn::None;
    bool notch_tracking_leave_ = false;
    bool notch_pressing_ = false;

    // SEPARATE album-art bitmap caches for bar_rt_ and pop_rt_ (prevents per-frame WIC re-decoding!).
    ComPtr<ID2D1Bitmap> bar_art_bmp_;
    uint64_t bar_art_version_ = 0;
    ID2D1RenderTarget* bar_art_rt_ = nullptr;

    ComPtr<ID2D1Bitmap> notch_art_bmp_;
    D2D1_COLOR_F art_glow_color_ = D2D1::ColorF(1.00f, 0.31f, 0.10f, 1.0f);
    bool has_art_glow_ = false;
    uint64_t notch_art_version_ = 0;
    ID2D1RenderTarget* notch_art_rt_ = nullptr;

    // Pre-rendered photorealistic shaded Earth & Moon globe bitmaps (64x64 supersampled, 0% runtime CPU).
    ComPtr<ID2D1Bitmap> earth_bmp_;
    ComPtr<ID2D1Bitmap> moon_bmp_;
    ID2D1RenderTarget* planet_rt_ = nullptr;

    // Smooth per-task animation entries (add slide-in, check pop + strikethrough wipe, delete collapse).
    struct CalTaskAnimItem {
        std::wstring text;
        bool done = false;
        size_t model_index = 0; // valid when !exiting
        bool exiting = false;
        float enter_t = 1.0f;   // 0..1 slide & fade in
        float exit_t = 0.0f;    // 0..1 collapse & fade out
        float check_t = 0.0f;   // 0..1 check fill + pop
        float strike_t = 0.0f;  // 0..1 strikethrough wipe
    };
    std::vector<CalTaskAnimItem> cal_anim_items_;
    int cal_anim_date_key_ = 0;
    bool cal_tasks_animating_ = false;
    int64_t cal_anim_last_qpc_ = 0;

    // Interactive Calendar & Task hit state (notch window logical coords).
    D2D1_RECT_F cal_prev_rect_{};
    D2D1_RECT_F cal_today_rect_{};
    D2D1_RECT_F cal_next_rect_{};
    D2D1_RECT_F cal_add_btn_rect_{};
    D2D1_RECT_F cal_input_rect_{};
    D2D1_RECT_F cal_grid_origin_{}; // left=x0, top=y0, right=cell_w, bottom=cell_h
    std::vector<D2D1_RECT_F> cal_task_row_rects_;
    std::vector<D2D1_RECT_F> cal_task_check_rects_;
    std::vector<D2D1_RECT_F> cal_task_del_rects_;
    std::vector<size_t> cal_task_model_indices_;
    int cal_hover_task_ = -1;
    int cal_scroll_offset_ = 0;
    bool cal_input_focused_ = false;
    bool cal_over_interactive_ = false;
    std::wstring cal_input_text_;
    uint64_t cal_caret_tick_ = 0;

    // Weather service & interactive hit rects.
    WeatherService weather_service_;
    WeatherData weather_data_;
    bool weather_fahrenheit_ = false;
    D2D1_RECT_F wx_refresh_rect_{};
    D2D1_RECT_F wx_unit_rect_{};
    bool wx_over_interactive_ = false;

    // Core Audio Volume & Per-App Volume Mixer state.
    AudioMixer audio_mixer_;
    float master_vol_ = 0.5f;
    bool master_muted_ = false;
    std::wstring audio_device_name_ = L"Speakers";
    std::vector<AudioAppSession> audio_sessions_;
    int audio_scroll_offset_ = 0;
    D2D1_RECT_F vol_master_mute_rect_{};
    D2D1_RECT_F vol_master_slider_rect_{};
    std::vector<D2D1_RECT_F> vol_app_mute_rects_;
    std::vector<D2D1_RECT_F> vol_app_slider_rects_;
    std::vector<std::wstring> vol_app_session_ids_;
    int vol_dragging_target_ = -2; // -2=none, -1=master, >=0=app index in audio_sessions_
    bool vol_over_interactive_ = false;

    // Cached battery state for quick bar/drawer rendering.
    bool bat_present_ = false;
    bool bat_charging_ = false;
    bool bat_saver_ = false;
    int bat_pct_ = 100;
    DWORD bat_life_sec_ = static_cast<DWORD>(-1);

    // Cached DirectWrite text formats.
    ComPtr<IDWriteTextFormat> bar_bold_fmt_;
    ComPtr<IDWriteTextFormat> bar_med_fmt_;
    ComPtr<IDWriteTextFormat> bar_small_fmt_;
    ComPtr<IDWriteTextFormat> notch_hero_fmt_;
    ComPtr<IDWriteTextFormat> notch_title_fmt_;
    ComPtr<IDWriteTextFormat> notch_sub_fmt_;
    ComPtr<IDWriteTextFormat> notch_badge_fmt_;
    ComPtr<IDWriteTextFormat> notch_num_fmt_;
    ComPtr<IDWriteTextFormat> notch_num_sm_fmt_;
    ComPtr<IDWriteTextFormat> notch_right_fmt_;
    ComPtr<IDWriteTextFormat> cal_day_fmt_;
    ComPtr<IDWriteTextFormat> cal_hdr_fmt_;
    ComPtr<IDWriteTextFormat> cal_icon_num_fmt_;

    // Layered surfaces.
    HDC bar_dc_ = nullptr;
    HBITMAP bar_bmp_ = nullptr;
    HGDIOBJ bar_old_bmp_ = nullptr;
    UINT bar_surf_w_ = 0;
    UINT bar_surf_h_ = 0;
    ComPtr<ID2D1DCRenderTarget> bar_rt_;

    HDC pop_dc_ = nullptr;
    HBITMAP pop_bmp_ = nullptr;
    HGDIOBJ pop_old_bmp_ = nullptr;
    UINT pop_surf_w_ = 0;
    UINT pop_surf_h_ = 0;
    ComPtr<ID2D1DCRenderTarget> pop_rt_;
};

} // namespace dw
