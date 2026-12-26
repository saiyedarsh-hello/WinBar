cmake_minimum_required(VERSION 3.20)
project(winBar LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(winBar WIN32
    src/main.cpp
    src/core/graphics.cpp
    src/core/config.cpp
    src/core/audio_mixer.cpp
    src/core/weather_service.cpp
    src/core/popup_menu.cpp
    src/core/widget_host.cpp
    src/core/top_bar.cpp
    src/core/tray.cpp
    src/core/app.cpp
    src/widgets/registry.cpp
    src/widgets/clock_widget.cpp
    src/widgets/sysstats_widget.cpp
    src/widgets/media_widget.cpp
    src/widgets/calendar_widget.cpp
    resources/app.rc
)

target_include_directories(winBar PRIVATE src resources)

target_compile_definitions(winBar PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

if(MSVC)
    target_compile_options(winBar PRIVATE
        /W4
        /permissive-
        /utf-8
        /bigobj
        $<$<CONFIG:Release>:/O2 /GL /Gy /Gw /MT>
    )
    target_link_options(winBar PRIVATE
        $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF /SUBSYSTEM:WINDOWS>
    )
endif()

target_link_libraries(winBar PRIVATE
    d2d1
    dwrite
    user32
    gdi32
    shell32
    ole32
    advapi32
    iphlpapi
    dwmapi
    windowscodecs
    windowsapp
    winmm
    winhttp
)
