#pragma once

#include "core/widget.hpp"

namespace dw {

class ClockWidget final : public IWidget {
public:
    std::wstring id() const override { return L"clock"; }
    std::wstring display_name() const override { return L"Clock"; }
    WidgetSize logical_size() const override { return { 172.0f, 172.0f }; }

    void on_init(const WidgetContext& ctx) override;
    UINT next_tick_delay_ms() const override;
    bool tick() override;
    void render(ID2D1RenderTarget* rt, const WidgetContext& ctx) override;
    void populate_menu(HMENU menu, UINT base_cmd) const override;
    bool on_menu_command(UINT cmd_offset, const WidgetContext& ctx) override;

    bool use_24h() const { return use_24h_; }
    bool show_seconds() const { return show_seconds_; }

private:
    bool use_24h_ = true;
    bool show_seconds_ = true;
    SYSTEMTIME last_time_{};
    bool has_time_ = false;

    ComPtr<IDWriteTextFormat> time_fmt_;
    ComPtr<IDWriteTextFormat> seconds_fmt_;
    ComPtr<IDWriteTextFormat> ampm_fmt_;
    ComPtr<IDWriteTextFormat> date_fmt_;
};

} // namespace dw
