#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "core/app.hpp"

#include <cstring>

int WINAPI wWinMain(HINSTANCE hinstance, HINSTANCE, PWSTR cmd_line, int) {
    // Crisp scaling across mixed-DPI monitors.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // Optional deterministic headless self-test flag.
    if (cmd_line && wcsstr(cmd_line, L"--self-test") != nullptr) {
        dw::App app;
        const int rc = app.run_self_test();
        if (SUCCEEDED(com_hr)) CoUninitialize();
        return rc;
    }

    // Ensure only one lightweight instance runs in the background.
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\winBar.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        if (SUCCEEDED(com_hr)) CoUninitialize();
        return 0;
    }

    int exit_code = 0;
    {
        dw::App app;
        if (app.initialize(hinstance)) {
            exit_code = app.run();
        } else {
            exit_code = 1;
        }
    }

    if (mutex) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
    }
    if (SUCCEEDED(com_hr)) CoUninitialize();
    return exit_code;
}
