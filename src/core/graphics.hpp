#pragma once

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

namespace dw {

using Microsoft::WRL::ComPtr;

enum class AccentPreset : int {
    SignalOrange = 0,
    AcidGreen    = 1,
    ElectricBlue = 2,
    SolarAmber   = 3,
    MonoWhite    = 4,
};

struct AccentPalette {
    D2D1_COLOR_F primary;
    D2D1_COLOR_F soft;
    D2D1_COLOR_F secondary;
    const wchar_t* name;
};

AccentPalette get_accent_palette(AccentPreset preset);

class GraphicsContext {
public:
    bool initialize();
    void shutdown();

    ID2D1Factory* d2d_factory() const { return d2d_factory_.Get(); }
    IDWriteFactory* dwrite_factory() const { return dwrite_factory_.Get(); }

    // Creates a DirectWrite text format using preferred modern Windows UI fonts with fallback.
    ComPtr<IDWriteTextFormat> create_text_format(
        const wchar_t* preferred_family,
        float font_size,
        DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_REGULAR,
        DWRITE_TEXT_ALIGNMENT h_align = DWRITE_TEXT_ALIGNMENT_LEADING,
        DWRITE_PARAGRAPH_ALIGNMENT v_align = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
        bool ellipsis_trim = false) const;

    // Shared drawing helper for the pitch-black obsidian squircle widget card.
    static void draw_card_background(
        ID2D1RenderTarget* rt,
        float width,
        float height,
        float corner_radius,
        const D2D1_COLOR_F& accent,
        bool hovered = false,
        float opacity_scale = 1.0f,
        const D2D1_COLOR_F* ambient_glow = nullptr,
        float glow_strength = 0.0f);

    static void draw_progress_bar(
        ID2D1RenderTarget* rt,
        const D2D1_RECT_F& rect,
        float fraction,
        const D2D1_COLOR_F& fill_color,
        const D2D1_COLOR_F& track_color);

    // Hardware-style vertical tick meter (inspired by the segmented battery indicator).
    static void draw_segmented_ticks(
        ID2D1RenderTarget* rt,
        const D2D1_RECT_F& rect,
        int tick_count,
        float fraction,
        const D2D1_COLOR_F& active_color,
        const D2D1_COLOR_F& inactive_color);

    // Crisp rounded-cap circular progress arc gauge.
    static void draw_arc_gauge(
        ID2D1RenderTarget* rt,
        ID2D1Factory* factory,
        D2D1_POINT_2F center,
        float radius,
        float thickness,
        float fraction,
        const D2D1_COLOR_F& active_color,
        const D2D1_COLOR_F& track_color);

    // Dynamic-island / MacBook notch silhouette with concave top shoulders and rounded bottom corners.
    // Set flush_left / flush_right for corner-anchored drawers that melt straight down the screen edge.
    static void draw_notch_drawer(
        ID2D1RenderTarget* rt,
        ID2D1Factory* factory,
        float left,
        float width,
        float height,
        float ear_radius,
        float bottom_radius,
        bool flush_left,
        bool flush_right,
        const D2D1_COLOR_F& fill_color,
        const D2D1_COLOR_F& border_color,
        const D2D1_COLOR_F* ambient_glow = nullptr,
        float glow_strength = 0.0f);

private:
    ComPtr<ID2D1Factory> d2d_factory_;
    ComPtr<IDWriteFactory> dwrite_factory_;
    std::wstring ui_font_family_;
};

} // namespace dw
