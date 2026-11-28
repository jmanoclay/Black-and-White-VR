#pragma once

// Test runs only: how loud the game's own sound output is, for the harness to tell a sound that was
// heard from one that was asked for and stayed silent (the mixer's calls alone can't tell: playtest
// 2026-11-28, the menu's tick played at full volume to the mixer and nobody heard it).
//
// Off until asked for (`ui audio_meter 1`). Then Windows' process loopback hands the mod what this
// process (the game) sends to the output device, nothing from any other program, and only its peak
// levels are kept, for the last 10 seconds: nothing is recorded or saved.
namespace bw::audio_meter {

// Starts listening (once; logs whether it could). False if Windows refused.
bool start();
bool running();
// A sound was asked for now: 300 ms later the peak of the game's output in the 300 ms after it and in
// the 300 ms before is logged ("audio meter: <what>: ...").
void mark(const char* what);
// The peak of the game's output over the last `ms` milliseconds (0 to 32767), or -1 when not running.
int peak(int ms);
// Test runs (BWVR_MIXER_TRACE set): the game's DirectSound calls logged (audio_ds_trace.cpp). From mod::install.
void install_ds_trace();

}  // namespace bw::audio_meter
