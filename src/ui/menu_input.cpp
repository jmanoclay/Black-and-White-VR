// The game's menus and the laser: what the game makes of each click (the Beta's "menus reliable").
//
// How the game takes a click on a menu (read from the game, v1.20):
//  - The window procedure (GameWindowProc 0x7DBF30) turns WM_LBUTTONDOWN / UP into LHMouse::SetButtons
//    (0x7E4B80; the system's mouse, 0xE85204): the button's level at +0x100 (0xE85304: 1 left, 2 right,
//    0x40 middle), the events since they were last read at +0x14C (0xE85350). The place of a press is
//    where the mouse already is (+0xBC, +0xC0: 0xE852C0 / C4), not the message's.
//  - The mouse's place comes from LHMouse::UpdateCurrentPos (0x7E49A0): real WM_MOUSEMOVEs (their own
//    place), the mouse thread's message 0x8009 every 40 ms (GetCursorPosClient, which the mod answers with
//    the laser's spot), and the mod's own call each frame (hand: push_cursor).
//  - Once a frame GInterface::InterfaceActionProcessFirstGUIFeatures (0x5D2A70) sets MouseCaptured
//    (0xC4CD0C) from the level: any of left, right, middle down. CMouse::ProcessButtons (0x61A150) counts
//    presses since the last frame (LeftClickCount, 0xC4CD04).
//  - The open box's SetupBox::DrawAll (0x408340, thiscall(x, y, button, double click, no input)) is given
//    the mouse's place and MouseCaptured: the control under the place is the hovered one (box +0xBC); the
//    button going down presses the hovered control (box +0x70); going up on the same control is a click
//    (RussClickNoise, the control's Click, the box's callback with action 1); up anywhere else, nothing.
//    A press and release between two frames (LeftClickCount, the level up both times) clicks the hovered one.
//
// Each press and release the game sees on the open box is logged here, with where the mouse was, the
// control under it, and whether it became a click; `ui menu_input` gives the totals, `ui menu_frames N`
// every frame for N frames.
#include <windows.h>

#include <MinHook.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <string>

#include "control/input_inject.h"
#include "control/vr_hand.h"
#include "core/audio_meter.h"
#include "core/audio_stop.h"
#include "core/log.h"
#include "core/mod.h"
#include "core/paths.h"
#include "ui/ui.h"

