#include "core/graphics.hpp"

#include <algorithm>
#include <cmath>

namespace dw {

AccentPalette get_accent_palette(AccentPreset preset) {
    switch (preset) {
        case AccentPreset::AcidGreen:
            return {
                D2D1::ColorF(0.22f, 0.90f, 0.42f, 1.0f),
                D2D1::ColorF(0.22f, 0.90f, 0.42f, 0.18f),
                D2D1::ColorF(0.26f, 0.72f, 1.00f, 1.0f),
                L"Acid Green"
            };
        case AccentPreset::ElectricBlue:
            return {
                D2D1::ColorF(0.22f, 0.54f, 1.00f, 1.0f),
                D2D1::ColorF(0.22f, 0.54f, 1.00f, 0.20f),
                D2D1::ColorF(0.24f, 0.86f, 0.78f, 1.0f),
                L"Electric Blue"
            };
        case AccentPreset::SolarAmber:
            return {
                D2D1::ColorF(1.00f, 0.69f, 0.12f, 1.0f),
                D2D1::ColorF(1.00f, 0.69f, 0.12f, 0.20f),
                D2D1::ColorF(0.32f, 0.82f, 0.98f, 1.0f),
                L"Solar Amber"
            };
        case AccentPreset::MonoWhite:
            return {
                D2D1::ColorF(0.96f, 0.96f, 0.97f, 1.0f),
                D2D1::ColorF(0.96f, 0.96f, 0.97f, 0.14f),
                D2D1::ColorF(0.68f, 0.71f, 0.76f, 1.0f),
                L"Mono White"
            };
        case AccentPreset::SignalOrange:
        default:
            return {
                D2D1::ColorF(1.00f, 0.31f, 0.10f, 1.0f),
                D2D1::ColorF(1.00f, 0.31f, 0.10f, 0.20f),
                D2D1::ColorF(0.30f, 0.76f, 1.00f, 1.0f),
                L"Signal Orange"
            };
    }
}

static bool font_family_exists(IDWriteFontCollection* collection, const wchar_t* name) {
    if (!collection || !name) return false;
    UINT32 index = 0;
    BOOL exists = FALSE;
    HRESULT hr = collection->FindFamilyName(name, &index, &exists);
    return SUCCEEDED(hr) && exists == TRUE;
}

bool GraphicsContext::initialize() {
    D2D1_FACTORY_OPTIONS opts{};
    HRESULT hr = D2D1CreateFactory(
        D2D1_FACTORY_TYPE_SINGLE_THREADED,
        __uuidof(ID2D1Factory),
        &opts,
        reinterpret_cast<void**>(d2d_factory_.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) return false;

    hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite_factory_.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) return false;

    // Pick the cleanest installed Windows system UI font with zero bundled assets.
    ComPtr<IDWriteFontCollection> sys_fonts;
    if (SUCCEEDED(dwrite_factory_->GetSystemFontCollection(&sys_fonts))) {
        if (font_family_exists(sys_fonts.Get(), L"Segoe UI Variable Display")) {
            ui_font_family_ = L"Segoe UI Variable Display";
        } else if (font_family_exists(sys_fonts.Get(), L"Segoe UI Variable Text")) {
            ui_font_family_ = L"Segoe UI Variable Text";
        } else {
            ui_font_family_ = L"Segoe UI";
        }
    } else {
        ui_font_family_ = L"Segoe UI";
    }

    return true;
}

void GraphicsContext::shutdown() {
    dwrite_factory_.Reset();
    d2d_factory_.Reset();
}

ComPtr<IDWriteTextFormat> GraphicsContext::create_text_format(
    const wchar_t* preferred_family,
    float font_size,
    DWRITE_FONT_WEIGHT weight,
    DWRITE_TEXT_ALIGNMENT h_align,
    DWRITE_PARAGRAPH_ALIGNMENT v_align,
    bool ellipsis_trim) const {
    const wchar_t* family = (preferred_family && preferred_family[0] != L'\0')
        ? preferred_family
        : ui_font_family_.c_str();

    ComPtr<IDWriteTextFormat> fmt;
    HRESULT hr = dwrite_factory_->CreateTextFormat(
        family,
        nullptr,
        weight,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        font_size,
        L"",
        &fmt);
    if (FAILED(hr)) return nullptr;

    fmt->SetTextAlignment(h_align);
    fmt->SetParagraphAlignment(v_align);
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    if (ellipsis_trim) {
        DWRITE_TRIMMING trimming{};
        trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(dwrite_factory_->CreateEllipsisTrimmingSign(fmt.Get(), &ellipsis))) {
            fmt->SetTrimming(&trimming, ellipsis.Get());
        }
    }
    return fmt;
}

