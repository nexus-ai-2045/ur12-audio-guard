#include "events.hpp"
#include <stdio.h>

using namespace ur12;

static Notifications notices;

static bool isPlaying(IMMDevice *device, DWORD process, bool &playing) {
    Com<IAudioSessionManager2> manager;
    Com<IAudioSessionEnumerator> sessions;
    int count = 0;
    playing = false;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, manager.address())) ||
        FAILED(manager->GetSessionEnumerator(sessions.out())) ||
        FAILED(sessions->GetCount(&count))) return false;
    for (int i = 0; i < count; ++i) {
        Com<IAudioSessionControl> control;
        Com<IAudioSessionControl2> endpoint;
        AudioSessionState status{};
        DWORD pid = 0;
        if (FAILED(sessions->GetSession(i, control.out())) ||
            FAILED(control->QueryInterface(__uuidof(IAudioSessionControl2), endpoint.address()))) return false;
        if (endpoint->GetProcessId(&pid) == S_OK && pid == process) {
            if (FAILED(control->GetState(&status))) return false;
            if (status == AudioSessionStateActive) playing = true;
        }
    }
    return true;
}

static bool startPlayback(PROCESS_INFORMATION &child) {
    wchar_t file[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, file, ARRAYSIZE(file));
    if (!length || length >= ARRAYSIZE(file)) return false;
    wchar_t *slash = wcsrchr(file, L'\\');
    if (!slash) return false;
    slash[1] = 0;
    if (FAILED(StringCchCatW(file, ARRAYSIZE(file), L"playback.exe"))) return false;
    wchar_t args[] = L"playback.exe 8";
    STARTUPINFOW start{};
    start.cb = sizeof(start);
    return CreateProcessW(file, args, nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                          nullptr, nullptr, &start, &child) != 0;
}

static int listen() {
    Com<IMMDeviceEnumerator> devices;
    Target target;
    SessionWatch sessions(notices);
    if (FAILED(enumerator(devices)) || !target.load(devices.get()) ||
        !sessions.bind(target)) return 2;
    Activity a;
    if (!sessions.coverAll(devices.get(), target) || !sessions.read(a)) return 3;
    if (a.busy() || studioOpen()) return 4;
    PROCESS_INFORMATION child{};
    if (!startPlayback(child)) return 5;
    CloseHandle(child.hThread);
    bool active = false, ended = false;
    const auto limit = GetTickCount64() + 18000;
    for (;;) {
        const auto now = GetTickCount64();
        if (now >= limit || WaitForSingleObject(notices.sessions.h, DWORD(limit-now)) != WAIT_OBJECT_0)
            break;
        bool playing = false;
        if (!sessions.read(a) || !isPlaying(target.device.get(), child.dwProcessId, playing)) break;
        if (active && !playing) { ended = true; break; }
        if (playing && a.target) active = true;
    }
    DWORD code = STILL_ACTIVE;
    if (WaitForSingleObject(child.hProcess, 10000) == WAIT_OBJECT_0)
        GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hProcess);
    printf("playback=%lu start_event=%d end_event=%d\n", code, active, ended);
    return code != 0 ? 6 : (!active || !ended) ? 7 : 0;
}

int main() {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
    int result = listen();
    CoUninitialize();
    printf("events exit=%d\n", result);
    return result;
}
