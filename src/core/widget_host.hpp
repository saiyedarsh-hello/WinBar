#pragma once

#include "core/widget.hpp"

#include <functional>
#include <memory>

namespace dw {

class App;

// Hosts a single IWidget inside a borderless, per-pixel-alpha layered Win32 window.
class WidgetHost {
public:
    WidgetHost(App& app, std::unique_ptr<IWidget> widget);
    ~WidgetHost();

    WidgetHost(const WidgetHost&) = delete;
    WidgetHost& operator=(const WidgetHost&) = delete;

    static bool register_window_class(HINSTANCE hinstance);

    bool create(HINSTANCE hinstance, int default_x, int default_y);
    void destroy();

    IWidget* widget() const { return widget_.get(); }
    HWND hwnd() const { return hwnd_; }
    bool is_visible() const { return visible_; }

    void set_visible(bool visible, bool persist = true);
    void set_position(int x, int y, bool persist = true);
    void apply_layer_mode();
    void apply_click_through();
    void apply_style_and_redraw();
    void request_redraw();
    void reschedule_timer();
    void handle_timer();

    // Renders the widget into an offscreen DIB buffer without needing a visible window (used by --self-test).
    bool render_offscreen_test(float dpi, UINT& out_w, UINT& out_h);

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    LRESULT handle_message(UINT msg, WPARAM wparam, LPARAM lparam);

    bool ensure_render_surface(UINT width_px, UINT height_px);
    void release_render_surface();
    bool render_and_present();
    void show_context_menu(POINT screen_pt);
    void clamp_to_virtual_screen(int& x, int& y, int w, int h) const;
    bool is_on_right_half() const;
    UINT current_width_px() const;
    UINT current_height_px() const;
    WidgetContext current_context() const;
    void client_to_logical(LPARAM lparam, float& lx, float& ly) const;
    std::wstring config_section() const;

    App& app_;
    std::unique_ptr<IWidget> widget_;
    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    bool visible_ = true;
    bool hovered_ = false;
    bool tracking_leave_ = false;
    bool dragging_ = false;
    bool pressing_interactive_ = false;
    bool over_interactive_ = false;
    bool updating_zorder_ = false;
    bool anchor_right_ = false;
    POINT drag_start_cursor_{};
    POINT drag_start_window_{};
    int pos_x_ = 40;
    int pos_y_ = 40;

    // Offscreen 32-bit premultiplied BGRA DIB + Direct2D DC render target.
    HDC mem_dc_ = nullptr;
    HBITMAP dib_bitmap_ = nullptr;
    HGDIOBJ old_bitmap_ = nullptr;
    UINT surface_w_ = 0;
    UINT surface_h_ = 0;
    ComPtr<ID2D1DCRenderTarget> dc_rt_;
};

} // namespace dw