namespace bw::ui {

namespace {

constexpr uintptr_t kDrawAll = 0x408340;
constexpr uintptr_t kActiveBox = 0xC4CD20, kPrevLeftButton = 0xC4CCCC, kLeftClickCount = 0xC4CD04, kMouseCaptured = 0xC4CD0C;
constexpr uintptr_t kMouseLevel = 0xE85304, kMouseX = 0xE852C0, kMouseY = 0xE852C4;

using DrawAllFn = void(__fastcall*)(void* box, void* edx, int x, int y, int button, int dbl, int no_input);
DrawAllFn o_draw_all = nullptr;

template <class T> T peek(uintptr_t a) { return *reinterpret_cast<const T*>(a); }

// A control's id and words (inline from +0x24), for the log.
std::string describe(const void* ctl) {
    if (!ctl) return "nothing";
    const char* c = static_cast<const char*>(ctl);
    if (IsBadReadPtr(c, 0x64)) return "?";
    char label[40] = {};
    const wchar_t* t = reinterpret_cast<const wchar_t*>(c + 0x24);
    int n = 0;
    for (; n < 39 && t[n] >= 32 && t[n] < 127; ++n) label[n] = char(t[n]);
    char out[64];
    snprintf(out, sizeof(out), "%d '%s'", *reinterpret_cast<const int*>(c + 0x18), label);
    return out;
}

struct Stats {
    unsigned downs = 0, ups = 0, quick = 0, clicks = 0, missed = 0, off_laser = 0, held_other = 0;
} g_stats;
int g_frames_log = 0;     // (ui menu_frames N: every frame of the open box, N of them)
unsigned g_drawn = 0;     // frames in which the open box took its input
bool g_left_only = true;
// The tick as the laser comes onto a button (player, in the known issues since 0.2.4: "menu tick sounds may not play
// when the laser moves over the menu's buttons"). The game's menus tick only on a click (RussClickNoise, from DrawAll's
// click; it plays: harness, 2026-11-27, at full volume on the mixer's channel 1), never on the mouse coming onto a
// button. In VR, a control under the laser that wasn't there the frame before gets the same tick and a light buzz in the
// hand, and a click a firmer buzz. [ui] menu_hover_tick: 1 the tick and the buzz, 2 the buzz alone, 0 neither.
int g_hover_tick = 1;
void* g_hover_was = nullptr;
double g_hover_tick_at = 0, g_box_since = 0;
unsigned g_hover_ticks = 0;

// The game's own tick, without RussClickNoise's count (the click's): GAudio::PlaySoundEffect (0x429DA0, thiscall on
// GGlobal's audio, *0xCD3B20) of sound 0x9F in its bank (+0x3AC), no object, 2D.
void play_tick() {
    char* audio = *reinterpret_cast<char**>(0xCD3B20);
    if (!audio || IsBadReadPtr(audio + 0x3AC, 4)) return;
    audio_meter::mark("the menu's tick");
    using PlayFn = void(__thiscall*)(void*, void*, uint32_t, uint32_t, uint32_t, int, int, void*);
    reinterpret_cast<PlayFn>(0x429DA0)(audio, nullptr, 0x9F, 3, 0, 0, 0, *reinterpret_cast<void**>(audio + 0x3AC));
}

// A control the laser could click: shown, and a button, tab, checkbox, slider, list or text field (not words alone).
bool clickable(const void* ctl) {
    if (!ctl || IsBadReadPtr(ctl, 0x234)) return false;
    if (static_cast<const uint8_t*>(ctl)[0x229]) return false;  // (hidden)
    const char* const* vt = *static_cast<const char* const* const*>(ctl);
    if (!vt || IsBadReadPtr(vt - 1, 4)) return false;
    const char* col = vt[-1];
    const char* td = col && !IsBadReadPtr(col + 0xC, 4) ? *reinterpret_cast<const char* const*>(col + 0xC) : nullptr;
    const char* name = td && !IsBadReadPtr(td + 8, 16) ? td + 8 : "";
    return strstr(name, "Button") || strstr(name, "CheckBox") || strstr(name, "Slider") || strstr(name, "List") || strstr(name, "Edit") ||
           strstr(name, "Picture");
}
void* g_box_was = nullptr;
double g_down_at = 0;
void* g_down_on = nullptr;

double now_s() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) / double(f.QuadPart);
}

void __fastcall draw_all_detour(void* box, void* edx, int x, int y, int button, int dbl, int no_input) {
    void* const active = peek<void*>(kActiveBox);
    if (box != active || no_input) {
        o_draw_all(box, edx, x, y, button, dbl, no_input);
        return;
    }
    if (active != g_box_was) {
        BWLOG("menu: the open box is now %p (was %p)", active, g_box_was);
        g_box_was = active, g_box_since = now_s(), g_hover_was = nullptr;
    }
    const int prev = peek<int>(kPrevLeftButton), count = peek<int>(kLeftClickCount);
    const uint8_t level = peek<uint8_t>(kMouseLevel);
    // The menus answer the left button (the trigger) alone: they take any button held as the mouse held down, and a
    // right button held from before the menu came up (the grip carrying something) swallowed every click of the
    // trigger (harness, 2026-11-27: 1 of 6). (ui menu_left_only 0: as the game.) (A left button let go of after the menu
    // read the buttons, before it runs, also counts as up here: seen a frame sooner, at the same held place.)
    const bool right_only = button && (level & 0x41) == 0;
    if (g_left_only && right_only) button = 0;
    const unsigned noises = click_noises();
    o_draw_all(box, edx, x, y, button, dbl, no_input);
    {   // (counted once a frame: the open box is now and then run twice in one)
        static unsigned frame = ~0u;
        if (mod::frame_number() != frame) frame = mod::frame_number(), ++g_drawn;
    }
    const char* b = static_cast<const char*>(box);
    if (IsBadReadPtr(b + 0x70, 0x50)) return;
    void* const hover = *reinterpret_cast<void* const*>(b + 0xBC);
    void* const pressed = *reinterpret_cast<void* const*>(b + 0x70);
    const bool clicked = click_noises() != noises;
    long lx = 0, ly = 0;
    const bool laser = input::vr_cursor(lx, ly);
    if (clicked && laser && g_hover_tick) hand::menu_tick(0.45f);
    if (hover != g_hover_was) {
        // (Not as the box opens, nor with the button held, nor more often than every 60 ms.)
        if (laser && g_hover_tick && hover && !button && clickable(hover) && now_s() - g_box_since > 0.3 && now_s() - g_hover_tick_at > 0.06) {
            if (g_hover_tick == 1) play_tick();
            hand::menu_tick(0.18f);
            g_hover_tick_at = now_s(), ++g_hover_ticks;
        }
        g_hover_was = hover;
    }
    const bool off = laser && (std::labs(lx - x) > 6 || std::labs(ly - y) > 6);
    char where[96];
    if (laser) snprintf(where, sizeof(where), "(%d, %d), the laser at (%ld, %ld)%s", x, y, lx, ly, off ? " OFF" : "");
    else snprintf(where, sizeof(where), "(%d, %d), no laser", x, y);
    if (g_frames_log > 0) {
        --g_frames_log;
        BWLOG("menu: frame: %s, button %d (was %d, level %02X, presses %d), over %s, pressed %s%s", where, button, prev, level, count,
              describe(hover).c_str(), describe(pressed).c_str(), clicked ? ", CLICK" : "");
    }
    if (button && !prev) {
        ++g_stats.downs;
        if (off) ++g_stats.off_laser;
        g_down_at = now_s(), g_down_on = pressed;
        // (Held by the right or middle button alone, the left one's presses can't go down: MouseCaptured
        // is any of them.)
        // (Let go of already: the release came in after the menu read the buttons, before it ran.)
        const char* why = (level & 0x43) == 0 ? " (let go of already)" : (level & 1) == 0 ? " (another button held)" : "";
        if ((level & 1) == 0 && (level & 0x42)) ++g_stats.held_other;
        BWLOG("menu: down at %s on %s, level %02X%s", where, describe(pressed).c_str(), level, why);
    } else if (!button && prev) {
        ++g_stats.ups;
        if (clicked) ++g_stats.clicks;
        else ++g_stats.missed;
        const std::string outcome = (clicked ? "clicked " : "not a click, pressed on ") + describe(g_down_on);
        BWLOG("menu: up at %s on %s after %.2f s: %s", where, describe(hover).c_str(), now_s() - g_down_at, outcome.c_str());
    } else if (count > 0 && button == prev && !button) {
        ++g_stats.quick;
        if (clicked) ++g_stats.clicks;
        else ++g_stats.missed;
        BWLOG("menu: a press and release in one frame at %s on %s: %s", where, describe(hover).c_str(), clicked ? "clicked" : "not a click");
    }
}

