#include "decision.hpp"
#include <stdio.h>
#include <stdlib.h>

using namespace ur12;

static int count = 0;
static void check(bool value, int line) {
    ++count;
    if (!value) { printf("failure at line %d\n", line); exit(1); }
}

#define EXPECT(value) check((value), __LINE__)

static void compareMeasurements() {
    const double before[] = {47970, 48010, 47990, 48000, 48040, 47980};
    const double queue[] = {48005, 47980, 48030, 47940, 48020, 48000};
    const double after[] = {44060, 44120, 44100, 44080, 44130, 44090};
    const double drained[] = {44130, 44110, 44095, 44105, 44090, 44120};
    Streak detection, healthy;
    for (int i = 0; i < 6; ++i) {
        Reading a = classify(44100, before[i], queue[i]);
        Reading b = classify(44100, after[i], drained[i]);
        EXPECT(a == Reading::shiftedClock);
        EXPECT(b == Reading::normal);
        EXPECT(detection.accept(a) == (i >= 2));
        EXPECT(healthy.accept(b) == (i >= 2));
    }
    EXPECT(classify(48000, 48000, 48000) == Reading::uncertain);
    EXPECT(classify(44100, 48000, 44100) == Reading::uncertain);
    EXPECT(classify(44100, 44100, 48000) == Reading::uncertain);
    EXPECT(classify(44100, 46000, 45999) == Reading::uncertain);
    EXPECT(classify(44100, 49000, 48005) == Reading::uncertain);
    EXPECT(classify(96000, 48000, 48000) == Reading::uncertain);
    EXPECT(detection.partialShift());
    EXPECT(!detection.accept(Reading::uncertain));
    EXPECT(!detection.partialShift());
    EXPECT(!detection.accept(Reading::shiftedClock));
    EXPECT(!detection.accept(Reading::shiftedClock));
    EXPECT(!detection.accept(Reading::normal));
    EXPECT(!detection.accept(Reading::shiftedClock));
}

static void validateClock() {
    Window w;
    Streak streak;
    for (unsigned j = 0; j <= 600; ++j) {
        auto r = w.push({3840ULL*j, 100000ULL*j+1, 480ULL*j}, 352800);
        if (j == 200 || j == 400 || j == 600) {
            EXPECT(r.kind == Reading::shiftedClock);
            EXPECT(streak.accept(r.kind) == (j == 600));
        } else EXPECT(r.kind == Reading::pending);
    }
    EXPECT(w.push({0,1,10},352800).kind == Reading::uncertain);
    EXPECT(w.push({1,10,100},352800).kind == Reading::pending);
    EXPECT(w.push({1,3000010,100},352800).kind == Reading::uncertain);
    EXPECT(w.push({0,1,1},0).kind == Reading::uncertain);
    EXPECT(w.push({1,0,100},352800).kind == Reading::uncertain);
    EXPECT(w.push({100,100,20},352800).kind == Reading::pending);
    EXPECT(w.push({100,110,19},352800).kind == Reading::uncertain);
    EXPECT(w.push({100,100,1},352800).kind == Reading::pending);
    EXPECT(w.push({99,110,2},352800).kind == Reading::uncertain);
}

static void protectUsers() {
    Safety free{true,true,false,false,false,false};
    for (unsigned mask = 0; mask < 64; ++mask) {
        Safety a{bool(mask&1),bool(mask&2),bool(mask&4),bool(mask&8),bool(mask&16),bool(mask&32)};
        Recovery r;
        EXPECT(!r.begin(a, true, 1));
        EXPECT(r.detect(2));
        EXPECT(!r.begin(a, false, 3));
        EXPECT(r.begin(a, true, 4) == (mask == 3));
    }
    Recovery r;
    EXPECT(r.detect(1));
    EXPECT(!r.detect(2));
    EXPECT(!r.begin(free, true, incidentLimitMs+1));
    r.cancel();
    EXPECT(!r.begin(free, true, incidentLimitMs+10));
    EXPECT(r.detect(100));
    EXPECT(r.begin(free, true, 200));
    EXPECT(r.locked() && !r.pending());
    EXPECT(!r.begin(free, true, 201));
    EXPECT(!r.detect(201+cooldownMs));
    r.normal();
    EXPECT(!r.detect(199+cooldownMs));
    EXPECT(r.detect(200+cooldownMs));
    r.normal();
    EXPECT(!r.pending());
    r.block();
    EXPECT(!r.detect(400+cooldownMs));
}

int main() {
    compareMeasurements();
    validateClock();
    protectUsers();
    printf("%d checks passed\n", count);
}
