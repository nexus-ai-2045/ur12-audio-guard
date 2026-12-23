#pragma once
#include "events.hpp"

namespace ur12 {

enum class State {
    starting, unavailable, waiting, measuring, normal, pending, quiet, confirming, repairing,
    verifying, recovered, avoided, interrupted, unverified, failed, paused, blocked, stopped
};

struct Runtime {
    Signal stop{TRUE}, change;
    Notifications notice;
    volatile LONG pause = 0;
    volatile LONG suspended = 0;
    volatile LONG check = 0;
    bool paused() const { return pause != 0 || suspended != 0; }
    bool stopping() const { return WaitForSingleObject(stop.h, 0) == WAIT_OBJECT_0; }
    bool valid() const { return stop.h && change.h && notice.sessions.h && notice.devices.h; }
};

using Report = void (*)(State, double, HRESULT);

enum class Mode { idle, playing, checking, confirming, exclusive, verifying, gated };

template<class Audio = Stream, class Sessions = SessionWatch, bool (*studioBusy)() = studioOpen>
class Monitor {
    Runtime &runtime_;
    Report report_;
    Com<IMMDeviceEnumerator> devices_;
    Target target_;
    Sessions watch_;
    Audio stream_;
    Recovery recovery_;
    Streak streak_;
    Mode mode_ = Mode::idle;
    bool bound_ = false;
    bool registered_ = false;
    bool active_ = false;
    bool normalSeen_ = false;
    bool pendingFinal_ = false;
    bool cooldownNotice_ = false;
    UINT64 idleDue_ = 0;
    UINT64 rebindDue_ = 0;
    UINT64 streamDue_ = 0;
    UINT64 incidentDue_ = 0;
    unsigned failures_ = 0;
    double lastRate_ = 0;

    void show(State s, HRESULT hr = S_OK) { report_(s, lastRate_, hr); }
    void releaseStream() {
        stream_.stop();
        streak_.clear();
        streamDue_ = 0;
        normalSeen_ = false;
        cooldownNotice_ = false;
        mode_ = Mode::idle;
    }
    void unbind() {
        releaseStream();
        watch_.clear();
        if (registered_) devices_->UnregisterEndpointNotificationCallback(&runtime_.notice);
        registered_ = false;
        bound_ = false;
        active_ = false;
        target_.device.reset();
        devices_.reset();
        idleDue_ = 0;
        incidentDue_ = 0;
        pendingFinal_ = false;
        recovery_.cancel();
    }
    void lost(HRESULT error) {
        if (recovery_.pending()) recovery_.block();
        unbind();
        show(State::failed, error);
        if (failures_ < 6) ++failures_;
        rebindDue_ = GetTickCount64() + (1000ULL << failures_);
    }

    bool beginShared(Mode kind) {
        releaseStream();
        HRESULT hr = stream_.open(target_, false);
        if (FAILED(hr)) {
            stream_.stop();
            if (kind == Mode::confirming || kind == Mode::verifying) {
                finishIncident(State::unverified, hr);
            } else {
                mode_ = Mode::gated;
                show(State::blocked, hr);
            }
            return false;
        }
        mode_ = kind;
        streamDue_ = GetTickCount64() + 2000;
        show(kind == Mode::confirming ? State::confirming :
             (kind == Mode::verifying ? State::verifying : State::measuring));
        return true;
    }

    void finishIncident(State result, HRESULT error = S_OK) {
        if (result == State::unverified || result == State::failed || result == State::interrupted)
            recovery_.block();
        releaseStream();
        recovery_.cancel();
        pendingFinal_ = false;
        idleDue_ = 0;
        incidentDue_ = 0;
        show(result, error);
        if (!watch_.bind(target_)) { lost(E_FAIL); return; }
        Activity a;
        if (!watch_.read(a)) { lost(E_FAIL); return; }
        active_ = a.target;
        if (active_) beginShared(Mode::playing);
    }

