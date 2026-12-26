#include "core/popup_menu.hpp"
#include "core/graphics.hpp"

#include <dwrite.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>

using Microsoft::WRL::ComPtr;

namespace dw {

namespace {

constexpr wchar_t kMenuClassName[] = L"DeskWidgets.ObsidianMenu";
constexpr float kPadX = 6.0f;
constexpr float kPadY = 6.0f;
constexpr float kRowH = 29.0f;
constexpr float kSepH = 9.0f;
constexpr float kMinW = 186.0f;
constexpr float kMaxW = 300.0f;
constexpr float kCornerR = 12.0f;
constexpr float kRowR = 7.0f;
constexpr float kSubOverlap = 4.0f;

// Exact obsidian hardware palette matching the Top Bar & Dynamic Notch.
const D2D1_COLOR_F kMenuBg      = D2D1::ColorF(0.032f, 0.034f, 0.044f, 0.985f);
const D2D1_COLOR_F kMenuBorder  = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.125f);
const D2D1_COLOR_F kMenuTopRim  = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.065f);
const D2D1_COLOR_F kMenuSep     = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.085f);
const D2D1_COLOR_F kMenuHover   = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.11f);
const D2D1_COLOR_F kMenuDanger  = D2D1::ColorF(1.00f, 0.30f, 0.25f, 0.18f);
const D2D1_COLOR_F kDangerText  = D2D1::ColorF(1.00f, 0.42f, 0.38f, 1.0f);
const D2D1_COLOR_F kTextPri     = D2D1::ColorF(0.96f, 0.97f, 0.99f, 0.98f);
const D2D1_COLOR_F kTextMut     = D2D1::ColorF(0.68f, 0.71f, 0.78f, 0.85f);

void register_menu_class(WNDPROC proc) {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kMenuClassName;
    if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
        registered = true;
    }
}

