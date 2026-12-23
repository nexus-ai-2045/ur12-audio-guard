#include "tray.hpp"

namespace ur12 {

void report(State state, double rate, HRESULT hr) {
    logState(state, rate, hr);
    auto tenths = rate >= 0 && rate <= 1000000 ? DWORD(rate * 10 + 0.5) : 0;
    PostMessageW(window, stateMessage, WPARAM(state), LPARAM(tenths));
}

DWORD WINAPI workerMain(void *) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) { report(State::failed, 0, hr); return 1; }
    {
        Engine engine(runtime, report);
        engine.run();
    }
    CoUninitialize();
    return 0;
}

void requestExit() {
    if (closing) return;
    closing = true;
    runtime.stop.set();
    auto n = iconData();
    Shell_NotifyIconW(NIM_DELETE, &n);
    PostQuitMessage(0);
}

LRESULT CALLBACK events(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg && msg == taskbarCreated) { refreshTray(true); return 0; }
    switch (msg) {
    case WM_QUERYENDSESSION:
        return TRUE;
    case WM_ENDSESSION:
        if (wp) requestExit();
        return 0;
    case WM_CLOSE: requestExit(); return 0;
    case WM_POWERBROADCAST:
        if (wp == PBT_APMSUSPEND || wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
            InterlockedExchange(&runtime.suspended, wp == PBT_APMSUSPEND ? 1 : 0);
            runtime.notice.devices.set();
        }
        return TRUE;
    case stateMessage:
        if (!closing) display(State(wp), DWORD(lp));
        return 0;
    case iconMessage:
        if (LOWORD(lp) == WM_CONTEXTMENU || LOWORD(lp) == NIN_SELECT || LOWORD(lp) == NIN_KEYSELECT)
            menu();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case pauseCommand: case resumeCommand:
            InterlockedExchange(&runtime.pause, LOWORD(wp) == pauseCommand ? 1 : 0);
            InterlockedExchange(&runtime.check, 0);
            runtime.change.set();
            break;
        case measureCommand:
            if (!runtime.paused()) {
                InterlockedExchange(&runtime.check, 1);
                runtime.change.set();
            }
            break;
        case showCommand: menu(); break;
        case logCommand:
            if (logPath[0]) ShellExecuteW(hwnd, L"open", logPath, nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case quitCommand: requestExit(); break;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void printStatus(HWND other) {
    wchar_t s[180]{};
    StringCchPrintfW(s, ARRAYSIZE(s), L"%s  |  停止中", product);
    if (other) GetWindowTextW(other, s, ARRAYSIZE(s));
    StringCchCatW(s, ARRAYSIZE(s), L"\r\n");
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0, n = 0;
    if (GetConsoleMode(output, &mode)) WriteConsoleW(output, s, lstrlenW(s), &n, nullptr);
    else {
        char data[768]{};
        int len = WideCharToMultiByte(CP_UTF8, 0, s, -1, data, sizeof(data), nullptr, nullptr);
        if (len > 1) WriteFile(output, data, len-1, &n, nullptr);
    }
}

int run(HINSTANCE instance, const char *arg) {
    HWND other = FindWindowW(windowClass, nullptr);
    if (lstrcmpiA(arg, "--status") == 0) { printStatus(other); return other ? 0 : 3; }
    if (*arg) {
        UINT cmd = lstrcmpiA(arg, "--stop") == 0 ? quitCommand :
           lstrcmpiA(arg, "--pause") == 0 ? pauseCommand :
           lstrcmpiA(arg, "--resume") == 0 ? resumeCommand :
           lstrcmpiA(arg, "--check") == 0 ? measureCommand : 0;
        if (!cmd) return 2;
        if (!other) return 3;
        return PostMessageW(other, WM_COMMAND, cmd, 0) ? 0 : 4;
    }
    HANDLE lock = CreateMutexW(nullptr, FALSE, L"Local\\UR12AudioGuard.Events.1");
    if (!lock) return 5;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(lock);
        return 0;
    }
    if (!runtime.valid()) return 6;
    wchar_t exe[MAX_PATH]{};
    DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        wchar_t *last = wcsrchr(exe, L'\\');
        if (last) {
            last[1] = 0;
            if (FAILED(StringCchPrintfW(logPath, ARRAYSIZE(logPath), L"%sUR12Guard.log", exe)))
                logPath[0] = 0;
        }
    }
    taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW wc{};
    wc.hInstance = instance;
    wc.lpfnWndProc = events;
    wc.lpszClassName = windowClass;
    if (!RegisterClassW(&wc)) return 7;
    window = CreateWindowExW(WS_EX_TOOLWINDOW, windowClass, product, WS_POPUP, 0, 0, 0, 0,
                             nullptr, nullptr, instance, nullptr);
    if (!window) return 8;
    display(State::starting, 0);
    logState(State::starting, 0, S_OK);
    worker = CreateThread(nullptr, 0, workerMain, nullptr, 0, nullptr);
    if (!worker) { requestExit(); return 9; }
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    requestExit();
    if (WaitForSingleObject(worker, 5000) != WAIT_OBJECT_0) ExitProcess(10);
    CloseHandle(worker);
    if (trayIcon) DestroyIcon(trayIcon);
    DestroyWindow(window);
    CloseHandle(lock);
    return 0;
}

}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR args, int) {
    return ur12::run(instance, args);
}
