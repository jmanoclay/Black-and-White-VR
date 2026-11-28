#include "core/audio_stop.h"

#include <windows.h>
#include <intrin.h>

#include <cstdlib>
#include <cstring>
#include <vector>

#include "core/log.h"
#include "core/paths.h"

namespace bw::audio_stop {
namespace {

using PanRateFn = int(WINAPI*)(void* mixer, int channel, DWORD flags, UINT rate);
using FlushFn = int(WINAPI*)(void* mixer, int channel, DWORD flags);
using SleepFn = void(WINAPI*)(DWORD ms);
PanRateFn o_pan_rate = nullptr;
FlushFn o_flush = nullptr;
SleepFn o_sleep = nullptr;

// The three stops' sleeps in LHaudiodllR.dll (v1.20): the return addresses after their
// `push 14h; call [Sleep]` (relative to the DLL's base). LHSampleStop(LH_AudioBank*, ulong, ulong)
// has two, LHSampleStop(LH_SampleInfo*) one.
constexpr uintptr_t kStopSites[] = {0x12CEB, 0x12DAD, 0x12EA2};
uintptr_t g_sites[3] = {};

bool g_mute = false, g_async = false;  // (BWVR_MUTE; [audio] async_stop)
// After a skipped sleep, the same thread's next SetPanRate(100) and FlushChannel are the stop's
// end: they are put off.
thread_local int t_stopping = 0;  // 1: the sleep was skipped; 2: the pan rate was put off too

struct Pending {
    void* mixer;
    int channel;
    LONGLONG due;
};
CRITICAL_SECTION g_lock;
std::vector<Pending> g_pending;
volatile LONG g_count = 0;
LARGE_INTEGER g_freq;
volatile LONG g_deferred = 0, g_early = 0;

void finish(const Pending& p) {
    o_pan_rate(p.mixer, p.channel, 0, 100);
    o_flush(p.mixer, p.channel, 0);
}

// Before any other call on a channel (or, channel < 0, on all of the mixer's): its stop is finished
// first. (Called from the thunks in front of every QMixer import, with their first two arguments;
// for the few that take no channel, a stop finished a little early is all that can happen.)
void __stdcall complete_for(void* mixer, int channel) {
    if (!g_count) return;
    EnterCriticalSection(&g_lock);
    for (size_t i = 0; i < g_pending.size();) {
        if (g_pending[i].mixer == mixer && (g_pending[i].channel == channel || channel < 0)) {
            finish(g_pending[i]);
            InterlockedIncrement(&g_early);
            g_pending.erase(g_pending.begin() + ptrdiff_t(i));
        } else {
            ++i;
        }
    }
    g_count = LONG(g_pending.size());
    LeaveCriticalSection(&g_lock);
}

// (Debug: the game's calls to the mixer by name, the next g_trace_each of each one: `ui mixer_trace N`, or from the
// start with the environment's BWVR_MIXER_TRACE=N. Listener calls with their vectors.)
constexpr int kMaxNames = 64;
const char* g_names[kMaxNames] = {};
int g_name_count = 0;
volatile LONG g_trace_each = 0;
volatile LONG g_trace_seen[kMaxNames] = {};
int name_index(const char* fn) { return g_name_count < kMaxNames ? (g_names[g_name_count] = fn, g_name_count++) : -1; }
int g_i_play = -1, g_i_volume = -1, g_i_stop = -1, g_i_source = -1, g_i_polar = -1, g_i_pan = -1, g_i_flush = -1;
bool take_trace(int idx) { return idx >= 0 && idx < kMaxNames && InterlockedIncrement(&g_trace_seen[idx]) <= g_trace_each; }
void trace(int idx, void* a1, uintptr_t a2, uintptr_t a3, uintptr_t a4 = 0) {
    if (!take_trace(idx)) return;
    const char* n = g_names[idx] ? g_names[idx] : "?";
    const auto* v = reinterpret_cast<const float*>(a2);
    const auto* w = reinterpret_cast<const float*>(a3);
    if (strstr(n, "Listener") && !IsBadReadPtr(v, 12)) {
        if (strstr(n, "Orientation") && !IsBadReadPtr(w, 12))
            BWLOG("audio: mixer: %s (%p): front (%.2f, %.2f, %.2f) up (%.2f, %.2f, %.2f)", n, a1, v[0], v[1], v[2], w[0], w[1], w[2]);
        else
            BWLOG("audio: mixer: %s (%p): (%.2f, %.2f, %.2f)", n, a1, v[0], v[1], v[2]);
        return;
    }
    BWLOG("audio: mixer: %s (%p, %d, %08lX, %08lX)", n, a1, int(a2), static_cast<unsigned long>(a3), static_cast<unsigned long>(a4));
}
void __stdcall trace_call(int idx, void* a1, uintptr_t a2, uintptr_t a3, uintptr_t a4) {
    complete_for(a1, int(a2));
    if (g_trace_each > 0) trace(idx, a1, a2, a3, a4);
}

void WINAPI sleep_detour(DWORD ms) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (g_async && ms == 20 && (ret == g_sites[0] || ret == g_sites[1] || ret == g_sites[2])) {
        t_stopping = 1;  // (the fade, already started, goes on in the mixer)
        return;
    }
    o_sleep(ms);
}

int WINAPI pan_rate_detour(void* mixer, int channel, DWORD flags, UINT rate) {
    if (g_trace_each > 0) trace(g_i_pan, mixer, uintptr_t(channel), flags, rate);
    if (t_stopping == 1 && rate == 100) {
        t_stopping = 2;
        complete_for(mixer, channel);  // (a stop still pending on it: finished now)
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        EnterCriticalSection(&g_lock);
        g_pending.push_back({mixer, channel, now.QuadPart + g_freq.QuadPart * 25 / 1000});
        g_count = LONG(g_pending.size());
        LeaveCriticalSection(&g_lock);
        InterlockedIncrement(&g_deferred);
        return 0;
    }
    t_stopping = 0;
    complete_for(mixer, channel);
    return o_pan_rate(mixer, channel, flags, rate);
}

int WINAPI flush_detour(void* mixer, int channel, DWORD flags) {
    if (g_trace_each > 0) trace(g_i_flush, mixer, uintptr_t(channel), flags);
    if (t_stopping == 2) {
        t_stopping = 0;
        return 0;  // (done with the pan rate, when it is due)
    }
    t_stopping = 0;
    complete_for(mixer, channel);
    return o_flush(mixer, channel, flags);
}

// (Debug: some of the mixer's calls on a channel logged, the next g_mixer_log of them. Each finishes a stop
// pending on its channel first, as the thunks below do.)
volatile LONG g_mixer_log = 0;
using PlayExFn = int(WINAPI*)(void*, int, DWORD, void*, int, void*);
using ChanIntFn = int(WINAPI*)(void*, int, DWORD, int);
using ChanFn = int(WINAPI*)(void*, int, DWORD);
using ChanPtrFn = int(WINAPI*)(void*, int, DWORD, const float*);
PlayExFn o_play_ex = nullptr;
ChanIntFn o_set_volume_q = nullptr;
ChanFn o_stop_channel = nullptr;
ChanPtrFn o_source_pos = nullptr, o_polar_pos = nullptr;
bool take_log() { return g_mixer_log > 0 && InterlockedDecrement(&g_mixer_log) >= 0; }
// QMixer's output kept running ([audio] keep_output_running, on). QMixer plays through one looping DirectSound
// buffer, stopped after a second with nothing to mix: each pass with nothing mixed adds 100 to an idle count, and at
// 1000 the buffer stops (QMixer.dll 18027A24). The count is reset only by a pass that mixes something, so after a
// silence it stays over the limit; a sound started then starts the buffer, and the same pass stops it again before
// the sound is mixed. Heard as: the menu's ticks and clicks silent on the menu up after loading, the one time the
// game is wholly quiet (the loading music stopped, the world's sounds not yet started), until Continue Game
// (playtest 2026-11-28; in the harness the game's own output measured: nothing at all, ticks at -90 dBFS). The
// engine's own "keep running" switch (its vtable[5], the bit 2 its idle pass checks first) keeps the buffer
// playing, silence when there's nothing to mix: ticks heard there at -20 dBFS.
bool g_keep_output = true, g_keep_tried = false;
void keep_output_running(void* session) {
    if (!g_keep_output || g_keep_tried || !session) return;
    g_keep_tried = true;
    const auto qbase = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"QMixer.dll"));
    const auto* h = static_cast<const char*>(session);
    if (qbase && !IsBadReadPtr(h, 0x160))
        for (int off = 0; off < 0x160; off += 4) {
            const char* o = *reinterpret_cast<const char* const*>(h + off);
            if (!o || IsBadReadPtr(o, 0x60) || *reinterpret_cast<const uintptr_t*>(o) != qbase + 0x37358) continue;
            using KeepFn = void(__thiscall*)(const void*, int);
            (*reinterpret_cast<const KeepFn*>(qbase + 0x37358 + 5 * 4))(o, 1);
            BWLOG("audio: QMixer's output kept running (it stopped itself after a second of silence and lost the next short sound): "
                  "options %08lX", *reinterpret_cast<const unsigned long*>(o + 0x5C));
            return;
        }
    BWLOG("audio: QMixer's engine not found (not the QMixer expected): its output stops itself after a second of silence, as before");
}