void draw_checkmark(ID2D1RenderTarget* rt, ID2D1Factory* factory, D2D1_POINT_2F c, ID2D1Brush* brush) {
    if (!factory || !brush) return;
    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(factory->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(c.x - 4.0f, c.y + 0.2f), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine(D2D1::Point2F(c.x - 1.1f, c.y + 3.1f));
    sink->AddLine(D2D1::Point2F(c.x + 4.3f, c.y - 3.0f));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    ComPtr<ID2D1StrokeStyle> ss;
    D2D1_STROKE_STYLE_PROPERTIES props{};
    props.startCap = D2D1_CAP_STYLE_ROUND;
    props.endCap = D2D1_CAP_STYLE_ROUND;
    props.lineJoin = D2D1_LINE_JOIN_ROUND;
    factory->CreateStrokeStyle(&props, nullptr, 0, &ss);
    rt->DrawGeometry(geo.Get(), brush, 1.8f, ss.Get());
}

void draw_submenu_chevron(ID2D1RenderTarget* rt, ID2D1Factory* factory, D2D1_POINT_2F c, ID2D1Brush* brush) {
    if (!factory || !brush) return;
    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(factory->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(c.x - 2.0f, c.y - 3.6f), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine(D2D1::Point2F(c.x + 2.0f, c.y));
    sink->AddLine(D2D1::Point2F(c.x - 2.0f, c.y + 3.6f));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    ComPtr<ID2D1StrokeStyle> ss;
    D2D1_STROKE_STYLE_PROPERTIES props{};
    props.startCap = D2D1_CAP_STYLE_ROUND;
    props.endCap = D2D1_CAP_STYLE_ROUND;
    props.lineJoin = D2D1_LINE_JOIN_ROUND;
    factory->CreateStrokeStyle(&props, nullptr, 0, &ss);
    rt->DrawGeometry(geo.Get(), brush, 1.5f, ss.Get());
}

UINT get_dpi_for_point(POINT pt) {
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    if (mon) {
        using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        static auto fn = reinterpret_cast<GetDpiForMonitorFn>(
            GetProcAddress(GetModuleHandleW(L"shcore.dll"), "GetDpiForMonitor"));
        if (fn) {
            UINT dx = 96, dy = 96;
            if (SUCCEEDED(fn(mon, 0, &dx, &dy)) && dx > 0) return dx;
        }
    }
    return 96;
}

class MenuSession {
public:
    struct Panel {
        HWND hwnd = nullptr;
        const std::vector<ObsidianMenuItem>* items = nullptr;
        std::vector<D2D1_RECT_F> row_rects;
        int hover_idx = -1;
        int open_sub_idx = -1;
        float log_w = 200.0f;
        float log_h = 100.0f;
        UINT px_w = 200;
        UINT px_h = 100;
        int x = 0;
        int y = 0;
        bool tracking_leave = false;
    };

    MenuSession(HWND owner, GraphicsContext& g, const std::vector<ObsidianMenuItem>& root, POINT anchor, D2D1_COLOR_F accent, bool bottom_up)
        : owner_(owner), g_(g), root_(root), anchor_(anchor), accent_(accent), bottom_up_(bottom_up) {}

    UINT run() {
        if (root_.empty()) return 0;
        dpi_ = get_dpi_for_point(anchor_);
        scale_ = static_cast<float>(dpi_) / 96.0f;
        fmt_ = g_.create_text_format(nullptr, 12.2f, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        if (!fmt_) return 0;

        register_menu_class(&MenuSession::wnd_proc);

        HMONITOR mon = MonitorFromPoint(anchor_, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(mon, &mi);
        work_ = mi.rcMonitor;

        if (!open_panel(0, &root_, anchor_, bottom_up_, false, {})) {
            return 0;
        }

        // Capture mouse input outside? No — use a clean low-level WM_LBUTTONDOWN check + WH_MOUSE_LL isn't needed:
        // simply monitor cursor clicks & focus inside our modal pump so clicking anywhere outside closes immediately.
        SetForegroundWindow(root_panel().hwnd);
        bool prev_l = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        bool prev_r = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;

        MSG msg{};
        while (!done_) {
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) {
                    PostQuitMessage(static_cast<int>(msg.wParam));
                    done_ = true;
                    break;
                }
                if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
                    done_ = true;
                    break;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (done_) break;

            // Detect click outside any open menu panel cleanly without global hooks.
            const bool cur_l = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            const bool cur_r = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
            if ((cur_l && !prev_l) || (cur_r && !prev_r)) {
                POINT cp{};
                GetCursorPos(&cp);
                if (!point_in_any_panel(cp)) {
                    done_ = true;
                    break;
                }
            }
            prev_l = cur_l;
            prev_r = cur_r;

            MsgWaitForMultipleObjects(0, nullptr, FALSE, 16, QS_ALLINPUT);
        }

        close_from_level(0);
        return selected_cmd_;
    }

private:
    Panel& root_panel() { return panels_[0]; }

    bool point_in_any_panel(POINT screen_pt) const {
        for (const auto& p : panels_) {
            if (!p.hwnd) continue;
            RECT r{};
            GetWindowRect(p.hwnd, &r);
            if (PtInRect(&r, screen_pt)) return true;
        }
        return false;
    }

    int find_panel_index(HWND hwnd) const {
        for (size_t i = 0; i < panels_.size(); ++i) {
            if (panels_[i].hwnd == hwnd) return static_cast<int>(i);
        }
        return -1;
    }

    void close_from_level(size_t level) {
        while (panels_.size() > level) {
            Panel p = panels_.back();
            panels_.pop_back();
            if (p.hwnd) {
                DestroyWindow(p.hwnd);
            }
        }
        if (level > 0 && level - 1 < panels_.size()) {
            panels_[level - 1].open_sub_idx = -1;
            render_panel(panels_[level - 1]);
        }
    }

    void measure_panel(Panel& p) {
        float max_label_w = 100.0f;
        bool any_check = false;
        bool any_sub = false;
        for (const auto& it : *p.items) {
            if (it.separator) continue;
            if (it.checked || it.has_swatch) any_check = true;
            if (!it.submenu.empty()) any_sub = true;
            ComPtr<IDWriteTextLayout> layout;
            if (SUCCEEDED(g_.dwrite_factory()->CreateTextLayout(
                    it.label.c_str(), static_cast<UINT32>(it.label.size()), fmt_.Get(), 360.0f, kRowH, &layout))) {
                DWRITE_TEXT_METRICS tm{};
                if (SUCCEEDED(layout->GetMetrics(&tm))) {
                    max_label_w = std::max(max_label_w, tm.width);
                }
            }
        }

        const float left_gutter = any_check ? 28.0f : 14.0f;
        const float right_gutter = any_sub ? 28.0f : 16.0f;
        p.log_w = std::clamp(kPadX * 2.0f + left_gutter + max_label_w + right_gutter, kMinW, kMaxW);

        float y = kPadY;
        p.row_rects.clear();
        p.row_rects.reserve(p.items->size());
        for (const auto& it : *p.items) {
            const float h = it.separator ? kSepH : kRowH;
            p.row_rects.push_back(D2D1::RectF(kPadX, y, p.log_w - kPadX, y + h));
            y += h;
        }
        p.log_h = y + kPadY;
        p.px_w = std::max(1u, static_cast<UINT>(std::lround(p.log_w * scale_)));
        p.px_h = std::max(1u, static_cast<UINT>(std::lround(p.log_h * scale_)));
    }

    bool open_panel(
        size_t level,
        const std::vector<ObsidianMenuItem>* items,
        POINT anchor,
        bool bottom_up,
        bool is_submenu,
        RECT parent_row_screen) {
        close_from_level(level);
        if (!items || items->empty()) return false;

        Panel p;
        p.items = items;
        measure_panel(p);

        int x = anchor.x;
        int y = bottom_up ? (anchor.y - static_cast<int>(p.px_h)) : anchor.y;

        if (is_submenu) {
            x = parent_row_screen.right - static_cast<int>(kSubOverlap * scale_);
            if (x + static_cast<int>(p.px_w) > work_.right - 4) {
                x = parent_row_screen.left - static_cast<int>(p.px_w) + static_cast<int>(kSubOverlap * scale_);
            }
            y = parent_row_screen.top - static_cast<int>(kPadY * scale_);
        }

        x = std::clamp(x, static_cast<int>(work_.left + 4), std::max(static_cast<int>(work_.left + 4), static_cast<int>(work_.right - p.px_w - 4)));
        y = std::clamp(y, static_cast<int>(work_.top + 4), std::max(static_cast<int>(work_.top + 4), static_cast<int>(work_.bottom - p.px_h - 4)));
        p.x = x;
        p.y = y;

        HWND hwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
            kMenuClassName,
            L"",
            WS_POPUP,
            x, y, static_cast<int>(p.px_w), static_cast<int>(p.px_h),
            owner_,
            nullptr,
            GetModuleHandleW(nullptr),
            this);
        if (!hwnd) return false;
        p.hwnd = hwnd;

        panels_.push_back(p);
        render_panel(panels_.back());
        ShowWindow(hwnd, is_submenu ? SW_SHOWNOACTIVATE : SW_SHOW);
        SetWindowPos(hwnd, HWND_TOPMOST, x, y, static_cast<int>(p.px_w), static_cast<int>(p.px_h),
            is_submenu ? (SWP_NOACTIVATE | SWP_SHOWWINDOW) : SWP_SHOWWINDOW);
        return true;
    }

    bool render_panel(Panel& p) {
        if (!p.hwnd || !p.items) return false;

        HDC screen_dc = GetDC(nullptr);
        HDC mem_dc = CreateCompatibleDC(screen_dc);
        ReleaseDC(nullptr, screen_dc);
        if (!mem_dc) return false;

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(p.px_w);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(p.px_h);
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib) {
            DeleteDC(mem_dc);
            return false;
        }
        HGDIOBJ old_bmp = SelectObject(mem_dc, dib);

        const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            static_cast<float>(dpi_),
            static_cast<float>(dpi_),
            D2D1_RENDER_TARGET_USAGE_NONE,
            D2D1_FEATURE_LEVEL_DEFAULT);
        ComPtr<ID2D1DCRenderTarget> rt;
        if (FAILED(g_.d2d_factory()->CreateDCRenderTarget(&props, &rt))) {
            SelectObject(mem_dc, old_bmp);
            DeleteObject(dib);
            DeleteDC(mem_dc);
            return false;
        }
        rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        const RECT bind_r{ 0, 0, static_cast<LONG>(p.px_w), static_cast<LONG>(p.px_h) };
        if (FAILED(rt->BindDC(mem_dc, &bind_r))) {
            SelectObject(mem_dc, old_bmp);
            DeleteObject(dib);
            DeleteDC(mem_dc);
            return false;
        }

        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

        ComPtr<ID2D1SolidColorBrush> bg_b, border_b, top_rim_b, sep_b, hover_b, danger_b, danger_t, text_b, mut_b, accent_b;
        rt->CreateSolidColorBrush(kMenuBg, &bg_b);
        rt->CreateSolidColorBrush(kMenuBorder, &border_b);
        rt->CreateSolidColorBrush(kMenuTopRim, &top_rim_b);
        rt->CreateSolidColorBrush(kMenuSep, &sep_b);
        rt->CreateSolidColorBrush(kMenuHover, &hover_b);
        rt->CreateSolidColorBrush(kMenuDanger, &danger_b);
        rt->CreateSolidColorBrush(kDangerText, &danger_t);
        rt->CreateSolidColorBrush(kTextPri, &text_b);
        rt->CreateSolidColorBrush(kTextMut, &mut_b);
        rt->CreateSolidColorBrush(accent_, &accent_b);

        const D2D1_ROUNDED_RECT outer = D2D1::RoundedRect(
            D2D1::RectF(0.5f, 0.5f, p.log_w - 0.5f, p.log_h - 0.5f), kCornerR, kCornerR);
        if (bg_b) rt->FillRoundedRectangle(outer, bg_b.Get());
        if (border_b) rt->DrawRoundedRectangle(outer, border_b.Get(), 1.0f);
        if (top_rim_b) {
            rt->DrawLine(D2D1::Point2F(kCornerR, 1.5f), D2D1::Point2F(p.log_w - kCornerR, 1.5f), top_rim_b.Get(), 1.0f);
        }

        bool any_check = false;
        for (const auto& it : *p.items) {
            if (it.checked || it.has_swatch) { any_check = true; break; }
        }
        const float text_x = kPadX + (any_check ? 28.0f : 12.0f);

        for (size_t i = 0; i < p.items->size(); ++i) {
            const auto& it = (*p.items)[i];
            const D2D1_RECT_F& r = p.row_rects[i];
            if (it.separator) {
                if (sep_b) {
                    const float sy = (r.top + r.bottom) * 0.5f;
                    rt->DrawLine(D2D1::Point2F(r.left + 8.0f, sy), D2D1::Point2F(r.right - 8.0f, sy), sep_b.Get(), 1.0f);
                }
                continue;
            }

            const bool is_hl = (static_cast<int>(i) == p.hover_idx || static_cast<int>(i) == p.open_sub_idx);
            if (is_hl) {
                ID2D1SolidColorBrush* hb = it.destructive ? danger_b.Get() : hover_b.Get();
                if (hb) rt->FillRoundedRectangle(D2D1::RoundedRect(r, kRowR, kRowR), hb);
            }

            const float cy = (r.top + r.bottom) * 0.5f;
            if (it.has_swatch) {
                ComPtr<ID2D1SolidColorBrush> sw_b;
                if (SUCCEEDED(rt->CreateSolidColorBrush(it.swatch_color, &sw_b))) {
                    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.left + 15.0f, cy), 4.6f, 4.6f), sw_b.Get());
                }
                if (it.checked && text_b) {
                    rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(r.left + 15.0f, cy), 7.0f, 7.0f), text_b.Get(), 1.3f);
                }
            } else if (it.checked && accent_b) {
                draw_checkmark(rt.Get(), g_.d2d_factory(), D2D1::Point2F(r.left + 15.0f, cy), accent_b.Get());
            }

            const float tr_r = !it.submenu.empty() ? (r.right - 22.0f) : (r.right - 10.0f);
            ID2D1SolidColorBrush* tb = (it.destructive && is_hl) ? danger_t.Get() : text_b.Get();
            if (fmt_ && tb) {
                rt->DrawText(
                    it.label.c_str(),
                    static_cast<UINT32>(it.label.size()),
                    fmt_.Get(),
                    D2D1::RectF(text_x, r.top, tr_r, r.bottom),
                    tb);
            }

            if (!it.submenu.empty() && mut_b) {
                draw_submenu_chevron(rt.Get(), g_.d2d_factory(), D2D1::Point2F(r.right - 12.0f, cy), is_hl ? text_b.Get() : mut_b.Get());
            }
        }

        const HRESULT hr = rt->EndDraw();
        if (SUCCEEDED(hr)) {
            POINT dst{ p.x, p.y };
            POINT src{ 0, 0 };
            SIZE sz{ static_cast<LONG>(p.px_w), static_cast<LONG>(p.px_h) };
            BLENDFUNCTION bf{};
            bf.BlendOp = AC_SRC_OVER;
            bf.SourceConstantAlpha = 255;
            bf.AlphaFormat = AC_SRC_ALPHA;
            UpdateLayeredWindow(p.hwnd, nullptr, &dst, &sz, mem_dc, &src, 0, &bf, ULW_ALPHA);
        }

        SelectObject(mem_dc, old_bmp);
        DeleteObject(dib);
        DeleteDC(mem_dc);
        return SUCCEEDED(hr);
    }

    int hit_row(const Panel& p, float lx, float ly) const {
        for (size_t i = 0; i < p.row_rects.size(); ++i) {
            if ((*p.items)[i].separator) continue;
            const auto& r = p.row_rects[i];
            if (lx >= r.left && lx <= r.right && ly >= r.top && ly <= r.bottom) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    LRESULT handle_msg(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        const int idx = find_panel_index(hwnd);
        if (idx < 0) return DefWindowProcW(hwnd, msg, wparam, lparam);
        Panel& p = panels_[static_cast<size_t>(idx)];

        switch (msg) {
            case WM_SETCURSOR:
                if (LOWORD(lparam) == HTCLIENT) {
                    SetCursor(LoadCursorW(nullptr, p.hover_idx >= 0 ? IDC_HAND : IDC_ARROW));
                    return TRUE;
                }
                break;

            case WM_MOUSEMOVE: {
                if (!p.tracking_leave) {
                    TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
                    p.tracking_leave = TrackMouseEvent(&tme) != FALSE;
                }
                const float lx = static_cast<float>(GET_X_LPARAM(lparam)) / scale_;
                const float ly = static_cast<float>(GET_Y_LPARAM(lparam)) / scale_;
                const int h = hit_row(p, lx, ly);
                if (h != p.hover_idx) {
                    p.hover_idx = h;
                    if (h >= 0) {
                        const auto& it = (*p.items)[static_cast<size_t>(h)];
                        if (!it.submenu.empty()) {
                            if (p.open_sub_idx != h) {
                                const auto& rr = p.row_rects[static_cast<size_t>(h)];
                                RECT sr{
                                    p.x + static_cast<int>(std::lround(rr.left * scale_)),
                                    p.y + static_cast<int>(std::lround(rr.top * scale_)),
                                    p.x + static_cast<int>(std::lround(rr.right * scale_)),
                                    p.y + static_cast<int>(std::lround(rr.bottom * scale_)),
                                };
                                p.open_sub_idx = h;
                                render_panel(p);
                                open_panel(static_cast<size_t>(idx) + 1, &it.submenu, POINT{ sr.right, sr.top }, false, true, sr);
                                return 0;
                            }
                        } else if (p.open_sub_idx >= 0) {
                            close_from_level(static_cast<size_t>(idx) + 1);
                            return 0;
                        }
                    }
                    render_panel(p);
                }
                return 0;
            }

            case WM_MOUSELEAVE:
                p.tracking_leave = false;
                if (p.hover_idx != -1) {
                    p.hover_idx = -1;
                    render_panel(p);
                }
                return 0;

            case WM_LBUTTONUP: {
                const float lx = static_cast<float>(GET_X_LPARAM(lparam)) / scale_;
                const float ly = static_cast<float>(GET_Y_LPARAM(lparam)) / scale_;
                const int h = hit_row(p, lx, ly);
                if (h >= 0) {
                    const auto& it = (*p.items)[static_cast<size_t>(h)];
                    if (it.submenu.empty() && it.id != 0) {
                        selected_cmd_ = it.id;
                        done_ = true;
                    }
                }
                return 0;
            }

            case WM_RBUTTONUP:
                return 0;

            case WM_ACTIVATE:
                if (LOWORD(wparam) == WA_INACTIVE && idx == 0) {
                    const HWND next_fg = reinterpret_cast<HWND>(lparam);
                    bool stays_in_menu = false;
                    for (const auto& op : panels_) {
                        if (op.hwnd == next_fg) { stays_in_menu = true; break; }
                    }
                    if (!stays_in_menu) {
                        done_ = true;
                    }
                }
                return 0;

            default:
                break;
        }
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        MenuSession* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
            self = reinterpret_cast<MenuSession*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<MenuSession*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        return self ? self->handle_msg(hwnd, msg, wparam, lparam) : DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    HWND owner_ = nullptr;
    GraphicsContext& g_;
    const std::vector<ObsidianMenuItem>& root_;
    POINT anchor_{};
    D2D1_COLOR_F accent_{};
    bool bottom_up_ = false;
    UINT dpi_ = 96;
    float scale_ = 1.0f;
    RECT work_{};
    ComPtr<IDWriteTextFormat> fmt_;
    std::vector<Panel> panels_;
    UINT selected_cmd_ = 0;
    bool done_ = false;
};

void convert_hmenu_recursive(HMENU hmenu, std::vector<ObsidianMenuItem>& out) {
    if (!hmenu) return;
    const int count = GetMenuItemCount(hmenu);
    for (int i = 0; i < count; ++i) {
        MENUITEMINFOW mii{};
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU | MIIM_STRING;
        wchar_t text[256]{};
        mii.dwTypeData = text;
        mii.cch = 255;
        if (!GetMenuItemInfoW(hmenu, static_cast<UINT>(i), TRUE, &mii)) continue;

        if ((mii.fType & MFT_SEPARATOR) != 0) {
            out.push_back(ObsidianMenuItem::make_separator());
            continue;
        }
        std::wstring label(text);
        if (mii.hSubMenu) {
            std::vector<ObsidianMenuItem> children;
            convert_hmenu_recursive(mii.hSubMenu, children);
            out.push_back(ObsidianMenuItem::make_submenu(std::move(label), std::move(children)));
        } else {
            const bool checked = (mii.fState & MFS_CHECKED) != 0;
            out.push_back(ObsidianMenuItem::make_action(mii.wID, std::move(label), checked));
        }
    }
}

} // namespace

UINT show_obsidian_menu(
    HWND owner,
    GraphicsContext& graphics,
    const std::vector<ObsidianMenuItem>& items,
    POINT screen_pt,
    D2D1_COLOR_F accent,
    bool align_bottom_up) {
    MenuSession session(owner, graphics, items, screen_pt, accent, align_bottom_up);
    return session.run();
}

UINT show_obsidian_from_hmenu(
    HWND owner,
    GraphicsContext& graphics,
    HMENU hmenu,
    POINT screen_pt,
    D2D1_COLOR_F accent,
    bool align_bottom_up) {
    std::vector<ObsidianMenuItem> items;
    convert_hmenu_recursive(hmenu, items);
    return show_obsidian_menu(owner, graphics, items, screen_pt, accent, align_bottom_up);
}

} // namespace dw
