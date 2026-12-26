#pragma once

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <d2d1.h>

#include <string>
#include <vector>

namespace dw {

class GraphicsContext;

struct ObsidianMenuItem {
    UINT id = 0;
    std::wstring label;
    bool checked = false;
    bool separator = false;
    bool destructive = false;
    bool has_swatch = false;
    D2D1_COLOR_F swatch_color = D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f);
    std::vector<ObsidianMenuItem> submenu;

    static ObsidianMenuItem make_separator() {
        ObsidianMenuItem it;
        it.separator = true;
        return it;
    }

    static ObsidianMenuItem make_action(
        UINT cmd_id,
        std::wstring text,
        bool is_checked = false,
        bool is_destructive = false) {
        ObsidianMenuItem it;
        it.id = cmd_id;
        it.label = std::move(text);
        it.checked = is_checked;
        it.destructive = is_destructive;
        return it;
    }

    static ObsidianMenuItem make_swatch(
        UINT cmd_id,
        std::wstring text,
        D2D1_COLOR_F color,
        bool is_checked = false) {
        ObsidianMenuItem it;
        it.id = cmd_id;
        it.label = std::move(text);
        it.checked = is_checked;
        it.has_swatch = true;
        it.swatch_color = color;
        return it;
    }

    static ObsidianMenuItem make_submenu(
        std::wstring text,
        std::vector<ObsidianMenuItem> children) {
        ObsidianMenuItem it;
        it.label = std::move(text);
        it.submenu = std::move(children);
        return it;
    }
};

// Displays a sleek obsidian pitch-black Direct2D popup menu matching the DeskWidgets theme.
// Returns the selected command ID, or 0 if dismissed.
UINT show_obsidian_menu(
    HWND owner,
    GraphicsContext& graphics,
    const std::vector<ObsidianMenuItem>& items,
    POINT screen_pt,
    D2D1_COLOR_F accent,
    bool align_bottom_up = false);

// Converts a Win32 HMENU (e.g. from IWidget::populate_menu) into an obsidian-themed popup menu.
UINT show_obsidian_from_hmenu(
    HWND owner,
    GraphicsContext& graphics,
    HMENU hmenu,
    POINT screen_pt,
    D2D1_COLOR_F accent,
    bool align_bottom_up = false);

} // namespace dw