void* g_last_mixer = nullptr;
int WINAPI play_ex_detour(void* m, int ch, DWORD flags, void* wave, int loops, void* params) {
    complete_for(m, ch);
    g_last_mixer = m;
    keep_output_running(m);
    if (g_trace_each > 0) trace(g_i_play, m, uintptr_t(ch), flags);
    const int r = o_play_ex(m, ch, flags, wave, loops, params);
    if (take_log()) {
        // (QMIXPLAYPARAMS: dwSize, lpImage, hwndNotify, callback, user, the start, its volume...)
        const DWORD* pp = params && !IsBadReadPtr(params, 0x28) ? static_cast<const DWORD*>(params) : nullptr;
        BWLOG("audio: mixer: play on channel %d, flags %08lX, wave %p, loops %d, params %p (%08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX): %d", ch,
              flags, wave, loops, params, pp ? pp[0] : 0, pp ? pp[1] : 0, pp ? pp[2] : 0, pp ? pp[3] : 0, pp ? pp[4] : 0, pp ? pp[5] : 0,
              pp ? pp[6] : 0, pp ? pp[7] : 0, r);
    }
    return r;
}
int WINAPI set_volume_q_detour(void* m, int ch, DWORD flags, int v) {
    complete_for(m, ch);
    if (g_trace_each > 0) trace(g_i_volume, m, uintptr_t(ch), flags, DWORD(v));
    if (take_log()) BWLOG("audio: mixer: volume %d on channel %d (flags %08lX)", v, ch, flags);
    return o_set_volume_q(m, ch, flags, v);
}
int WINAPI stop_channel_detour(void* m, int ch, DWORD flags) {
    complete_for(m, ch);
    if (g_trace_each > 0) trace(g_i_stop, m, uintptr_t(ch), flags);
    if (take_log()) BWLOG("audio: mixer: channel %d stopped (flags %08lX)", ch, flags);
    return o_stop_channel(m, ch, flags);
}
int WINAPI source_pos_detour(void* m, int ch, DWORD flags, const float* v) {
    complete_for(m, ch);
    if (g_trace_each > 0 && v && !IsBadReadPtr(v, 12) && take_trace(g_i_source))
        BWLOG("audio: mixer: QSWaveMixSetSourcePosition (%p, %d, %08lX): (%.1f, %.1f, %.1f)", m, ch, static_cast<unsigned long>(flags), v[0], v[1], v[2]);
    if (take_log() && v && !IsBadReadPtr(v, 12)) BWLOG("audio: mixer: channel %d placed at (%.1f, %.1f, %.1f) (flags %08lX)", ch, v[0], v[1], v[2], flags);
    return o_source_pos(m, ch, flags, v);
}
int WINAPI polar_pos_detour(void* m, int ch, DWORD flags, const float* v) {
    complete_for(m, ch);
    if (g_trace_each > 0 && v && !IsBadReadPtr(v, 12) && take_trace(g_i_polar))
        BWLOG("audio: mixer: QSWaveMixSetPolarPosition (%p, %d, %08lX): azimuth %.2f, range %.2f, elevation %.2f", m, ch,
              static_cast<unsigned long>(flags), v[0], v[1], v[2]);
    if (take_log() && v && !IsBadReadPtr(v, 12)) BWLOG("audio: mixer: channel %d placed at azimuth %.2f, range %.1f, elevation %.2f (flags %08lX)", ch, v[0], v[1], v[2], flags);
    return o_polar_pos(m, ch, flags, v);
}