// The menus' tick (RussClickNoise 0x4082F0: GAudio::PlaySoundEffect, sound 0x9F of GGlobal +0x3AC's bank, no
// object, no place) reaches the audio library as LHSamplePlay (LH_AudioSystem*, LH_SamplePlayOptions*), through
// the game's import table at 0x8A979C. Each of the tick's plays is logged with what came back, and the mixer's
// next calls (`ui tick_log 0` turns it off).
constexpr uintptr_t kSamplePlayImport = 0x8A979C;
using SamplePlayFn = void*(__fastcall*)(void* audio, void* edx, void* options);
SamplePlayFn o_sample_play = nullptr;
int g_tick_log = 20;  // (the first 20 ticks; ui tick_log N for more)
int g_sound_log = 0;  // (ui sound_log N: the next N sounds played, whatever they are)
void* __fastcall sample_play_detour(void* audio, void* edx, void* options) {
    const uint32_t* o = options && !IsBadReadPtr(options, 0x60) ? static_cast<const uint32_t*>(options) : nullptr;
    const bool tick = o && o[0x24 / 4] == 0x9F;
    const bool log = (tick && g_tick_log > 0) || g_sound_log > 0;
    if (log) {
        if (tick) --g_tick_log;
        else --g_sound_log;
        audio_stop::log_mixer_calls(6);
    }
    void* r = o_sample_play(audio, edx, options);
    if (log && o)
        BWLOG("menu: %s (sound %u of bank %08X) played: %p; options %08X %08X %08X %08X %08X | %08X %08X %08X %08X | %08X %08X %08X %08X %08X %08X",
              tick ? "the tick" : "a sound", o[0x24 / 4], o[1], r, o[0], o[1], o[2], o[3], o[4], o[5], o[6], o[7], o[8], o[0x10], o[0x11], o[0x12], o[0x13],
              o[0x14], o[0x15]);
    return r;
}

}  // namespace

bool menu_open() { return peek<void*>(kActiveBox) != nullptr; }
unsigned menu_frames_drawn() { return g_drawn; }

