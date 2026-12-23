#pragma once
#include "engine.hpp"
#include <shellapi.h>

namespace ur12 {

constexpr wchar_t windowClass[] = L"UR12AudioGuard.Events.1";
constexpr wchar_t product[] = L"UR12 音割れ自動復旧";
constexpr UINT stateMessage = WM_APP + 81;
constexpr UINT iconMessage = WM_APP + 82;
constexpr UINT measureCommand = 401, pauseCommand = 402, resumeCommand = 403;
constexpr UINT logCommand = 404, quitCommand = 405, showCommand = 406;
static Runtime runtime;
inline HWND window = nullptr;
inline HANDLE worker = nullptr;
inline UINT taskbarCreated = 0;
inline State shown = State::starting;
inline wchar_t logPath[MAX_PATH]{};
inline wchar_t statusLine[128]{};
inline HICON trayIcon = nullptr;
inline bool closing = false;
inline uint64_t lastHealthyLog = 0;

inline const wchar_t *label(State s) {
    switch (s) {
    case State::starting: return L"起動中";
    case State::unavailable: return L"対象外の機器または形式";
    case State::waiting: return L"再生開始を待機中";
    case State::measuring: return L"再生速度を測定中";
    case State::normal: return L"再生速度は正常";
    case State::pending: return L"速度のずれを検知・使用終了待ち";
    case State::quiet: return L"復旧前の待機中";
    case State::confirming: return L"復旧前に無音で再確認中";
    case State::repairing: return L"4秒間の無音再生で復旧中";
    case State::verifying: return L"復旧後の速度を確認中";
    case State::recovered: return L"復旧後の速度は正常";
    case State::avoided: return L"復旧を見送りました";
    case State::interrupted: return L"機器の使用を検知・復旧を中断";
    case State::unverified: return L"正常な速度を確認できません";
    case State::failed: return L"音声機器の確認または復旧に失敗";
    case State::paused: return L"一時停止中";
    case State::blocked: return L"測定または復旧を保留中";
    case State::stopped: return L"終了";
    }
    return L"確認中";
}

inline void logState(State s, double rate, HRESULT hr) {
    if (!logPath[0] || s == State::waiting || s == State::measuring) return;
    auto now = GetTickCount64();
    if (s == State::normal && lastHealthyLog && now - lastHealthyLog < 300000) return;
    if (s == State::normal) lastHealthyLog = now;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t line[256]{}, extra[64]{};
    if (FAILED(hr)) StringCchPrintfW(extra, ARRAYSIZE(extra), L" (0x%08lX)", DWORD(hr));
    else if (rate > 0 && s != State::paused && s != State::stopped)
        StringCchPrintfW(extra, ARRAYSIZE(extra), L" (%.1f フレーム/秒)", rate);
    StringCchPrintfW(line, ARRAYSIZE(line), L"%04u-%02u-%02u %02u:%02u:%02u  %s%s\r\n",
        t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, label(s), extra);
    char utf8[1024]{};
    int bytes = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof(utf8), nullptr, nullptr);
    HANDLE f = CreateFileW(logPath, FILE_APPEND_DATA | FILE_READ_ATTRIBUTES, FILE_SHARE_READ |
        FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER size{};
    DWORD written = 0;
    if (bytes > 1 && GetFileSizeEx(f, &size) && size.QuadPart + bytes - 1 <= 1024 * 1024)
        WriteFile(f, utf8, DWORD(bytes-1), &written, nullptr);
    CloseHandle(f);
}

inline HICON makeIcon(COLORREF color) {
    constexpr int side = 32;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = side;
    info.bmiHeader.biHeight = -side;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *raw = nullptr;
    HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &raw, nullptr, 0);
    if (!bitmap || !raw) return nullptr;
    DWORD maskRows[side]{};
    HBITMAP mask = CreateBitmap(side, side, 1, 1, maskRows);
    auto pixels = static_cast<DWORD *>(raw);
    const int heights[] = {4, 8, 12, 6, 9};
    DWORD ink = 0xff000000u | (GetRValue(color)<<16) | (GetGValue(color)<<8) | GetBValue(color);
    for (int y = 0; y < side; ++y) for (int x = 0; x < side; ++x) {
        int dx = x < 16 ? 15 - x : x - 16;
        int dy = y < 16 ? 15 - y : y - 16;
        bool bar = x >= 4 && x < 28 && ((x-4) % 5 < 4) && dy < heights[(x-4)/5];
        pixels[y*side + x] = bar ? ink : dx*dx + dy*dy < 245 ? 0xff132339u : 0;
    }
    ICONINFO icon{};
    icon.fIcon = TRUE;
    icon.hbmMask = mask;
    icon.hbmColor = bitmap;
    HICON result = mask ? CreateIconIndirect(&icon) : nullptr;
    if (mask) DeleteObject(mask);
    DeleteObject(bitmap);
    return result;
}