// A thunk in front of a QMixer import: trace_call(its index, its first four arguments), which finishes a stop
// pending on the channel first, then the import.
//   push dword [esp+10h] (four times); push idx; call trace_call; jmp dword [slot]; slot: dd original
void* make_thunk(void* original, int idx) {
    static unsigned char* page = nullptr;
    static size_t used = 0;
    if (!page || used + 48 > 4096) {
        page = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        used = 0;
        if (!page) return nullptr;
    }
    unsigned char* t = page + used;
    used += 48;
    unsigned char* slot = t + 32;
    memcpy(slot, &original, 4);
    unsigned char* p = t;
    const unsigned char push_arg[] = {0xFF, 0x74, 0x24, 0x10};
    for (int i = 0; i < 4; ++i) memcpy(p, push_arg, 4), p += 4;
    *p++ = 0x68;
    memcpy(p, &idx, 4), p += 4;
    *p++ = 0xE8;
    const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&trace_call) - reinterpret_cast<uintptr_t>(p + 4));
    memcpy(p, &rel, 4), p += 4;
    *p++ = 0xFF, *p++ = 0x25;
    const uint32_t abs = uint32_t(reinterpret_cast<uintptr_t>(slot));
    memcpy(p, &abs, 4);
    FlushInstructionCache(GetCurrentProcess(), t, 48);
    return t;
}

