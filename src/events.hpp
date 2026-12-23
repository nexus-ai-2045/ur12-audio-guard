#pragma once
#include "audio.hpp"

namespace ur12 {

class Notifications final : public IMMNotificationClient, public IAudioSessionNotification,
                            public IAudioSessionEvents {
    volatile LONG refs_ = 1;
public:
    Signal devices, sessions;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMMNotificationClient))
            *out = static_cast<IMMNotificationClient *>(this);
        else if (iid == __uuidof(IAudioSessionNotification))
            *out = static_cast<IAudioSessionNotification *>(this);
        else if (iid == __uuidof(IAudioSessionEvents))
            *out = static_cast<IAudioSessionEvents *>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override { return InterlockedDecrement(&refs_); }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { devices.set(); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { devices.set(); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { devices.set(); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR) override {
        devices.set();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY key) override {
        if (key.fmtid == PKEY_AudioEngine_DeviceFormat.fmtid &&
            key.pid == PKEY_AudioEngine_DeviceFormat.pid) devices.set();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnSessionCreated(IAudioSessionControl *) override {
        sessions.set();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnStateChanged(AudioSessionState) override {
        sessions.set();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnSessionDisconnected(AudioSessionDisconnectReason why) override {
        if (why == DisconnectReasonServerShutdown || why == DisconnectReasonDeviceRemoval ||
            why == DisconnectReasonFormatChanged) devices.set();
        else sessions.set();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDisplayNameChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnIconPathChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnSimpleVolumeChanged(float, BOOL, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnChannelVolumeChanged(DWORD, float *, DWORD, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnGroupingParamChanged(LPCGUID, LPCGUID) override { return S_OK; }
};

struct Activity {
    bool target = false;
    bool other = false;
    bool capture = false;
    bool busy() const { return target || other || capture; }
};

class SessionWatch {
    struct Endpoint {
        Com<IAudioSessionManager2> manager;
        bool capture = false;
    };
    Notifications &notify_;
    Endpoint endpoints_[64];
    Com<IAudioSessionControl> controls_[320];
    unsigned nEndpoints_ = 0;
    unsigned nControls_ = 0;
    bool covered_ = false;

    bool add(IMMDevice *device, bool capture) {
        if (nEndpoints_ >= ARRAYSIZE(endpoints_)) return false;
        Endpoint &ep = endpoints_[nEndpoints_];
        ep.capture = capture;
        HRESULT hr = device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                      ep.manager.address());
        if (FAILED(hr)) return false;
        hr = ep.manager->RegisterSessionNotification(&notify_);
        if (FAILED(hr)) { ep.manager.reset(); return false; }
        ++nEndpoints_;
        return true;
    }

    void clearControls() {
        while (nControls_) {
            auto &control = controls_[--nControls_];
            control->UnregisterAudioSessionNotification(&notify_);
            control.reset();
        }
    }

    bool scan(Endpoint &ep, bool &active) {
        Com<IAudioSessionEnumerator> all;
        int count = 0;
        if (FAILED(ep.manager->GetSessionEnumerator(all.out())) ||
            FAILED(all->GetCount(&count)) || count < 0) return false;
        for (int i = 0; i < count; ++i) {
            if (nControls_ >= ARRAYSIZE(controls_)) return false;
            auto &c = controls_[nControls_];
            if (FAILED(all->GetSession(i, c.out()))) return false;
            Com<IAudioSessionControl2> c2;
            if (FAILED(c->QueryInterface(__uuidof(IAudioSessionControl2), c2.address()))) return false;
            DWORD pid = 0;
            if (c2->GetProcessId(&pid) == S_OK && pid == GetCurrentProcessId()) {
                c.reset();
                continue;
            }
            AudioSessionState state{};
            if (FAILED(c->GetState(&state))) return false;
            if (state == AudioSessionStateExpired) { c.reset(); continue; }
            if (FAILED(c->RegisterAudioSessionNotification(&notify_))) return false;
            ++nControls_;
            if (FAILED(c->GetState(&state))) return false;
            if (state == AudioSessionStateActive) active = true;
        }
        return true;
    }

public:
    explicit SessionWatch(Notifications &n) : notify_(n) {}
    ~SessionWatch() { clear(); }
    void clear() {
        clearControls();
        while (nEndpoints_) {
            auto &ep = endpoints_[--nEndpoints_];
            ep.manager->UnregisterSessionNotification(&notify_);
            ep.manager.reset();
        }
        covered_ = false;
    }
    bool bind(const Target &target) {
        clear();
        return add(target.device.get(), false);
    }
    bool coverAll(IMMDeviceEnumerator *devices, const Target &target) {
        if (covered_) return true;
        if (nEndpoints_ != 1) return false;
        for (int kind = 0; kind < 2; ++kind) {
            Com<IMMDeviceCollection> all;
            UINT count = 0;
            if (FAILED(devices->EnumAudioEndpoints(kind ? eCapture : eRender, DEVICE_STATE_ACTIVE, all.out())) ||
                FAILED(all->GetCount(&count))) return false;
            for (UINT i = 0; i < count; ++i) {
                Com<IMMDevice> d;
                LPWSTR id = nullptr;
                if (FAILED(all->Item(i, d.out())) || FAILED(d->GetId(&id)) || !id) return false;
                bool skip = _wcsicmp(id, target.id) == 0;
                CoTaskMemFree(id);
                if (!skip && !add(d.get(), kind != 0)) return false;
            }
        }
        covered_ = true;
        return true;
    }
    bool covered() const { return covered_; }
    bool read(Activity &a) {
        a = {};
        clearControls();
        if (!nEndpoints_) return false;
        for (unsigned i = 0; i < nEndpoints_; ++i) {
            auto &ep = endpoints_[i];
            bool &active = i == 0 ? a.target : (ep.capture ? a.capture : a.other);
            if (!scan(ep, active)) return false;
        }
        return true;
    }
};

inline bool studioProcess(const wchar_t *file) {
    static const wchar_t *const names[] = {
        L"Cubase", L"Nuendo", L"WaveLab", L"Studio One", L"REAPER", L"Ableton Live",
        L"FL64", L"FL Studio", L"Bitwig", L"obs32", L"obs64", L"SYNCROOM", L"rekordbox",
        L"Audacity", L"Voicemeeter", L"ysusb_cp", L"ProTools", L"VSTHost", L"Dorico"
    };
    for (const auto name : names)
        if (_wcsnicmp(file, name, lstrlenW(name)) == 0) return true;
    return false;
}

inline bool studioOpen() {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return true;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool busy = true;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (studioProcess(entry.szExeFile)) { CloseHandle(snapshot); return true; }
        } while (Process32NextW(snapshot, &entry));
        busy = GetLastError() != ERROR_NO_MORE_FILES;
    }
    CloseHandle(snapshot);
    return busy;
}

}