inline COLORREF ink(State s) {
    switch (s) {
    case State::unavailable: case State::paused: return RGB(166,181,194);
    case State::starting: case State::waiting: case State::measuring: return RGB(93,194,255);
    case State::recovered: case State::normal: case State::avoided: return RGB(63,231,173);
    case State::failed: case State::interrupted: case State::unverified: return RGB(255,109,103);
    default: return RGB(255,195,88);
    }
}

inline NOTIFYICONDATAW iconData() {
    NOTIFYICONDATAW n{};
    n.cbSize = sizeof(n);
    n.hWnd = window;
    n.uID = 1;
    return n;
}

inline void refreshTray(bool create) {
    auto n = iconData();
    n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    n.uCallbackMessage = iconMessage;
    HICON next = makeIcon(ink(shown));
    n.hIcon = next ? next : LoadIconW(nullptr, IDI_APPLICATION);
    StringCchCopyW(n.szTip, ARRAYSIZE(n.szTip), statusLine);
    if (create || !Shell_NotifyIconW(NIM_MODIFY, &n)) {
        if (Shell_NotifyIconW(NIM_ADD, &n)) {
            n.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &n);
        }
    }
    if (trayIcon) DestroyIcon(trayIcon);
    trayIcon = next;
}

inline void notify(const wchar_t *text) {
    auto n = iconData();
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    StringCchCopyW(n.szInfoTitle, ARRAYSIZE(n.szInfoTitle), product);
    StringCchCopyW(n.szInfo, ARRAYSIZE(n.szInfo), text);
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

inline void display(State state, DWORD tenths) {
    bool changed = state != shown;
    shown = state;
    if ((state == State::normal || state == State::recovered || state == State::pending) && tenths)
        StringCchPrintfW(statusLine, ARRAYSIZE(statusLine), L"%s  |  %s  (%u.%u フレーム/秒)",
            product, label(shown), tenths/10, tenths%10);
    else StringCchPrintfW(statusLine, ARRAYSIZE(statusLine), L"%s  |  %s", product, label(shown));
    SetWindowTextW(window, statusLine);
    refreshTray(false);
    if (!changed) return;
    if (state == State::pending)
        notify(L"再生速度のずれを検知しました。音声の使用が終わってから再確認します。");
    else if (state == State::recovered)
        notify(L"4秒間の無音再生後、再生速度が正常に戻りました。");
    else if (state == State::unverified || state == State::interrupted)
        notify(L"復旧を確認できませんでした。繰り返し専有せずに停止しました。");
}

inline void menu() {
    HMENU popup = CreatePopupMenu();
    if (!popup) return;
    AppendMenuW(popup, MF_STRING | MF_DISABLED, 0, statusLine);
    AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    bool enabled = !runtime.paused() && (shown == State::waiting || shown == State::avoided ||
        shown == State::recovered || shown == State::unverified || shown == State::failed ||
        shown == State::interrupted || shown == State::blocked || shown == State::normal);
    AppendMenuW(popup, MF_STRING | (enabled ? 0 : MF_GRAYED), measureCommand, L"無音で速度を確認");
    AppendMenuW(popup, MF_STRING, runtime.paused() ? resumeCommand : pauseCommand,
        runtime.paused() ? L"自動検知を再開" : L"自動検知を一時停止");
    AppendMenuW(popup, MF_STRING, logCommand, L"記録を開く");
    AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(popup, MF_STRING, quitCommand, L"終了");
    POINT p{};
    GetCursorPos(&p);
    SetForegroundWindow(window);
    UINT id = TrackPopupMenu(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                             p.x, p.y, 0, window, nullptr);
    DestroyMenu(popup);
    PostMessageW(window, WM_NULL, 0, 0);
    if (id) PostMessageW(window, WM_COMMAND, id, 0);
}

}