void write_slot(void** slot, void* value) {
    DWORD old = 0;
    if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
        *slot = value;
        VirtualProtect(slot, sizeof(void*), old, &old);
    }
}

bool patch(HMODULE dll) {
    const auto base = reinterpret_cast<uintptr_t>(dll);
    // (Only this version of the library: the three sleeps where expected, `push 14h; call [..]`.)
    for (int i = 0; i < 3; ++i) {
        const auto* code = reinterpret_cast<const unsigned char*>(base + kStopSites[i] - 8);
        if (IsBadReadPtr(code, 8) || code[0] != 0x6A || code[1] != 0x14 || code[2] != 0xFF || code[3] != 0x15) {
            BWLOG("audio: the audio library isn't the one expected (stop %d): its sound stops are left to wait", i);
            return false;
        }
        g_sites[i] = base + kStopSites[i];
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    int thunks = 0;
    bool sleep_ok = false, pan_ok = false, flush_ok = false;
    for (auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        const char* dll_name = reinterpret_cast<const char*>(base + d->Name);
        const bool qmixer = _stricmp(dll_name, "QMIXER.dll") == 0, kernel = _stricmp(dll_name, "KERNEL32.dll") == 0;
        if (!qmixer && !kernel) continue;
        auto* names = reinterpret_cast<const IMAGE_THUNK_DATA32*>(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        auto** slots = reinterpret_cast<void**>(base + d->FirstThunk);
        for (int i = 0; names[i].u1.AddressOfData; ++i) {
            if (IMAGE_SNAP_BY_ORDINAL32(names[i].u1.Ordinal)) continue;
            const char* fn = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names[i].u1.AddressOfData)->Name;
            if (kernel) {
                if (strcmp(fn, "Sleep") == 0) o_sleep = reinterpret_cast<SleepFn>(slots[i]), write_slot(&slots[i], reinterpret_cast<void*>(&sleep_detour)), sleep_ok = true;
            } else if (strcmp(fn, "QSWaveMixSetPanRate") == 0) {
                g_i_pan = name_index(fn);
                o_pan_rate = reinterpret_cast<PanRateFn>(slots[i]), write_slot(&slots[i], reinterpret_cast<void*>(&pan_rate_detour)), pan_ok = true;
            } else if (strcmp(fn, "QSWaveMixPlayEx") == 0) {
                g_i_play = name_index(fn);
                o_play_ex = reinterpret_cast<PlayExFn>(slots[i]), write_slot(&slots[i], reinterpret_cast<void*>(&play_ex_detour));
            } else if (strcmp(fn, "QSWaveMixSetVolume") == 0) {
                g_i_volume = name_index(fn);
                o_set_volume_q = reinterpret_cast<ChanIntFn>(slots[i]), write_slot(&slots[i], reinterpret_cast<void*>(&set_volume_q_detour));
            } else if (strcmp(fn, "QSWaveMixStopChannel") == 0) {
                g_i_stop = name_index(fn);
                o_stop_channel = reinterpret_cast<ChanFn>(slots[i]), write_slot(&slots[i], reinterpret_cast<void*>(&stop_channel_detour));
            } else if (strcmp(fn, "QSWaveMixSetSourcePosition") == 0) {
                g_i_source = name_index(fn);
                o_source_pos = reinterpret_cast<ChanPtrFn>(slots[i]), write_slot(&slots[i], reinterpret_cast<void*>(&source_pos_detour));
            } else if (strcmp(fn, "QSWaveMixSetPolarPosition") == 0) {
                g_i_polar = name_index(fn);
                o_polar_pos = reinterpret_cast<ChanPtrFn>(slots[i]), write_slot(&slots[i], reinterpret_cast<void*>(&polar_pos_detour));
            } else if (strcmp(fn, "QSWaveMixFlushChannel") == 0) {
                g_i_flush = name_index(fn);
                o_flush = reinterpret_cast<FlushFn>(slots[i]), write_slot(&slots[i], reinterpret_cast<void*>(&flush_detour)), flush_ok = true;
            } else if (void* t = make_thunk(slots[i], name_index(fn))) {
                write_slot(&slots[i], t), ++thunks;
            }
        }
    }
    BWLOG("audio: sound stops without the 20 ms wait (Sleep %d, SetPanRate %d, FlushChannel %d, %d other mixer calls ordered after them)", sleep_ok,
          pan_ok, flush_ok, thunks);
    return sleep_ok && pan_ok && flush_ok;
}

// Test runs only (the environment's BWVR_MUTE=1, set by the harness): the mixer is never opened,
// so the game runs without sound. (With Windows' audio service stalled, every mixer call waited on
// it and the game hung after loading; 2026-10-31.)
void* WINAPI mixer_init_muted(void*) { return nullptr; }
void mute(HMODULE dll) {
    const auto base = reinterpret_cast<uintptr_t>(dll);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        if (_stricmp(reinterpret_cast<const char*>(base + d->Name), "QMIXER.dll") != 0) continue;
        auto* names = reinterpret_cast<const IMAGE_THUNK_DATA32*>(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        auto** slots = reinterpret_cast<void**>(base + d->FirstThunk);
        for (int i = 0; names[i].u1.AddressOfData; ++i)
            if (!IMAGE_SNAP_BY_ORDINAL32(names[i].u1.Ordinal) &&
                strcmp(reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names[i].u1.AddressOfData)->Name, "QSWaveMixInitEx") == 0) {
                write_slot(&slots[i], reinterpret_cast<void*>(&mixer_init_muted));
                BWLOG("audio: BWVR_MUTE: the game's mixer isn't opened (no sound in this test run)");
                return;
            }
    }
}