    void postpone(const Activity &a) {
        if (mode_ == Mode::confirming) releaseStream();
        pendingFinal_ = false;
        idleDue_ = 0;
        if (a.busy() || studioBusy()) {
            show(State::pending);
        } else {
            idleDue_ = GetTickCount64() + idleDelayMs;
            show(State::quiet);
        }
    }

    void refresh() {
        if (!bound_) return;
        Activity a;
        if (!watch_.read(a)) { lost(E_FAIL); return; }
        active_ = a.target;
        if (mode_ == Mode::exclusive) {
            if (a.busy()) finishIncident(State::interrupted);
            return;
        }
        if (recovery_.pending()) {
            if (a.busy() || (mode_ != Mode::confirming && !pendingFinal_)) postpone(a);
            return;
        }
        if (mode_ == Mode::verifying) return;
        if (active_) {
            if (mode_ == Mode::checking) mode_ = Mode::playing;
            if (mode_ == Mode::idle) beginShared(Mode::playing);
        } else if (mode_ == Mode::playing && !cooldownNotice_ &&
                   (!normalSeen_ || streak_.partialShift())) {
            if (stream_.age() < 7000) mode_ = Mode::checking;
            else beginShared(Mode::checking);
        } else if (mode_ == Mode::playing || mode_ == Mode::gated) {
            releaseStream();
            show(State::waiting);
        }
    }

    void bind() {
        bool interrupted = mode_ == Mode::exclusive || mode_ == Mode::verifying;
        unbind();
        rebindDue_ = 0;
        if (runtime_.paused()) { show(State::paused); return; }
        HRESULT hr = enumerator(devices_);
        if (FAILED(hr)) { lost(hr); return; }
        hr = devices_->RegisterEndpointNotificationCallback(&runtime_.notice);
        if (FAILED(hr)) { lost(hr); return; }
        registered_ = true;
        if (!target_.load(devices_.get())) { show(State::unavailable); return; }
        if (!watch_.bind(target_)) { lost(E_FAIL); return; }
        bound_ = true;
        show(interrupted ? State::unverified : State::waiting);
        refresh();
        if (bound_) failures_ = 0;
    }

    void candidate() {
        if (!recovery_.detect(GetTickCount64())) {
            if (!cooldownNotice_) show(State::blocked);
            cooldownNotice_ = true;
            normalSeen_ = false;
            if (mode_ == Mode::checking) { releaseStream(); refresh(); }
            return;
        }
        releaseStream();
        incidentDue_ = GetTickCount64() + incidentLimitMs;
        if (!watch_.coverAll(devices_.get(), target_)) { lost(E_FAIL); return; }
        show(State::pending);
        refresh();
    }

    void idleReached() {
        idleDue_ = 0;
        if (!bound_ || !recovery_.pending()) return;
        Activity a;
        Safety s;
        s.targetVerified = target_.unchanged(devices_.get());
        s.allSessionsKnown = watch_.covered() && watch_.read(a);
        s.playback = a.target || a.other;
        s.capture = a.capture;
        s.studioApp = studioBusy();
        s.paused = runtime_.paused() || runtime_.stopping();
        if (!s.allSessionsKnown || !s.targetVerified || s.paused) { bind(); return; }
        if (!s.safe()) { postpone(a); return; }
        if (!pendingFinal_) {
            beginShared(Mode::confirming);
            return;
        }
        if (WaitForSingleObject(runtime_.notice.sessions.h, 0) == WAIT_OBJECT_0) {
            postpone(a);
            return;
        }
        if (WaitForSingleObject(runtime_.notice.devices.h, 0) == WAIT_OBJECT_0) {
            bind();
            return;
        }
        if (!recovery_.begin(s, pendingFinal_, GetTickCount64())) {
            finishIncident(State::avoided);
            return;
        }
        pendingFinal_ = false;
        incidentDue_ = 0;
        HRESULT hr = stream_.open(target_, true);
        if (FAILED(hr)) { finishIncident(State::failed, hr); return; }
        mode_ = Mode::exclusive;
        show(State::repairing);
    }

