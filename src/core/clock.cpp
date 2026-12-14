#include "core/clock.h"

#include <windows.h>

namespace bw::clock {

namespace {

LONGLONG counter() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
double ticks_per_second() {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return double(f.QuadPart);
}

// (Set as the DLL loads, before any of the mod's threads run.)
const LONGLONG g_start = counter();
const double g_per_second = ticks_per_second();

}  // namespace

double now_s() {
    // (The ticks since the start, an exact integer, before anything becomes floating point.)
    return 1000.0 + double(counter() - g_start) / g_per_second;
}

}  // namespace bw::clock