void GraphicsContext::draw_card_background(
    ID2D1RenderTarget* rt,
    float width,
    float height,
    float corner_radius,
    const D2D1_COLOR_F& accent,
    bool hovered,
    float opacity_scale,
    const D2D1_COLOR_F* ambient_glow,
    float glow_strength) {
    const float alpha_scale = std::clamp(opacity_scale, 0.15f, 1.0f);
    const D2D1_ROUNDED_RECT outer = D2D1::RoundedRect(
        D2D1::RectF(1.0f, 1.0f, width - 1.0f, height - 1.0f),
        corner_radius,
        corner_radius);

    // Rich pitch-black OLED obsidian surface (crisp, hardware-grade contrast).
    const float hover_lift = hovered ? 0.022f : 0.0f;
    D2D1_GRADIENT_STOP stops[2] = {
        { 0.0f, D2D1::ColorF(0.055f + hover_lift, 0.058f + hover_lift, 0.070f + hover_lift, 0.94f * alpha_scale) },
        { 1.0f, D2D1::ColorF(0.025f + hover_lift * 0.5f, 0.026f + hover_lift * 0.5f, 0.033f + hover_lift * 0.5f, 0.97f * alpha_scale) },
    };
    ComPtr<ID2D1GradientStopCollection> stop_col;
    if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, &stop_col))) {
        ComPtr<ID2D1LinearGradientBrush> bg_brush;
        if (SUCCEEDED(rt->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(
                    D2D1::Point2F(0.0f, 0.0f),
                    D2D1::Point2F(0.0f, height)),
                stop_col.Get(),
                &bg_brush))) {
            rt->FillRoundedRectangle(outer, bg_brush.Get());
        }
    }

    // Optional soft ambient radial tint (e.g. album-art color wash inside Now Playing).
    const D2D1_COLOR_F glow_base = ambient_glow ? *ambient_glow : accent;
    const float eff_glow = (ambient_glow ? glow_strength : 0.075f) * alpha_scale;
    if (eff_glow > 0.005f) {
        D2D1_GRADIENT_STOP gstops[3] = {
            { 0.0f, D2D1::ColorF(glow_base.r, glow_base.g, glow_base.b, eff_glow) },
            { 0.55f, D2D1::ColorF(glow_base.r, glow_base.g, glow_base.b, eff_glow * 0.36f) },
            { 1.0f, D2D1::ColorF(glow_base.r, glow_base.g, glow_base.b, 0.0f) },
        };
        ComPtr<ID2D1GradientStopCollection> gcol;
        if (SUCCEEDED(rt->CreateGradientStopCollection(gstops, 3, &gcol))) {
            ComPtr<ID2D1RadialGradientBrush> rbrush;
            const D2D1_POINT_2F center = ambient_glow
                ? D2D1::Point2F(width * 0.24f, height * 0.36f)
                : D2D1::Point2F(width * 0.85f, -height * 0.05f);
            if (SUCCEEDED(rt->CreateRadialGradientBrush(
                    D2D1::RadialGradientBrushProperties(
                        center,
                        D2D1::Point2F(0.0f, 0.0f),
                        width * 0.90f,
                        height * 1.15f),
                    gcol.Get(),
                    &rbrush))) {
                rt->FillRoundedRectangle(outer, rbrush.Get());
            }
        }
    }

    // Crisp hairline inner top bevel + subtle graphite border.
    ComPtr<ID2D1SolidColorBrush> border_brush;
    if (SUCCEEDED(rt->CreateSolidColorBrush(
            D2D1::ColorF(1.0f, 1.0f, 1.0f, (hovered ? 0.22f : 0.11f) * alpha_scale),
            &border_brush))) {
        rt->DrawRoundedRectangle(outer, border_brush.Get(), 1.0f);
    }

    ComPtr<ID2D1SolidColorBrush> rim_brush;
    if (SUCCEEDED(rt->CreateSolidColorBrush(
            D2D1::ColorF(1.0f, 1.0f, 1.0f, (hovered ? 0.14f : 0.07f) * alpha_scale),
            &rim_brush))) {
        const float margin = corner_radius * 0.78f;
        rt->DrawLine(
            D2D1::Point2F(margin, 2.0f),
            D2D1::Point2F(width - margin, 2.0f),
            rim_brush.Get(),
            1.0f);
    }
}

