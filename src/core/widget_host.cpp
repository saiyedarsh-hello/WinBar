#include "core/widget_host.hpp"
#include "core/app.hpp"

#include <windowsx.h>
#include <algorithm>
#include <cmath>

namespace dw {

namespace {

constexpr wchar_t kWidgetClassName[] = L"DeskWidgets.LayeredHost";
constexpr UINT_PTR kTickTimerId = 1;
constexpr int kSnapGridPx = 16;

// Common per-widget context menu commands (outside widget's 2000..2999 range).
enum CommonMenuCmd : UINT {
    CMD_HIDE_WIDGET     = 3001,
    CMD_RESET_POSITION  = 3002,
    CMD_LOCK_POSITION   = 3003,
    CMD_ALWAYS_ON_TOP   = 3004,
    CMD_SNAP_GRID       = 3005,
    CMD_CLICK_THROUGH   = 3006,
    CMD_PAUSE_FS        = 3007,
    CMD_AUTO_ALIGN      = 3008,
    CMD_OPACITY_60      = 3010,
    CMD_OPACITY_75      = 3011,
    CMD_OPACITY_90      = 3012,
    CMD_OPACITY_100     = 3013,
    CMD_ACCENT_BASE     = 3020, // 3020..3024
    CMD_EXIT_APP        = 3099,
};

} // namespace

WidgetHost::WidgetHost(App& app, std::unique_ptr<IWidget> widget)
    : app_(app), widget_(std::move(widget)) {}

WidgetHost::~WidgetHost() {
    destroy();
}

bool WidgetHost::register_window_class(HINSTANCE hinstance) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WidgetHost::wnd_proc;
    wc.hInstance = hinstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWidgetClassName;
    return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

std::wstring WidgetHost::config_section() const {
    return L"widget." + widget_->id();
}

UINT WidgetHost::current_width_px() const {
    const float scale = static_cast<float>(dpi_) / 96.0f;
    return std::max(1u, static_cast<UINT>(std::lround(widget_->logical_size().width * scale)));
}

UINT WidgetHost::current_height_px() const {
    const float scale = static_cast<float>(dpi_) / 96.0f;
    return std::max(1u, static_cast<UINT>(std::lround(widget_->logical_size().height * scale)));
}

WidgetContext WidgetHost::current_context() const {
    WidgetContext ctx = app_.widget_context();
    ctx.hovered = hovered_;
    return ctx;
}

void WidgetHost::client_to_logical(LPARAM lparam, float& lx, float& ly) const {
    const float scale = static_cast<float>(dpi_) / 96.0f;
    lx = static_cast<float>(GET_X_LPARAM(lparam)) / scale;
    ly = static_cast<float>(GET_Y_LPARAM(lparam)) / scale;
}

bool WidgetHost::create(HINSTANCE hinstance, int default_x, int default_y) {
    auto& cfg = app_.config();
    const std::wstring sec = config_section();

    visible_ = cfg.get_bool(sec, L"visible", true);
    pos_x_ = cfg.get_int(sec, L"x", default_x);
    pos_y_ = cfg.get_int(sec, L"y", default_y);

    widget_->on_init(app_.widget_context());

    DWORD ex_style = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    if (app_.click_through()) {
        ex_style |= WS_EX_TRANSPARENT;
    }
    if (app_.always_on_top()) {
        ex_style |= WS_EX_TOPMOST;
    }

    hwnd_ = CreateWindowExW(
        ex_style,
        kWidgetClassName,
        widget_->display_name().c_str(),
        WS_POPUP,
        pos_x_,
        pos_y_,
        10,
        10,
        nullptr,
        nullptr,
        hinstance,
        this);
    if (!hwnd_) {
        return false;
    }

    dpi_ = GetDpiForWindow(hwnd_);
    if (dpi_ == 0) dpi_ = 96;

    const int w_px = static_cast<int>(current_width_px());
    const int h_px = static_cast<int>(current_height_px());
    clamp_to_virtual_screen(pos_x_, pos_y_, w_px, h_px);

    // Sample initial data before first draw.
    widget_->tick();
    render_and_present();

    apply_layer_mode();
    if (visible_) {
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        reschedule_timer();
    }
    return true;
}

void WidgetHost::destroy() {
    if (hwnd_) {
        KillTimer(hwnd_, kTickTimerId);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    release_render_surface();
}

void WidgetHost::set_visible(bool visible, bool persist) {
    visible_ = visible;
    if (persist) {
        app_.config().set_bool(config_section(), L"visible", visible_);
    }
    if (!hwnd_) return;

    if (visible_) {
        widget_->tick();
        render_and_present();
        apply_layer_mode();
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        reschedule_timer();
    } else {
        KillTimer(hwnd_, kTickTimerId);
        ShowWindow(hwnd_, SW_HIDE);
    }
}

bool WidgetHost::is_on_right_half() const {
    if (!hwnd_) return true;
    HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return true;
    const int center_x = pos_x_ + static_cast<int>(surface_w_) / 2;
    const int mon_mid = (mi.rcMonitor.left + mi.rcMonitor.right) / 2;
    return center_x >= mon_mid;
}

void WidgetHost::set_position(int x, int y, bool persist) {
    const int w_px = static_cast<int>(current_width_px());
    const int h_px = static_cast<int>(current_height_px());
    clamp_to_virtual_screen(x, y, w_px, h_px);
    pos_x_ = x;
    pos_y_ = y;

    if (persist) {
        const float scale = static_cast<float>(dpi_) / 96.0f;
        const int collapsed_w = std::max(1, static_cast<int>(std::lround(widget_->collapsed_logical_size().width * scale)));
        const int save_x = (anchor_right_ && w_px > collapsed_w) ? (pos_x_ + w_px - collapsed_w) : pos_x_;
        app_.config().set_int(config_section(), L"x", save_x);
        app_.config().set_int(config_section(), L"y", pos_y_);
    }
    if (hwnd_) {
        SetWindowPos(
            hwnd_,
            nullptr,
            pos_x_,
            pos_y_,
            0,
            0,
            SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
    }
}

void WidgetHost::apply_layer_mode() {
    if (!hwnd_) return;
    updating_zorder_ = true;
    if (app_.should_be_topmost()) {
        SetWindowPos(hwnd_, HWND_TOPMOST, pos_x_, pos_y_, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    } else {
        // Explicitly clear WS_EX_TOPMOST before moving back behind normal application windows.
        SetWindowPos(hwnd_, HWND_NOTOPMOST, pos_x_, pos_y_, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(hwnd_, HWND_BOTTOM, pos_x_, pos_y_, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    if (visible_ && (IsIconic(hwnd_) || !IsWindowVisible(hwnd_))) {
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    }
    updating_zorder_ = false;
}

void WidgetHost::apply_click_through() {
    if (!hwnd_) return;
    LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    if (app_.click_through()) {
        ex |= WS_EX_TRANSPARENT;
    } else {
        ex &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT);
    }
    SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex);
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void WidgetHost::apply_style_and_redraw() {
    widget_->on_style_changed(app_.widget_context());
    if (visible_ && hwnd_) {
        render_and_present();
    }
}

void WidgetHost::request_redraw() {
    if (visible_ && hwnd_) {
        render_and_present();
    }
}

void WidgetHost::reschedule_timer() {
    if (!hwnd_ || !visible_) return;
    KillTimer(hwnd_, kTickTimerId);
    const UINT delay_ms = widget_->next_tick_delay_ms();
    if (delay_ms > 0) {
        SetTimer(hwnd_, kTickTimerId, delay_ms, nullptr);
    }
}

void WidgetHost::handle_timer() {
    if (!visible_ || !hwnd_) return;

    // Skip sampling and redraw when paused (e.g. fullscreen game/video/presentation).
    if (!app_.should_pause_updates()) {
        if (widget_->tick()) {
            render_and_present();
        }
    }

    reschedule_timer();
}

bool WidgetHost::ensure_render_surface(UINT width_px, UINT height_px) {
    if (dc_rt_ && mem_dc_ && dib_bitmap_ && surface_w_ == width_px && surface_h_ == height_px) {
        return true;
    }

    release_render_surface();

    HDC screen_dc = GetDC(nullptr);
    mem_dc_ = CreateCompatibleDC(screen_dc);
    ReleaseDC(nullptr, screen_dc);
    if (!mem_dc_) return false;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(width_px);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(height_px); // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    dib_bitmap_ = CreateDIBSection(mem_dc_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib_bitmap_) {
        release_render_surface();
        return false;
    }
    old_bitmap_ = SelectObject(mem_dc_, dib_bitmap_);

    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(dpi_),
        static_cast<float>(dpi_),
        D2D1_RENDER_TARGET_USAGE_NONE,
        D2D1_FEATURE_LEVEL_DEFAULT);

    HRESULT hr = app_.graphics().d2d_factory()->CreateDCRenderTarget(&props, &dc_rt_);
    if (FAILED(hr)) {
        release_render_surface();
        return false;
    }

    dc_rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    dc_rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    surface_w_ = width_px;
    surface_h_ = height_px;
    return true;
}

void WidgetHost::release_render_surface() {
    dc_rt_.Reset();
    if (mem_dc_ && old_bitmap_) {
        SelectObject(mem_dc_, old_bitmap_);
        old_bitmap_ = nullptr;
    }
    if (dib_bitmap_) {
        DeleteObject(dib_bitmap_);
        dib_bitmap_ = nullptr;
    }
    if (mem_dc_) {
        DeleteDC(mem_dc_);
        mem_dc_ = nullptr;
    }
    surface_w_ = 0;
    surface_h_ = 0;
}

bool WidgetHost::render_and_present() {
    if (!hwnd_) return false;
    const UINT prev_w = surface_w_;
    const UINT w_px = current_width_px();
    const UINT h_px = current_height_px();

    // When an expandable widget changes width, pin its right edge if positioned on the right half of the screen.
    if (prev_w > 0 && w_px != prev_w) {
        const float scale = static_cast<float>(dpi_) / 96.0f;
        const UINT collapsed_w = std::max(1u, static_cast<UINT>(std::lround(widget_->collapsed_logical_size().width * scale)));
        if (prev_w == collapsed_w) {
            anchor_right_ = is_on_right_half();
        }
        if (anchor_right_) {
            pos_x_ += static_cast<int>(prev_w) - static_cast<int>(w_px);
        }
        clamp_to_virtual_screen(pos_x_, pos_y_, static_cast<int>(w_px), static_cast<int>(h_px));
    }

    if (!ensure_render_surface(w_px, h_px)) {
        return false;
    }

    const RECT bind_rect{ 0, 0, static_cast<LONG>(w_px), static_cast<LONG>(h_px) };
    if (FAILED(dc_rt_->BindDC(mem_dc_, &bind_rect))) {
        return false;
    }

    dc_rt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    dc_rt_->BeginDraw();
    dc_rt_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    widget_->render(dc_rt_.Get(), current_context());
    const HRESULT hr = dc_rt_->EndDraw();
    if (FAILED(hr)) {
        if (hr == D2DERR_RECREATE_TARGET) {
            release_render_surface();
        }
        return false;
    }

    POINT dst_pt{ pos_x_, pos_y_ };
    POINT src_pt{ 0, 0 };
    SIZE wnd_size{ static_cast<LONG>(w_px), static_cast<LONG>(h_px) };
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.BlendFlags = 0;
    blend.SourceConstantAlpha = static_cast<BYTE>(std::clamp(app_.opacity(), 0.15f, 1.0f) * 255.0f);
    blend.AlphaFormat = AC_SRC_ALPHA;

    return UpdateLayeredWindow(
        hwnd_,
        nullptr,
        &dst_pt,
        &wnd_size,
        mem_dc_,
        &src_pt,
        0,
        &blend,
        ULW_ALPHA) != FALSE;
}

bool WidgetHost::render_offscreen_test(float dpi, UINT& out_w, UINT& out_h) {
    dpi_ = static_cast<UINT>(dpi);
    const UINT w_px = current_width_px();
    const UINT h_px = current_height_px();
    out_w = w_px;
    out_h = h_px;

    widget_->on_init(app_.widget_context());
    widget_->tick();
    widget_->tick();

    if (!ensure_render_surface(w_px, h_px)) return false;
    const RECT bind_rect{ 0, 0, static_cast<LONG>(w_px), static_cast<LONG>(h_px) };
    if (FAILED(dc_rt_->BindDC(mem_dc_, &bind_rect))) return false;

    dc_rt_->SetDpi(dpi, dpi);
    dc_rt_->BeginDraw();
    dc_rt_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    widget_->render(dc_rt_.Get(), app_.widget_context());
    const HRESULT hr = dc_rt_->EndDraw();
    release_render_surface();
    return SUCCEEDED(hr);
}

void WidgetHost::clamp_to_virtual_screen(int& x, int& y, int w, int h) const {
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) return;

    const int max_x = vx + vw - w;
    const int max_y = vy + vh - h;
    x = std::clamp(x, vx, std::max(vx, max_x));
    y = std::clamp(y, vy, std::max(vy, max_y));
}

void WidgetHost::show_context_menu(POINT screen_pt) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    // Widget-specific options first.
    const int initial_count = GetMenuItemCount(menu);
    widget_->populate_menu(menu, kWidgetMenuCmdBase);
    if (GetMenuItemCount(menu) > initial_count) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }

    // Accent submenu.
    HMENU accent_menu = CreatePopupMenu();
    const AccentPreset current_accent = app_.accent();
    for (int i = 0; i < 5; ++i) {
        const auto preset = static_cast<AccentPreset>(i);
        UINT flags = MF_STRING | (preset == current_accent ? MF_CHECKED : 0);
        AppendMenuW(accent_menu, flags, CMD_ACCENT_BASE + i, get_accent_palette(preset).name);
    }
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(accent_menu), L"Accent Color");