DWORD WINAPI worker(void*) {
    HMODULE dll = nullptr;
    for (int i = 0; i < 2400 && !(dll = GetModuleHandleW(L"LHaudiodllR.dll")); ++i) Sleep(50);
    if (!dll) {
        BWLOG("audio: the audio library never loaded: its sound stops are left to wait");
        return 0;
    }
    if (g_mute) mute(dll);
    if (!(g_async || g_keep_output) || !patch(dll)) return 0;
    LONG logged = 0;
    LARGE_INTEGER logged_at;
    QueryPerformanceCounter(&logged_at);
    for (;;) {
        Sleep(2);
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (g_count) {
            EnterCriticalSection(&g_lock);
            for (size_t i = 0; i < g_pending.size();) {
                if (g_pending[i].due <= now.QuadPart) {
                    finish(g_pending[i]);
                    g_pending.erase(g_pending.begin() + ptrdiff_t(i));
                } else {
                    ++i;
                }
            }
            g_count = LONG(g_pending.size());
            LeaveCriticalSection(&g_lock);
        }
        if (now.QuadPart - logged_at.QuadPart > g_freq.QuadPart * 60 && g_deferred != logged) {
            logged = g_deferred, logged_at = now;
            BWLOG("audio: %ld sound stops so far without the wait (%ld finished early, the channel used again)", g_deferred, g_early);
        }
    }
}

}  // namespace

void log_mixer_calls(int n) { InterlockedExchange(&g_mixer_log, n); }
void* mixer() { return g_last_mixer; }
void trace_calls(int n) {
    for (volatile LONG& s : g_trace_seen) InterlockedExchange(&s, 0);
    InterlockedExchange(&g_trace_each, n);
}

void install() {
    char env[8] = {};
    g_mute = GetEnvironmentVariableA("BWVR_MUTE", env, sizeof(env)) > 0 && env[0] == '1';
    g_async = paths::ini_int(L"audio", L"async_stop", 1) != 0;
    g_keep_output = paths::ini_int(L"audio", L"keep_output_running", 1) != 0;
    if (GetEnvironmentVariableA("BWVR_MIXER_TRACE", env, sizeof(env)) > 0) g_trace_each = atoi(env);
    if (!g_async) BWLOG("audio: [audio] async_stop=0: the game waits 20 ms for each sound it stops");
    if (!g_keep_output) BWLOG("audio: [audio] keep_output_running=0: QMixer's output stops itself after a second of silence");
    if (!g_async && !g_keep_output && !g_mute) return;
    if (g_mute)  // (as early as possible: before the game opens its mixer)
        if (HMODULE dll = GetModuleHandleW(L"LHaudiodllR.dll")) mute(dll), g_mute = false;
    InitializeCriticalSection(&g_lock);
    QueryPerformanceFrequency(&g_freq);
    if (HANDLE t = CreateThread(nullptr, 0, &worker, nullptr, 0, nullptr)) CloseHandle(t);
}

}  // namespace bw::audio_stop