void GraphicsContext::draw_progress_bar(
    ID2D1RenderTarget* rt,
    const D2D1_RECT_F& rect,
    float fraction,
    const D2D1_COLOR_F& fill_color,
    const D2D1_COLOR_F& track_color) {
    const float h = rect.bottom - rect.top;
    const float r = h * 0.5f;
    const float clamped = std::clamp(fraction, 0.0f, 1.0f);

    ComPtr<ID2D1SolidColorBrush> track_brush;
    if (SUCCEEDED(rt->CreateSolidColorBrush(track_color, &track_brush))) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(rect, r, r), track_brush.Get());
    }

    const float fill_w = (rect.right - rect.left) * clamped;
    if (fill_w > 0.5f) {
        const D2D1_RECT_F clipped_fill = D2D1::RectF(
            rect.left,
            rect.top,
            std::min(rect.left + std::max(fill_w, h), rect.right),
            rect.bottom);

        ComPtr<ID2D1SolidColorBrush> fill_brush;
        if (SUCCEEDED(rt->CreateSolidColorBrush(fill_color, &fill_brush))) {
            rt->FillRoundedRectangle(D2D1::RoundedRect(clipped_fill, r, r), fill_brush.Get());
        }
    }
}

void GraphicsContext::draw_segmented_ticks(
    ID2D1RenderTarget* rt,
    const D2D1_RECT_F& rect,
    int tick_count,
    float fraction,
    const D2D1_COLOR_F& active_color,
    const D2D1_COLOR_F& inactive_color) {
    if (tick_count <= 0) return;
    const float clamped = std::clamp(fraction, 0.0f, 1.0f);
    const int lit = static_cast<int>(std::lround(clamped * static_cast<float>(tick_count)));

    const float total_w = rect.right - rect.left;
    const float step = total_w / static_cast<float>(tick_count);
    const float bar_w = std::max(1.5f, step * 0.56f);
    const float r = bar_w * 0.5f;

    ComPtr<ID2D1SolidColorBrush> active_brush;
    ComPtr<ID2D1SolidColorBrush> inactive_brush;
    rt->CreateSolidColorBrush(active_color, &active_brush);
    rt->CreateSolidColorBrush(inactive_color, &inactive_brush);

    for (int i = 0; i < tick_count; ++i) {
        const float x0 = rect.left + static_cast<float>(i) * step;
        ID2D1SolidColorBrush* b = (i < lit) ? active_brush.Get() : inactive_brush.Get();
        if (b) {
            rt->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(x0, rect.top, x0 + bar_w, rect.bottom), r, r),
                b);
        }
    }
}