bool menu_input_install() {
    g_hover_tick = paths::ini_int(L"ui", L"menu_hover_tick", 1);
    {
        void** slot = reinterpret_cast<void**>(kSamplePlayImport);
        DWORD old = 0;
        if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
            o_sample_play = reinterpret_cast<SamplePlayFn>(*slot);
            *slot = reinterpret_cast<void*>(&sample_play_detour);
            VirtualProtect(slot, sizeof(void*), old, &old);
        }
    }
    if (MH_CreateHook(reinterpret_cast<void*>(kDrawAll), reinterpret_cast<void*>(&draw_all_detour), reinterpret_cast<void**>(&o_draw_all)) != MH_OK) {
        BWLOG("ui: could not hook SetupBox::DrawAll (the menus' clicks aren't logged)");
        return false;
    }
    return true;
}

bool menu_input_command(const std::string& what, std::istringstream& in) {
    if (what == "menu_frames") {
        in >> g_frames_log;
    } else if (what == "menu_left_only") {
        in >> g_left_only;
    } else if (what == "menu_hover_tick") {
        in >> g_hover_tick;
    } else if (what == "hover_ticks") {
        BWLOG("menu: %u ticks as the laser came onto a button", g_hover_ticks);
    } else if (what == "tick_log") {
        in >> g_tick_log;
    } else if (what == "sound_log") {
        in >> g_sound_log;
    } else if (what == "menu_input") {
        long lx = 0, ly = 0;
        const bool laser = input::vr_cursor(lx, ly);
        BWLOG("menu: input: %u down, %u up, %u in one frame; %u clicks, %u not; %u pressed off the laser, %u held by another button; "
              "the open box %p, the mouse at (%d, %d), level %02X, MouseCaptured %d, the laser %s (%ld, %ld)",
              g_stats.downs, g_stats.ups, g_stats.quick, g_stats.clicks, g_stats.missed, g_stats.off_laser, g_stats.held_other,
              peek<void*>(kActiveBox), peek<int>(kMouseX), peek<int>(kMouseY), peek<uint8_t>(kMouseLevel), peek<int>(kMouseCaptured),
              laser ? "on" : "off", lx, ly);
    } else if (what == "menu_input_reset") {
        g_stats = {};
    } else if (what == "audio_meter") {  // (test runs: the game's own output's loudness; see core/audio_meter.h)
        int on = 1;
        in >> on;
        if (on) audio_meter::start();
    } else if (what == "audio_peak") {
        int ms = 500;
        in >> ms;
        BWLOG("audio meter: the game's output peaked at %d in the last %d ms", audio_meter::peak(ms), ms);
    } else if (what == "mixer_trace") {
        int n = 0;
        in >> n;
        audio_stop::trace_calls(n);
    } else if (what == "play_tick") {  // (the hover tick, now)
        play_tick();
    } else if (what == "qmixer_probe" || what == "qmixer_keep") {
        // (Debug: QMixer's engine (the class with its vtable at +0x37358) among the session's objects, its idle
        // counter and options; qmixer_keep N: its vtable[5](N), keep the output running.)
        const auto* h = static_cast<const char*>(audio_stop::mixer());
        const auto qbase = reinterpret_cast<uintptr_t>(GetModuleHandleA("QMixer.dll"));
        if (!h || !qbase || IsBadReadPtr(h, 0x160)) {
            BWLOG("audio: qmixer: no session yet");
            return true;
        }
        for (int off = 0; off < 0x160; off += 4) {
            const char* o = *reinterpret_cast<const char* const*>(h + off);
            if (!o || IsBadReadPtr(o, 0xC4)) continue;
            const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(o);
            if (vt != qbase + 0x37358) continue;
            BWLOG("audio: qmixer: engine at session +%03X (%p): options %08lX, idle %ld of %ld (+%ld a pass), running %d", off, static_cast<const void*>(o),
                  *reinterpret_cast<const unsigned long*>(o + 0x5C), *reinterpret_cast<const long*>(o + 0x6C), *reinterpret_cast<const long*>(o + 0x64),
                  *reinterpret_cast<const long*>(o + 0x88), int(static_cast<const uint8_t*>(static_cast<const void*>(o))[5]));
            if (what == "qmixer_keep") {
                int on = 1;
                in >> on;
                using KeepFn = void(__thiscall*)(const void*, int);
                (*reinterpret_cast<KeepFn const*>(vt + 5 * 4))(o, on);
                BWLOG("audio: qmixer: keep running %d: options now %08lX", on, *reinterpret_cast<const unsigned long*>(o + 0x5C));
            }
        }
    } else {
        return false;
    }
    return true;
}

}  // namespace bw::ui
