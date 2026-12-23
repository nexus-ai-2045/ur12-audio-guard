#pragma once
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0a00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <cfgmgr32.h>
#include <ks.h>
#include <ksmedia.h>
#include <tlhelp32.h>
#include <strsafe.h>
#include "decision.hpp"

namespace ur12 {

template <typename T> class Com {
    T *p_ = nullptr;
public:
    Com() = default;
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;
    ~Com() { reset(); }
    void reset() { if (p_) { p_->Release(); p_ = nullptr; } }
    T **out() { reset(); return &p_; }
    void **address() { return reinterpret_cast<void **>(out()); }
    T *get() const { return p_; }
    T *operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
};

struct Property {
    PROPVARIANT v{};
    ~Property() { PropVariantClear(&v); }
};

struct Signal {
    HANDLE h;
    explicit Signal(BOOL manual = FALSE) : h(CreateEventW(nullptr, manual, FALSE, nullptr)) {}
    Signal(const Signal &) = delete;
    Signal &operator=(const Signal &) = delete;
    ~Signal() { if (h) CloseHandle(h); }
    void set() const { SetEvent(h); }
};

inline HRESULT enumerator(Com<IMMDeviceEnumerator> &e) {
    return CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                            __uuidof(IMMDeviceEnumerator), e.address());
}

inline bool validFormat(const WAVEFORMATEXTENSIBLE &f) {
    auto &w = f.Format;
    return w.wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        w.cbSize == sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX) &&
        w.nChannels == 2 && w.nSamplesPerSec == nominal && w.wBitsPerSample == 24 &&
        w.nBlockAlign == 6 && w.nAvgBytesPerSec == 6 * nominal &&
        f.Samples.wValidBitsPerSample == 24 && f.dwChannelMask == 3 &&
        IsEqualGUID(f.SubFormat, KSDATAFORMAT_SUBTYPE_PCM);
}