void GraphicsContext::draw_arc_gauge(
    ID2D1RenderTarget* rt,
    ID2D1Factory* factory,
    D2D1_POINT_2F center,
    float radius,
    float thickness,
    float fraction,
    const D2D1_COLOR_F& active_color,
    const D2D1_COLOR_F& track_color) {
    const float clamped = std::clamp(fraction, 0.0f, 1.0f);

    ComPtr<ID2D1SolidColorBrush> track_brush;
    if (SUCCEEDED(rt->CreateSolidColorBrush(track_color, &track_brush))) {
        rt->DrawEllipse(D2D1::Ellipse(center, radius, radius), track_brush.Get(), thickness);
    }

    if (!factory || clamped <= 0.004f) return;

    ComPtr<ID2D1SolidColorBrush> active_brush;
    if (FAILED(rt->CreateSolidColorBrush(active_color, &active_brush))) return;

    if (clamped >= 0.996f) {
        rt->DrawEllipse(D2D1::Ellipse(center, radius, radius), active_brush.Get(), thickness);
        return;
    }

    const float start_deg = -90.0f;
    const float sweep_deg = clamped * 360.0f;
    constexpr float kDegToRad = 3.14159265359f / 180.0f;
    const float start_rad = start_deg * kDegToRad;
    const float end_rad = (start_deg + sweep_deg) * kDegToRad;

    const D2D1_POINT_2F start_pt = D2D1::Point2F(
        center.x + radius * std::cos(start_rad),
        center.y + radius * std::sin(start_rad));
    const D2D1_POINT_2F end_pt = D2D1::Point2F(
        center.x + radius * std::cos(end_rad),
        center.y + radius * std::sin(end_rad));

    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(factory->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;

    sink->BeginFigure(start_pt, D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddArc(D2D1::ArcSegment(
        end_pt,
        D2D1::SizeF(radius, radius),
        0.0f,
        D2D1_SWEEP_DIRECTION_CLOCKWISE,
        sweep_deg > 180.0f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();

    D2D1_STROKE_STYLE_PROPERTIES ssp{};
    ssp.startCap = D2D1_CAP_STYLE_ROUND;
    ssp.endCap = D2D1_CAP_STYLE_ROUND;
    ComPtr<ID2D1StrokeStyle> style;
    if (SUCCEEDED(factory->CreateStrokeStyle(ssp, nullptr, 0, &style))) {
        rt->DrawGeometry(geo.Get(), active_brush.Get(), thickness, style.Get());
    } else {
        rt->DrawGeometry(geo.Get(), active_brush.Get(), thickness);
    }
}

void GraphicsContext::draw_notch_drawer(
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
    const D2D1_COLOR_F* ambient_glow,
    float glow_strength) {
    if (!factory || width <= 4.0f || height <= 2.0f) return;

    const float ear_l = flush_left ? 0.0f : std::clamp(ear_radius, 0.0f, std::min(width * 0.18f, height * 0.45f));
    const float ear_r = flush_right ? 0.0f : std::clamp(ear_radius, 0.0f, std::min(width * 0.18f, height * 0.45f));
    const float inner_w = std::max(4.0f, width - ear_l - ear_r);
    const float max_ear = std::max(ear_l, ear_r);
    const float bot = std::clamp(bottom_radius, 0.0f, std::min(inner_w * 0.48f, height - max_ear - 0.5f));
    const float right = left + width;

    auto build_notch_path = [&](bool closed, ComPtr<ID2D1PathGeometry>& out_geo) -> bool {
        if (FAILED(factory->CreatePathGeometry(&out_geo))) return false;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(out_geo->Open(&sink))) return false;

        sink->BeginFigure(D2D1::Point2F(left, 0.0f), closed ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        if (ear_l > 0.5f) {
            sink->AddArc(D2D1::ArcSegment(
                D2D1::Point2F(left + ear_l, ear_l),
                D2D1::SizeF(ear_l, ear_l),
                0.0f,
                D2D1_SWEEP_DIRECTION_CLOCKWISE,
                D2D1_ARC_SIZE_SMALL));
        }
        sink->AddLine(D2D1::Point2F(left + ear_l, height - bot));
        if (bot > 0.5f) {
            sink->AddArc(D2D1::ArcSegment(
                D2D1::Point2F(left + ear_l + bot, height),
                D2D1::SizeF(bot, bot),
                0.0f,
                D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                D2D1_ARC_SIZE_SMALL));
        }
        sink->AddLine(D2D1::Point2F(right - ear_r - bot, height));
        if (bot > 0.5f) {
            sink->AddArc(D2D1::ArcSegment(
                D2D1::Point2F(right - ear_r, height - bot),
                D2D1::SizeF(bot, bot),
                0.0f,
                D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                D2D1_ARC_SIZE_SMALL));
        }
        sink->AddLine(D2D1::Point2F(right - ear_r, ear_r));
        if (ear_r > 0.5f) {
            sink->AddArc(D2D1::ArcSegment(
                D2D1::Point2F(right, 0.0f),
                D2D1::SizeF(ear_r, ear_r),
                0.0f,
                D2D1_SWEEP_DIRECTION_CLOCKWISE,
                D2D1_ARC_SIZE_SMALL));
        }
        sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
        sink->Close();
        return true;
    };

    ComPtr<ID2D1PathGeometry> fill_geo;
    if (!build_notch_path(true, fill_geo)) return;

    ComPtr<ID2D1SolidColorBrush> fill_brush;
    if (SUCCEEDED(rt->CreateSolidColorBrush(fill_color, &fill_brush))) {
        rt->FillGeometry(fill_geo.Get(), fill_brush.Get());
    }

    // Soft ambient tint tucked subtly below the top seam so the notch fuses seamlessly with the bar.
    if (ambient_glow && glow_strength > 0.005f) {
        D2D1_GRADIENT_STOP stops[3] = {
            { 0.0f, D2D1::ColorF(ambient_glow->r, ambient_glow->g, ambient_glow->b, glow_strength) },
            { 0.52f, D2D1::ColorF(ambient_glow->r, ambient_glow->g, ambient_glow->b, glow_strength * 0.28f) },
            { 1.0f, D2D1::ColorF(ambient_glow->r, ambient_glow->g, ambient_glow->b, 0.0f) },
        };
        ComPtr<ID2D1GradientStopCollection> sc;
        if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 3, &sc))) {
            ComPtr<ID2D1RadialGradientBrush> rb;
            if (SUCCEEDED(rt->CreateRadialGradientBrush(
                    D2D1::RadialGradientBrushProperties(
                        D2D1::Point2F(left + ear_l + 52.0f, height * 0.68f),
                        D2D1::Point2F(0.0f, 0.0f),
                        width * 0.55f,
                        height * 0.72f),
                    sc.Get(),
                    &rb))) {
                rt->FillGeometry(fill_geo.Get(), rb.Get());
            }
        }
    }

    // Open-top hairline stroke so the seam connecting to the top bar is completely invisible.
    ComPtr<ID2D1PathGeometry> stroke_geo;
    if (build_notch_path(false, stroke_geo)) {
        ComPtr<ID2D1SolidColorBrush> border_brush;
        if (SUCCEEDED(rt->CreateSolidColorBrush(border_color, &border_brush))) {
            rt->DrawGeometry(stroke_geo.Get(), border_brush.Get(), 1.0f);
        }
    }
}

} // namespace dw
