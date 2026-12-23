#include "engine.hpp"
#include <stdio.h>
#include <stdlib.h>

using namespace ur12;

enum class Case { restore, clears, restart, recording, remains, reject, interrupts, unknown, studio, pause };
static Case scenario;
static Runtime runtime;
static volatile LONG playing, recording, attempts, stopped, streams, safe, studio, active, elapsed;
static HANDLE observed[32];

static void expect(bool outcome, int line) {
    if (!outcome) {
        printf("failed: scenario=%d line=%d attempts=%ld\n", int(scenario), line, attempts);
        fflush(stdout);
        ExitProcess(1);
    }
}
#define EXPECT(value) expect((value), __LINE__)

class PlaybackModel {
    bool exclusive_ = false, started_ = false;
    uint64_t begin_ = 0;
    unsigned progress_ = 0;
public:
    Signal ready;
    bool running() const { return started_; }
    uint64_t age() const { return GetTickCount64() - begin_; }
    void stop() {
        if (started_ && exclusive_) {
            InterlockedExchange(&elapsed, LONG(age()));
            InterlockedExchange(&active, 0);
            InterlockedIncrement(&stopped);
        }
        started_ = false;
        ResetEvent(ready.h);
    }
    HRESULT open(const Target &, bool exclusive) {
        stop();
        begin_ = GetTickCount64();
        exclusive_ = exclusive;
        progress_ = 0;
        if (exclusive) {
            EXPECT(!playing && !recording && !studio && safe && !runtime.paused());
            InterlockedIncrement(&attempts);
            if (scenario == Case::reject) return AUDCLNT_E_DEVICE_IN_USE;
            InterlockedExchange(&active, 1);
        } else {
            InterlockedIncrement(&streams);
            ready.set();
        }
        started_ = true;
        return S_OK;
    }
    HRESULT advance(Result &r) {
        EXPECT(started_);
        if (exclusive_) return S_OK;
        bool healthy = (streams == 2 && scenario == Case::clears) ||
                       (streams >= 3 && scenario != Case::remains);
        double rate = healthy ? 44100.0 : 48000.0;
        r = {classify(44100,rate,rate),rate,rate};
        ++progress_;
        if (progress_ < 3 || (progress_ == 3 && streams == 1)) ready.set();
        return S_OK;
    }
};

class ActivityModel {
    bool covered_ = false;
public:
    explicit ActivityModel(Notifications &) {}
    bool bind(const Target &) { covered_ = false; return true; }
    void clear() { covered_ = false; }
    bool covered() const { return covered_; }
    bool coverAll(IMMDeviceEnumerator *, const Target &) { covered_ = true; return true; }
    bool read(Activity &a) {
        a = {bool(playing), false, bool(recording)};
        if (covered_ && !safe) return false;
        return true;
    }
};

static bool studioBusy() { return studio != 0; }
static void report(State state, double, HRESULT) { SetEvent(observed[int(state)]); }
static bool saw(State state, DWORD ms = 2000) {
    return WaitForSingleObject(observed[int(state)],ms) == WAIT_OBJECT_0;
}
static DWORD WINAPI runMonitor(void *) {
    EXPECT(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    {
        Monitor<PlaybackModel,ActivityModel,studioBusy> monitor(runtime,report);
        monitor.run();
    }
    CoUninitialize();
    return 0;
}

static void run(Case which) {
    scenario = which;
    for (auto e : observed) ResetEvent(e);
    ResetEvent(runtime.stop.h);
    ResetEvent(runtime.change.h);
    ResetEvent(runtime.notice.devices.h);
    ResetEvent(runtime.notice.sessions.h);
    runtime.pause = 0;
    playing = safe = 1;
    recording = attempts = stopped = streams = studio = active = elapsed = 0;
    HANDLE thread = CreateThread(nullptr,0,runMonitor,nullptr,0,nullptr);
    EXPECT(thread);
    EXPECT(saw(State::pending));
    EXPECT(!attempts);
    if (which == Case::recording) InterlockedExchange(&recording,1);
    if (which == Case::studio) InterlockedExchange(&studio,1);
    if (which == Case::unknown) InterlockedExchange(&safe,0);
    InterlockedExchange(&playing,0);
    runtime.notice.sessions.set();
    if (which == Case::unknown) {
        EXPECT(saw(State::failed));
        EXPECT(!attempts);
    } else if (which == Case::studio || which == Case::recording) {
        EXPECT(!saw(State::confirming,3800));
        EXPECT(!attempts);
    } else {
        EXPECT(saw(State::quiet));
        if (which == Case::pause) {
            InterlockedExchange(&runtime.pause,1);
            runtime.change.set();
            EXPECT(saw(State::paused));
            EXPECT(!attempts);
        } else {
            EXPECT(saw(State::confirming,5000));
            if (which == Case::restart) {
                InterlockedExchange(&playing,1);
                runtime.notice.sessions.set();
                EXPECT(!saw(State::repairing,750));
                EXPECT(!attempts);
            } else if (which == Case::clears) {
                EXPECT(saw(State::avoided));
                EXPECT(!attempts);
            } else if (which == Case::reject) {
                EXPECT(saw(State::failed));
                EXPECT(attempts==1 && !active);
            } else {
                EXPECT(saw(State::repairing));
                EXPECT(attempts == 1);
                if (which == Case::interrupts) {
                    InterlockedExchange(&recording,1);
                    runtime.notice.sessions.set();
                    EXPECT(saw(State::interrupted));
                    EXPECT(!active && elapsed < 3000);
                } else {
                    EXPECT(saw(State::verifying,6000));
                    EXPECT(!active && stopped==1 && elapsed>=4000 && elapsed<5000);
                    EXPECT(saw(which == Case::restore ? State::recovered : State::unverified));
                    EXPECT(attempts==1);
                }
            }
        }
    }
    runtime.stop.set();
    EXPECT(WaitForSingleObject(thread,3000)==WAIT_OBJECT_0);
    CloseHandle(thread);
    EXPECT(!active);
    printf("case=%d attempts=%ld exclusive_ms=%ld streams=%ld passed\n",int(which),attempts,elapsed,streams);
    fflush(stdout);
}

int main() {
    for (auto &e : observed) { e=CreateEventW(nullptr,TRUE,FALSE,nullptr); EXPECT(e); }
    for (int i=0;i<=int(Case::pause);++i) run(Case(i));
    for (auto e : observed) CloseHandle(e);
    return 0;
}