inline bool correctParent(const wchar_t *id) {
    wchar_t instance[256]{}, parentName[MAX_DEVICE_ID_LEN]{};
    if (FAILED(StringCchPrintfW(instance, ARRAYSIZE(instance), L"SWD\\MMDEVAPI\\%s", id)))
        return false;
    DEVINST child{}, parent{};
    if (CM_Locate_DevNodeW(&child, instance, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS ||
        CM_Get_Parent(&parent, child, 0) != CR_SUCCESS ||
        CM_Get_Device_IDW(parent, parentName, ARRAYSIZE(parentName), 0) != CR_SUCCESS)
        return false;
    constexpr wchar_t prefix[] = L"USB\\VID_0499&PID_170A\\";
    return _wcsnicmp(parentName, prefix, ARRAYSIZE(prefix)-1) == 0;
}

struct Target {
    Com<IMMDevice> device;
    WAVEFORMATEXTENSIBLE format{};
    wchar_t id[160]{};

    bool load(IMMDeviceEnumerator *devices) {
        id[0] = 0;
        if (FAILED(devices->GetDefaultAudioEndpoint(eRender, eMultimedia, device.out())))
            return false;
        LPWSTR endpoint = nullptr;
        if (FAILED(device->GetId(&endpoint)) || !endpoint) return false;
        bool copied = SUCCEEDED(StringCchCopyW(id, ARRAYSIZE(id), endpoint));
        CoTaskMemFree(endpoint);
        if (!copied || !correctParent(id)) return false;
        Com<IPropertyStore> props;
        Property name, fmt;
        if (FAILED(device->OpenPropertyStore(STGM_READ, props.out())) ||
            FAILED(props->GetValue(PKEY_Device_FriendlyName, &name.v)) ||
            name.v.vt != VT_LPWSTR || !name.v.pwszVal ||
            !wcsstr(name.v.pwszVal, L"Steinberg UR12") ||
            FAILED(props->GetValue(PKEY_AudioEngine_DeviceFormat, &fmt.v)) ||
            fmt.v.vt != VT_BLOB || fmt.v.blob.cbSize != sizeof(format) || !fmt.v.blob.pBlobData)
            return false;
        CopyMemory(&format, fmt.v.blob.pBlobData, sizeof(format));
        return validFormat(format);
    }
    bool unchanged(IMMDeviceEnumerator *devices) const {
        Target current;
        return current.load(devices) && _wcsicmp(id, current.id) == 0;
    }
};

class Stream {
    Com<IAudioClient> audio_;
    Com<IAudioRenderClient> render_;
    Com<IAudioClock> clock_;
    UINT32 frames_ = 0;
    UINT64 submitted_ = 0;
    UINT64 frequency_ = 0;
    UINT64 start_ = 0;
    Window window_;
    bool started_ = false;

    HRESULT fill(UINT32 n) {
        if (!n) return S_OK;
        BYTE *data = nullptr;
        HRESULT hr = render_->GetBuffer(n, &data);
        if (FAILED(hr)) return hr;
        hr = render_->ReleaseBuffer(n, AUDCLNT_BUFFERFLAGS_SILENT);
        if (SUCCEEDED(hr)) submitted_ += n;
        return hr;
    }

public:
    Signal ready;
    ~Stream() { stop(); }
    bool running() const { return started_; }
    UINT64 age() const { return GetTickCount64() - start_; }
    void stop() {
        if (audio_ && started_) audio_->Stop();
        started_ = false;
        clock_.reset();
        render_.reset();
        audio_.reset();
        window_.clear();
        submitted_ = 0;
        if (ready.h) ResetEvent(ready.h);
    }
    HRESULT open(const Target &target, bool exclusive) {
        stop();
        if (!ready.h || !target.device || !validFormat(target.format)) return E_INVALIDARG;
        HRESULT hr = target.device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, audio_.address());
        if (FAILED(hr)) return hr;
        GUID session{};
        hr = CoCreateGuid(&session);
        if (FAILED(hr)) return hr;
        if (exclusive) {
            const WAVEFORMATEX *format = &target.format.Format;
            hr = audio_->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, format, nullptr);
            if (hr != S_OK) return AUDCLNT_E_UNSUPPORTED_FORMAT;
            hr = audio_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, 2000000, 0, format, nullptr);
        } else {
            WAVEFORMATEX *mix = nullptr;
            hr = audio_->GetMixFormat(&mix);
            if (FAILED(hr)) return hr;
            constexpr DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                AUDCLNT_STREAMFLAGS_NOPERSIST | AUDCLNT_SESSIONFLAGS_EXPIREWHENUNOWNED |
                AUDCLNT_SESSIONFLAGS_DISPLAY_HIDE;
            if (mix && mix->nSamplesPerSec == nominal && mix->nChannels == 2)
                hr = audio_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 1000000, 0, mix, &session);
            else hr = AUDCLNT_E_UNSUPPORTED_FORMAT;
            CoTaskMemFree(mix);
            if (SUCCEEDED(hr)) hr = audio_->SetEventHandle(ready.h);
        }
        if (FAILED(hr)) return hr;
        hr = audio_->GetBufferSize(&frames_);
        if (FAILED(hr) || !frames_) return E_FAIL;
        hr = audio_->GetService(__uuidof(IAudioRenderClient), render_.address());
        if (FAILED(hr)) return hr;
        if (!exclusive) {
            hr = audio_->GetService(__uuidof(IAudioClock), clock_.address());
            if (FAILED(hr)) return hr;
            hr = clock_->GetFrequency(&frequency_);
            if (FAILED(hr) || !frequency_) return E_FAIL;
        }
        hr = fill(frames_);
        if (FAILED(hr)) return hr;
        hr = audio_->Start();
        if (SUCCEEDED(hr)) { started_ = true; start_ = GetTickCount64(); }
        return hr;
    }
    HRESULT advance(Result &result) {
        result = {};
        UINT32 padding = 0;
        HRESULT hr = audio_->GetCurrentPadding(&padding);
        if (FAILED(hr)) return hr;
        if (padding > frames_ || submitted_ < padding) return E_UNEXPECTED;
        if (clock_ && age() >= 300) {
            UINT64 position = 0, time = 0;
            hr = clock_->GetPosition(&position, &time);
            if (FAILED(hr)) return hr;
            if (!padding) {
                window_.clear();
                result = {Reading::uncertain};
            } else if (hr == S_OK) {
                result = window_.push({position, time, submitted_ - padding}, frequency_);
            }
        }
        return fill(frames_ - padding);
    }
};

}
