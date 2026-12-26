#pragma once

#include "core/config.hpp"
#include "core/graphics.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace dw {

// Logical (96-DPI) size of a widget.
struct WidgetSize {
    float width;
    float height;
};

struct WidgetContext {
    GraphicsContext* graphics = nullptr;
    ConfigStore* config = nullptr;
    AccentPreset accent = AccentPreset::SignalOrange;
    float opacity = 1.0f; // 0.1..1.0
    bool hovered = false;
};

// Command ID range reserved for per-widget context menu items.
inline constexpr UINT kWidgetMenuCmdBase = 2000;
inline constexpr UINT kWidgetMenuCmdMax  = 2999;

// Base interface for every DeskWidgets widget.
// To add a new widget:
//   1. Subclass IWidget in src/widgets/<your_widget>.hpp/.cpp
//   2. Register it in register_builtin_widgets() inside src/widgets/registry.cpp
// The host handles layered transparency, DPI scaling, dragging, config persistence,
// fullscreen pause, tray toggles, and dirty-only redraw automatically.
class IWidget {
public:
    virtual ~IWidget() = default;

    // Stable ASCII-safe identifier used for config sections (e.g. L"clock").
    virtual std::wstring id() const = 0;

    // Friendly name shown in the system tray menu (e.g. L"Clock").
    virtual std::wstring display_name() const = 0;

    // Logical size at 96 DPI (may change dynamically for expandable widgets).
    virtual WidgetSize logical_size() const = 0;

    // Optional: logical size when collapsed (used for saving stable anchor positions).
    virtual WidgetSize collapsed_logical_size() const { return logical_size(); }

    // Called once after creation so the widget can load settings and cache DirectWrite formats.
    virtual void on_init(const WidgetContext& ctx) = 0;

    // Returns milliseconds until the next desired tick().
    // Returning 0 disables periodic polling (event-driven only).
    virtual UINT next_tick_delay_ms() const = 0;

    // Samples new data and returns true if the widget needs to be redrawn.
    // Returning false skips Direct2D rendering and UpdateLayeredWindow completely.
    virtual bool tick() = 0;

    // Draws the widget in logical (96-DPI) coordinates onto rt (0..width, 0..height).
    virtual void render(ID2D1RenderTarget* rt, const WidgetContext& ctx) = 0;

    // Optional: append custom items to this widget's right-click context menu.
    virtual void populate_menu(HMENU /*menu*/, UINT /*base_cmd*/) const {}

    // Optional: handle a custom context menu command (offset = cmd - kWidgetMenuCmdBase).
    // Return true if handled (the host will redraw and reschedule immediately).
    virtual bool on_menu_command(UINT /*cmd_offset*/, const WidgetContext& /*ctx*/) { return false; }

    // Optional: called whenever global theme/accent/opacity changes.
    virtual void on_style_changed(const WidgetContext& /*ctx*/) {}

    // Optional: interactive controls inside a widget (coordinates in 96-DPI logical pixels).
    // Returning true from hit_test_interactive disables dragging at that point and shows a hand cursor.
    virtual bool hit_test_interactive(float /*lx*/, float /*ly*/) const { return false; }

    // Returns true if hover visuals changed and the widget should redraw.
    virtual bool on_mouse_move(float /*lx*/, float /*ly*/) { return false; }

    // Optional: called when the widget's interactive hover state leaves.
    // Returns true if visuals/animation changed and the widget should redraw & reschedule timer.
    virtual bool on_mouse_leave() { return false; }

    // Optional: called whenever global theme/accent/opacity changes.
    virtual bool on_click(float /*lx*/, float /*ly*/, const WidgetContext& /*ctx*/) { return false; }
};

using WidgetFactory = std::function<std::unique_ptr<IWidget>()>;

class WidgetRegistry {
public:
    template <typename T>
    void register_widget() {
        factories_.push_back([]() -> std::unique_ptr<IWidget> {
            return std::make_unique<T>();
        });
    }

    std::vector<std::unique_ptr<IWidget>> create_all() const {
        std::vector<std::unique_ptr<IWidget>> result;
        result.reserve(factories_.size());
        for (const auto& f : factories_) {
            result.push_back(f());
        }
        return result;
    }

private:
    std::vector<WidgetFactory> factories_;
};

} // namespace dw
