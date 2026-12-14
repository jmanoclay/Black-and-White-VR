#pragma once

namespace bw::clock {

// The mod's one clock, in seconds, for the parts that compare each other's times (the hand, the
// menus and in-game text, the eye pass, the mipmaps, the video screen): seconds since the mod was
// loaded, starting from 1000.
// (Each part used to read seconds since the computer started, near 1.2 million after two weeks.
// The game's Direct3D runs the x87 FPU at single precision (24 bits) on the game's thread, and
// where the compiler left a time's sum or difference on the x87 it came out in 1/8 s steps: the
// harness's first timed commands ran in 125 ms clumps. From 1000 on, 24 bits keep a time to a
// millisecond for the first two hours and 4 ms up to 18 hours. The 1000: times the mod starts at
// "long ago" (-10, -1, 0) still read as long ago at the start.)
double now_s();

}  // namespace bw::clock
