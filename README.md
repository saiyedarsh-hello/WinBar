# winBar

A lightweight native top bar for Windows 10 and 11 built with C++20, Win32, Direct2D, and DirectWrite.

winBar compiles to a single statically linked executable (~658 KB) with no external runtimes, browser engines, or background frameworks.

**[Download for Windows (Latest Release)](https://github.com/saiyedarsh-hello/WinBar/releases/latest)**

## Features

- **Top bar layout** — Slim obsidian bar anchored to the top of the screen with optional AppBar space reservation.
- **Pixel Earth & Moon menu** — Displays a 16x16 pixel-art Earth by day (06:00–18:59) and Moon by night (19:00–05:59) with a custom dark menu matching the bar theme.
- **Now Playing** — Event-driven Windows media integration (GSMTC). Stays visible while paused and slides away automatically when media closes.
- **Weather** — Current temperature and conditions fetched in the background via Open-Meteo (no API key required) with Celsius/Fahrenheit toggle.
- **Combined Date & Time pill** — Click the date to open the iOS-style Calendar drawer with per-day tasks; click the time to open the Clock drawer.
- **System Stats** — Live CPU, RAM, and network usage in a compact expandable notch drawer.
- **Volume & Mixer** — Master volume control (including mouse-wheel scrolling on the bar) plus per-app Core Audio volume mixer.
- **Battery** — Charge level and status on laptops (hidden automatically on desktops without a battery).
- **Toggleable widgets** — Enable or disable individual bar widgets from the **Bar Widgets** submenu in either the left Earth/Moon menu or the system tray menu.
- **Fullscreen and overlay awareness** — Automatically hides for fullscreen apps and yields cleanly beneath Windows Snipping Tool and system overlays.
- **Smooth morphing drawers** — Corner- and center-anchored notch drawers rendered directly onto layered premultiplied surfaces.
- **Per-Monitor DPI v2 aware** — Scales cleanly across different display densities.

## Bar Layout

```
[Earth/Moon] [Music*] [Weather*]     [Date | Time]     [CPU / RAM*] [Volume*] [Battery*]
```

Items marked with `*` can be toggled on or off. Music also hides when no media session is active, and Battery hides on desktops without a battery.

## Install

Download `winBar-Setup.exe` from the [GitHub Releases page](https://github.com/saiyedarsh-hello/WinBar/releases/latest) (or use the build output) and run it on any Windows 10/11 PC:

- Installs to `%LOCALAPPDATA%\Programs\winBar\` with no administrator privileges required.
- Creates a Start Menu shortcut and optional Desktop shortcut.
- Optional Start with Windows toggle.
- Registers in **Settings > Apps > Installed Apps** with an uninstaller.
- Supports `--silent` for quiet install and `--uninstall` for removal.

## Build from Source

Requirements:
- Windows 10/11
- Visual Studio 2022 or Visual Studio Build Tools with the C++ desktop workload and Windows SDK

Run:

```bat
build.bat
```

Outputs:
- `build\winBar.exe` — standalone portable executable (`/MT`, Release x64)
- `build\winBar-Setup.exe` — self-contained single-file installer

You can also open the folder with CMake using `CMakeLists.txt` to build `winBar.exe`.

## Self-Test

```bat
build\winBar.exe --self-test
```

Initializes Direct2D/DirectWrite, instantiates each widget, samples data, and performs an offscreen render check without leaving windows open.

## Configuration

- Settings are stored in `%APPDATA%\DeskWidgets\config.ini`.
- Calendar tasks are stored in `%APPDATA%\DeskWidgets\tasks.txt`.

Right-click the system tray icon or click the left Earth/Moon icon to configure bar widgets, accent color, opacity, fullscreen auto-hide, top-space reservation, and autostart.

## Project Structure

```
src/
  main.cpp                  Entry point and single-instance check
  core/
    app.hpp / .cpp          Application lifecycle, settings, and tray integration
    config.hpp / .cpp       INI config persistence
    graphics.hpp / .cpp     Direct2D/DirectWrite context and drawing helpers
    popup_menu.hpp / .cpp   Custom obsidian popup menu
    top_bar.hpp / .cpp      Top bar window, AppBar, notch drawers, and animations
    tray.hpp / .cpp         System tray icon and menu
    audio_mixer.hpp / .cpp  Windows Core Audio master and per-app mixer
    weather_service.*       Background WinHTTP weather fetcher
    widget.hpp              Widget interface
    widget_host.*           Layered widget host
  widgets/
    registry.hpp / .cpp     Widget registry
    clock_widget.*          Clock widget
    sysstats_widget.*       CPU, RAM, network, and battery stats widget
    media_widget.*          Windows GSMTC media session widget
    calendar_widget.*       Calendar and per-day task widget
resources/
  DeskWidgets.ico           Multi-resolution minimal winBar icon
  app.rc / resource.h       Windows icon resource
installer/
  setup.cpp                 Standalone dark-themed installer and uninstaller
  setup.rc / setup_resource.h
build.bat                   MSVC x64 build script for winBar and installer
CMakeLists.txt              CMake build configuration
```