    // Opacity submenu.
    HMENU opacity_menu = CreatePopupMenu();
    const int op_pct = static_cast<int>(std::lround(app_.opacity() * 100.0f));
    AppendMenuW(opacity_menu, MF_STRING | (op_pct <= 65 ? MF_CHECKED : 0), CMD_OPACITY_60, L"60%");
    AppendMenuW(opacity_menu, MF_STRING | (op_pct > 65 && op_pct <= 82 ? MF_CHECKED : 0), CMD_OPACITY_75, L"75%");
    AppendMenuW(opacity_menu, MF_STRING | (op_pct > 82 && op_pct <= 95 ? MF_CHECKED : 0), CMD_OPACITY_90, L"90%");
    AppendMenuW(opacity_menu, MF_STRING | (op_pct > 95 ? MF_CHECKED : 0), CMD_OPACITY_100, L"100%");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(opacity_menu), L"Opacity");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (app_.locked() ? MF_CHECKED : 0), CMD_LOCK_POSITION, L"Lock Position");
    AppendMenuW(menu, MF_STRING | (app_.click_through() ? MF_CHECKED : 0), CMD_CLICK_THROUGH, L"Click-Through Mode");
    AppendMenuW(menu, MF_STRING | (app_.always_on_top() ? MF_CHECKED : 0), CMD_ALWAYS_ON_TOP, L"Always on Top");
    AppendMenuW(menu, MF_STRING | (app_.auto_align() ? MF_CHECKED : 0), CMD_AUTO_ALIGN, L"Auto-Align Widgets");
    AppendMenuW(menu, MF_STRING | (app_.snap_to_grid() ? MF_CHECKED : 0), CMD_SNAP_GRID, L"Snap on Drop (16 px)");
    AppendMenuW(menu, MF_STRING | (app_.pause_on_fullscreen() ? MF_CHECKED : 0), CMD_PAUSE_FS, L"Pause on Fullscreen");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CMD_RESET_POSITION, L"Reset Positions");
    AppendMenuW(menu, MF_STRING, CMD_HIDE_WIDGET, (L"Hide " + widget_->display_name()).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CMD_EXIT_APP, L"Exit DeskWidgets");

    SetForegroundWindow(hwnd_);
    const UINT cmd = TrackPopupMenu(
        menu,
        TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
        screen_pt.x,
        screen_pt.y,
        0,
        hwnd_,
        nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (cmd == 0) return;

    if (cmd >= kWidgetMenuCmdBase && cmd <= kWidgetMenuCmdMax) {
        if (widget_->on_menu_command(cmd - kWidgetMenuCmdBase, app_.widget_context())) {
            widget_->tick();
            render_and_present();
            reschedule_timer();
        }
        return;
    }

    if (cmd >= CMD_ACCENT_BASE && cmd < CMD_ACCENT_BASE + 5) {
        app_.set_accent(static_cast<AccentPreset>(cmd - CMD_ACCENT_BASE));
        return;
    }

    switch (cmd) {
        case CMD_HIDE_WIDGET:     set_visible(false); break;
        case CMD_RESET_POSITION:  app_.reset_positions(); break;
        case CMD_LOCK_POSITION:   app_.set_locked(!app_.locked()); break;
        case CMD_CLICK_THROUGH:   app_.set_click_through(!app_.click_through()); break;
        case CMD_ALWAYS_ON_TOP:   app_.set_always_on_top(!app_.always_on_top()); break;
        case CMD_SNAP_GRID:       app_.set_snap_to_grid(!app_.snap_to_grid()); break;
        case CMD_AUTO_ALIGN:      app_.set_auto_align(!app_.auto_align()); break;
        case CMD_PAUSE_FS:        app_.set_pause_on_fullscreen(!app_.pause_on_fullscreen()); break;
        case CMD_OPACITY_60:      app_.set_opacity(0.60f); break;
        case CMD_OPACITY_75:      app_.set_opacity(0.75f); break;
        case CMD_OPACITY_90:      app_.set_opacity(0.90f); break;
        case CMD_OPACITY_100:     app_.set_opacity(1.00f); break;
        case CMD_EXIT_APP:        app_.quit(); break;
        default: break;
    }
}

