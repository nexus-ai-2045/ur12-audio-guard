#include "audio.hpp"
#include <stdio.h>

int main(int argc, char **argv) {
    using namespace ur12;
    int seconds = argc > 1 ? atoi(argv[1]) : 8;
    if (seconds < 1 || seconds > 90) return 10;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 11;
    int status = 0;
    {
        Com<IMMDeviceEnumerator> devices;
        Target target;
        Stream output;
        if (FAILED(enumerator(devices)) || !target.load(devices.get())) {
            printf("target not matched, channels=%u, rate=%lu\n", target.format.Format.nChannels, target.format.Format.nSamplesPerSec);
            return 12;
        }
        HRESULT hr = output.open(target, false);
        if (FAILED(hr)) { printf("shared open = %08lx\n", hr); return 13; }
        unsigned windows = 0;
        while (output.age() < unsigned(seconds) * 1000) {
            if (WaitForSingleObject(output.ready.h, 2000) != WAIT_OBJECT_0) { status = 14; break; }
            Result r;
            if (FAILED(output.advance(r))) { status = 15; break; }
            if (r.kind != Reading::pending) {
                printf("silent measurement %u: position %.2f, consumed %.2f\n", ++windows, r.rate, r.consumedRate);
                fflush(stdout);
                if (r.kind != Reading::normal) status = 16;
            }
        }
        if (seconds >= 7 && windows < 3) status = 17;
    }
    CoUninitialize();
    return status;
}