    void evaluate(const Result &r) {
        if (r.kind == Reading::pending) return;
        if (r.rate > 0) lastRate_ = r.rate;
        if (!streak_.accept(r.kind)) return;
        bool normal = r.kind == Reading::normal;
        if (normal) recovery_.normal();
        switch (mode_) {
        case Mode::playing:
        case Mode::checking:
            if (!normal) { candidate(); break; }
            cooldownNotice_ = false;
            if (!normalSeen_) { show(State::normal); normalSeen_ = true; }
            if (mode_ == Mode::checking) { releaseStream(); refresh(); }
            break;
        case Mode::confirming:
            if (normal) { finishIncident(State::avoided); break; }
            releaseStream();
            pendingFinal_ = true;
            idleDue_ = GetTickCount64() + 350;
            break;
        case Mode::verifying:
            finishIncident(normal ? State::recovered : State::unverified);
            break;
        default: break;
        }
    }

    void pump() {
        if (!stream_.running()) return;
        Result r;
        HRESULT hr = stream_.advance(r);
        if (FAILED(hr)) { streamError(hr); return; }
        if (mode_ == Mode::exclusive) {
            if (stream_.age() >= 4000) {
                releaseStream();
                if (!target_.unchanged(devices_.get())) { show(State::unverified); bind(); return; }
                beginShared(Mode::verifying);
            }
            return;
        }
        streamDue_ = GetTickCount64() + 2000;
        evaluate(r);
    }

    void streamError(HRESULT hr) {
        if (mode_ == Mode::playing || mode_ == Mode::checking) {
            releaseStream();
            mode_ = Mode::gated;
            show(State::blocked, hr);
        } else finishIncident(State::unverified, hr);
    }

    DWORD timeout() const {
        UINT64 now = GetTickCount64(), next = 0;
        const UINT64 due[] = {rebindDue_, idleDue_, incidentDue_, streamDue_};
        for (auto deadline : due)
            if (deadline && (!next || deadline < next)) next = deadline;
        if (mode_ == Mode::exclusive) return 4;
        if (stream_.running() && mode_ != Mode::playing) {
            UINT64 age = stream_.age();
            UINT64 limit = now + (age < 14000 ? 14000 - age : 0);
            if (!next || limit < next) next = limit;
        }
        return !next ? INFINITE : now >= next ? 0 : DWORD(next - now);
    }

    void deadlines() {
        UINT64 now = GetTickCount64();
        if (rebindDue_ && now >= rebindDue_) { bind(); return; }
        if (incidentDue_ && now >= incidentDue_) { finishIncident(State::avoided); return; }
        if (idleDue_ && now >= idleDue_) { idleReached(); return; }
        if ((streamDue_ && now >= streamDue_) ||
            (stream_.running() && mode_ != Mode::playing && stream_.age() >= 14000))
            streamError(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
    }

public:
    Monitor(Runtime &runtime, Report report) : runtime_(runtime), report_(report), watch_(runtime.notice) {}
    ~Monitor() { unbind(); }

    void run() {
        bind();
        HANDLE handles[] = { runtime_.stop.h, runtime_.change.h, runtime_.notice.devices.h,
            runtime_.notice.sessions.h, stream_.ready.h };
        while (!runtime_.stopping()) {
            DWORD count = stream_.running() && mode_ != Mode::exclusive ? 5 : 4;
            DWORD event = WaitForMultipleObjects(count, handles, FALSE, timeout());
            if (event == WAIT_OBJECT_0 || event == WAIT_FAILED) break;
            if (event == WAIT_OBJECT_0 + 1) {
                if (InterlockedExchange(&runtime_.check, 0) != 0 && !runtime_.paused()) {
                    if (bound_ && mode_ == Mode::idle && !recovery_.pending())
                        beginShared(Mode::checking);
                } else bind();
            } else if (event == WAIT_OBJECT_0 + 2) bind();
            else if (event == WAIT_OBJECT_0 + 3) refresh();
            else if (event == WAIT_OBJECT_0 + 4 ||
                     (event == WAIT_TIMEOUT && mode_ == Mode::exclusive)) pump();
            deadlines();
        }
        unbind();
        show(State::stopped);
    }
};

using Engine = Monitor<>;

}