LRESULT CALLBACK WidgetHost::wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    WidgetHost* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = reinterpret_cast<WidgetHost*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<WidgetHost*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->handle_message(msg, wparam, lparam);
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT WidgetHost::handle_message(UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_SYSCOMMAND:
            // Never allow widgets to be minimized by Win+D, Win+M, or touchpad gestures.
            if ((wparam & 0xFFF0) == SC_MINIMIZE) {
                return 0;
            }
            break;

        case WM_WINDOWPOSCHANGING: {
            auto* wp = reinterpret_cast<WINDOWPOS*>(lparam);
            if (!updating_zorder_ && !app_.should_be_topmost() && !(wp->flags & SWP_NOZORDER)) {
                wp->hwndInsertAfter = HWND_BOTTOM;
            }
            return 0;
        }

        case WM_TIMER:
            if (wparam == kTickTimerId) {
                handle_timer();
                return 0;
            }
            break;

        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT) {
                LPCWSTR cursor_id = IDC_ARROW;
                if (dragging_) {
                    cursor_id = IDC_SIZEALL;
                } else if (over_interactive_) {
                    cursor_id = IDC_HAND;
                }
                SetCursor(LoadCursorW(nullptr, cursor_id));
                return TRUE;
            }
            break;

        case WM_LBUTTONDOWN: {
            float lx = 0.0f, ly = 0.0f;
            client_to_logical(lparam, lx, ly);
            if (widget_->hit_test_interactive(lx, ly)) {
                pressing_interactive_ = true;
                SetCapture(hwnd_);
                return 0;
            }
            if (!app_.locked()) {
                dragging_ = true;
                GetCursorPos(&drag_start_cursor_);
                drag_start_window_ = { pos_x_, pos_y_ };
                SetCapture(hwnd_);
                SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (!tracking_leave_) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd_;
                tracking_leave_ = TrackMouseEvent(&tme) != FALSE;
            }

            if (dragging_) {
                // Smooth 1:1 pixel tracking + subtle magnetic alignment to other widgets.
                POINT cur{};
                GetCursorPos(&cur);
                int nx = drag_start_window_.x + (cur.x - drag_start_cursor_.x);
                int ny = drag_start_window_.y + (cur.y - drag_start_cursor_.y);
                if ((GetKeyState(VK_SHIFT) & 0x8000) == 0) {
                    app_.apply_sibling_alignment(
                        this,
                        nx,
                        ny,
                        static_cast<int>(current_width_px()),
                        static_cast<int>(current_height_px()));
                }
                set_position(nx, ny, false);
                return 0;
            }

            float lx = 0.0f, ly = 0.0f;
            client_to_logical(lparam, lx, ly);
            over_interactive_ = widget_->hit_test_interactive(lx, ly);

            bool needs_redraw = false;
            if (!hovered_) {
                hovered_ = true;
                needs_redraw = true;
            }
            if (widget_->on_mouse_move(lx, ly)) {
                needs_redraw = true;
            }
            if (needs_redraw) {
                render_and_present();
                reschedule_timer();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            tracking_leave_ = false;
            over_interactive_ = false;
            if (hovered_) {
                hovered_ = false;
                const bool anim = widget_->on_mouse_leave();
                render_and_present();
                if (anim) reschedule_timer();
            }
            return 0;

        case WM_LBUTTONUP:
            if (pressing_interactive_) {
                pressing_interactive_ = false;
                ReleaseCapture();
                float lx = 0.0f, ly = 0.0f;
                client_to_logical(lparam, lx, ly);
                if (widget_->hit_test_interactive(lx, ly)) {
                    if (widget_->on_click(lx, ly, current_context())) {
                        render_and_present();
                        reschedule_timer();
                    }
                }
                return 0;
            }
            if (dragging_) {
                dragging_ = false;
                ReleaseCapture();
                int final_x = pos_x_;
                int final_y = pos_y_;
                // Optional grid snap applies only once on drop (hold Shift to bypass).
                if (app_.snap_to_grid() && (GetKeyState(VK_SHIFT) & 0x8000) == 0) {
                    final_x = ((final_x + kSnapGridPx / 2) / kSnapGridPx) * kSnapGridPx;
                    final_y = ((final_y + kSnapGridPx / 2) / kSnapGridPx) * kSnapGridPx;
                }
                set_position(final_x, final_y, true);
                SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            }
            return 0;

        case WM_RBUTTONUP: {
            POINT pt{};
            GetCursorPos(&pt);
            show_context_menu(pt);
            return 0;
        }

        case WM_DPICHANGED: {
            dpi_ = LOWORD(wparam);
            if (dpi_ == 0) dpi_ = 96;
            const auto* suggested = reinterpret_cast<const RECT*>(lparam);
            pos_x_ = suggested->left;
            pos_y_ = suggested->top;
            render_and_present();
            return 0;
        }

        case WM_DISPLAYCHANGE: {
            set_position(pos_x_, pos_y_, false);
            render_and_present();
            return 0;
        }

        case WM_DESTROY:
            KillTimer(hwnd_, kTickTimerId);
            return 0;

        default:
            break;
    }

    return DefWindowProcW(hwnd_, msg, wparam, lparam);
}

} // namespace dw
