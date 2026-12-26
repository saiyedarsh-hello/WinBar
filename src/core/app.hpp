#pragma once

#include "core/config.hpp"
#include "core/graphics.hpp"
#include "core/top_bar.hpp"
#include "core/tray.hpp"
#include "core/widget.hpp"
#include "core/widget_host.hpp"

#include <memory>
#include <vector>

namespace dw {

class App {
public:
    App();
    ~App();

    bool initialize(HINSTANCE hinstance);
    int run();
    void quit();

    // Headless check used by `--self-test`.
    int run_self_test();

    GraphicsContext& graphics() { return graphics_; }
    ConfigStore& config() { return config_; }
    WidgetContext widget_context() { return { &graphics_, &config_, accent_, opacity_ }; }
    const std::vector<std::unique_ptr<WidgetHost>>& hosts() const { return hosts_; }

    AccentPreset accent() const { return accent_; }
    float opacity() const { return opacity_; }
    bool locked() const { return locked_; }
    bool click_through() const { return click_through_; }
    bool always_on_top() const { return always_on_top_; }
    bool should_be_topmost() const { return always_on_top_ || desktop_raised_; }
    bool snap_to_grid() const { return snap_to_grid_; }
    bool auto_align() const { return auto_align_; }
    bool top_bar_mode() const { return top_bar_mode_; }
    bool reserve_top_space() const { return reserve_top_space_; }
    bool pause_on_fullscreen() const { return pause_on_fullscreen_; }
    bool bar_show_media() const { return bar_show_media_; }
    bool bar_show_weather() const { return bar_show_weather_; }
    bool bar_show_stats() const { return bar_show_stats_; }
    bool bar_show_volume() const { return bar_show_volume_; }
    bool bar_show_battery() const { return bar_show_battery_; }
    bool start_with_windows() const;

    void set_accent(AccentPreset accent);
    void set_opacity(float opacity);
    void set_locked(bool locked);
    void set_click_through(bool enabled);
    void set_always_on_top(bool on_top);
    void set_snap_to_grid(bool snap);
    void set_auto_align(bool align);
    void set_top_bar_mode(bool enabled);
    void set_reserve_top_space(bool reserve);
    void set_pause_on_fullscreen(bool pause);
    void set_bar_show_media(bool show);
    void set_bar_show_weather(bool show);
    void set_bar_show_stats(bool show);
    void set_bar_show_volume(bool show);
    void set_bar_show_battery(bool show);
    void set_start_with_windows(bool enable);

    // Computes magnetic horizontal/vertical alignment against all other visible widgets.
    void apply_sibling_alignment(const WidgetHost* moving, int& x, int& y, int w, int h) const;

    void show_all_widgets();
    void reset_positions();
    bool should_pause_updates() const;

private:
    static LRESULT CALLBACK msg_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    static void CALLBACK win_event_proc(
        HWINEVENTHOOK hook,
        DWORD event,
        HWND hwnd,
        LONG id_object,
        LONG id_child,
        DWORD event_thread,
        DWORD event_time);
    void create_floating_widgets();
    void destroy_floating_widgets();
    void install_desktop_hooks();
    void remove_desktop_hooks();
    void schedule_layer_sync();
    void sync_desktop_layer();
    void load_settings();
    void compute_default_position(size_t index, const WidgetSize& logical_size, int& out_x, int& out_y) const;

    HINSTANCE hinstance_ = nullptr;
    HWND msg_hwnd_ = nullptr;
    HWINEVENTHOOK fg_hook_ = nullptr;
    HWINEVENTHOOK min_hook_ = nullptr;
    HWINEVENTHOOK restore_hook_ = nullptr;
    UINT taskbar_created_msg_ = 0;
    GraphicsContext graphics_;
    ConfigStore config_;
    WidgetRegistry registry_;
    std::vector<std::unique_ptr<WidgetHost>> hosts_;
    TopBar top_bar_;
    TrayIcon tray_;

    AccentPreset accent_ = AccentPreset::SignalOrange;
    float opacity_ = 0.96f;
    bool locked_ = false;
    bool click_through_ = false;
    bool always_on_top_ = false;
    bool desktop_raised_ = false;
    bool snap_to_grid_ = false;
    bool auto_align_ = true;
    bool top_bar_mode_ = true;
    bool reserve_top_space_ = true;
    bool pause_on_fullscreen_ = true;
    bool bar_show_media_ = true;
    bool bar_show_weather_ = true;
    bool bar_show_stats_ = true;
    bool bar_show_volume_ = true;
    bool bar_show_battery_ = true;
};

} // namespace dw
