// Test runs only (BWVR_MIXER_TRACE set): the game's DirectSound calls logged. QMixer, the game's mixer, plays
// through DirectSound (the game hands its DirectSound object to Bink for the videos' sound), and its calls into it
// aren't seen by the mixer's own trace (audio_stop.cpp). Logged: the cooperative level, each buffer made (its
// flags: primary, global focus), and each buffer's play, stop, volume, format and restore, and its status when it
// changes (lost, playing).
#include <windows.h>
#include <intrin.h>

#include <mmreg.h>
#include <dsound.h>

#include <MinHook.h>

#include <map>

#include "core/log.h"

namespace bw::audio_meter {
namespace {

int g_logged = 0;
bool take() { return g_logged++ < 400; }
CRITICAL_SECTION g_lock;

// IDirectSound
using CreateBufferFn = HRESULT(WINAPI*)(IDirectSound*, LPCDSBUFFERDESC, LPDIRECTSOUNDBUFFER*, LPUNKNOWN);
using CoopFn = HRESULT(WINAPI*)(IDirectSound*, HWND, DWORD);
CreateBufferFn o_create_buffer = nullptr;
CoopFn o_coop = nullptr;
// IDirectSoundBuffer, per kind (0 secondary, 1 primary: different classes inside DirectSound)
using PlayFn = HRESULT(WINAPI*)(IDirectSoundBuffer*, DWORD, DWORD, DWORD);
using StopFn = HRESULT(WINAPI*)(IDirectSoundBuffer*);
using LongFn = HRESULT(WINAPI*)(IDirectSoundBuffer*, LONG);
using FormatFn = HRESULT(WINAPI*)(IDirectSoundBuffer*, LPCWAVEFORMATEX);
using StatusFn = HRESULT(WINAPI*)(IDirectSoundBuffer*, LPDWORD);
PlayFn o_play[2] = {};
StopFn o_stop[2] = {}, o_restore[2] = {};
LongFn o_volume[2] = {};
FormatFn o_format[2] = {};
StatusFn o_status[2] = {};
bool g_hooked[2] = {};
std::map<void*, DWORD> g_status;

template <int K>
HRESULT WINAPI play_detour(IDirectSoundBuffer* b, DWORD r1, DWORD prio, DWORD flags) {
    const HRESULT hr = o_play[K](b, r1, prio, flags);
    if (take()) BWLOG("audio: ds: %s buffer %p Play (flags %08lX): %08lX", K ? "primary" : "the", static_cast<void*>(b), flags, static_cast<unsigned long>(hr));
    return hr;
}
template <int K>
HRESULT WINAPI stop_detour(IDirectSoundBuffer* b) {
    const HRESULT hr = o_stop[K](b);
    if (take()) BWLOG("audio: ds: %s buffer %p Stop: %08lX (from %p)", K ? "primary" : "the", static_cast<void*>(b), static_cast<unsigned long>(hr), _ReturnAddress());
    return hr;
}
template <int K>
HRESULT WINAPI restore_detour(IDirectSoundBuffer* b) {
    const HRESULT hr = o_restore[K](b);
    if (take()) BWLOG("audio: ds: %s buffer %p Restore: %08lX", K ? "primary" : "the", static_cast<void*>(b), static_cast<unsigned long>(hr));
    return hr;
}
template <int K>
HRESULT WINAPI volume_detour(IDirectSoundBuffer* b, LONG v) {
    const HRESULT hr = o_volume[K](b, v);
    if (take()) BWLOG("audio: ds: %s buffer %p SetVolume %ld: %08lX (from %p)", K ? "primary" : "the", static_cast<void*>(b), v, static_cast<unsigned long>(hr), _ReturnAddress());
    return hr;
}
template <int K>
HRESULT WINAPI format_detour(IDirectSoundBuffer* b, LPCWAVEFORMATEX f) {
    const HRESULT hr = o_format[K](b, f);
    if (take()) BWLOG("audio: ds: %s buffer %p SetFormat %lu Hz, %u channels, %u bits: %08lX", K ? "primary" : "the", static_cast<void*>(b),
                      f ? static_cast<unsigned long>(f->nSamplesPerSec) : 0ul, f ? f->nChannels : 0, f ? f->wBitsPerSample : 0, static_cast<unsigned long>(hr));
    return hr;
}
template <int K>
HRESULT WINAPI status_detour(IDirectSoundBuffer* b, LPDWORD s) {
    const HRESULT hr = o_status[K](b, s);
    if (s) {
        EnterCriticalSection(&g_lock);
        auto it = g_status.find(b);
        const bool changed = it == g_status.end() || it->second != *s || FAILED(hr);
        g_status[b] = *s;
        LeaveCriticalSection(&g_lock);
        if (changed && take())
            BWLOG("audio: ds: %s buffer %p status %08lX (playing %d, looping %d, lost %d): %08lX", K ? "primary" : "the", static_cast<void*>(b),
                  *s, int(*s & DSBSTATUS_PLAYING), int((*s & DSBSTATUS_LOOPING) != 0), int((*s & DSBSTATUS_BUFFERLOST) != 0), static_cast<unsigned long>(hr));
    }
    return hr;
}

template <int K>
void hook_buffer(IDirectSoundBuffer* b) {
    if (g_hooked[K] || !b) return;
    g_hooked[K] = true;
    void** vt = *reinterpret_cast<void***>(b);
    const auto h = [&](int i, void* detour, void** orig) {
        if (MH_CreateHook(vt[i], detour, orig) == MH_OK) MH_EnableHook(vt[i]);
    };
    h(9, reinterpret_cast<void*>(&status_detour<K>), reinterpret_cast<void**>(&o_status[K]));
    h(12, reinterpret_cast<void*>(&play_detour<K>), reinterpret_cast<void**>(&o_play[K]));
    h(14, reinterpret_cast<void*>(&format_detour<K>), reinterpret_cast<void**>(&o_format[K]));
    h(15, reinterpret_cast<void*>(&volume_detour<K>), reinterpret_cast<void**>(&o_volume[K]));
    h(18, reinterpret_cast<void*>(&stop_detour<K>), reinterpret_cast<void**>(&o_stop[K]));
    h(20, reinterpret_cast<void*>(&restore_detour<K>), reinterpret_cast<void**>(&o_restore[K]));
    BWLOG("audio: ds: the %s buffers' calls hooked", K ? "primary" : "secondary");
}

HRESULT WINAPI create_buffer_detour(IDirectSound* ds, LPCDSBUFFERDESC d, LPDIRECTSOUNDBUFFER* out, LPUNKNOWN u) {
    const HRESULT hr = o_create_buffer(ds, d, out, u);
    const DWORD flags = d ? d->dwFlags : 0;
    if (take())
        BWLOG("audio: ds: %p CreateSoundBuffer flags %08lX (primary %d, global focus %d, sticky %d), %lu bytes: %08lX -> %p (from %p)",
              static_cast<void*>(ds), flags, int((flags & DSBCAPS_PRIMARYBUFFER) != 0), int((flags & DSBCAPS_GLOBALFOCUS) != 0),
              int((flags & DSBCAPS_STICKYFOCUS) != 0), d ? static_cast<unsigned long>(d->dwBufferBytes) : 0ul, static_cast<unsigned long>(hr),
              out ? static_cast<void*>(*out) : nullptr, _ReturnAddress());
    if (SUCCEEDED(hr) && out && *out) {
        if (flags & DSBCAPS_PRIMARYBUFFER) hook_buffer<1>(*out);
        else hook_buffer<0>(*out);
    }
    return hr;
}
HRESULT WINAPI coop_detour(IDirectSound* ds, HWND w, DWORD level) {
    const HRESULT hr = o_coop(ds, w, level);
    char cls[64] = {};
    if (w) GetClassNameA(w, cls, sizeof(cls));
    if (take())
        BWLOG("audio: ds: %p SetCooperativeLevel window %p ('%s') level %lu: %08lX (from %p)", static_cast<void*>(ds), static_cast<void*>(w), cls,
              static_cast<unsigned long>(level), static_cast<unsigned long>(hr), _ReturnAddress());
    return hr;
}

using DSCreateFn = HRESULT(WINAPI*)(LPCGUID, LPDIRECTSOUND*, LPUNKNOWN);
DSCreateFn o_ds_create = nullptr;
void hook_ds(IDirectSound* ds) {
    static bool hooked = false;
    if (ds && !hooked) {
        hooked = true;
        void** vt = *reinterpret_cast<void***>(ds);
        if (MH_CreateHook(vt[3], reinterpret_cast<void*>(&create_buffer_detour), reinterpret_cast<void**>(&o_create_buffer)) == MH_OK) MH_EnableHook(vt[3]);
        if (MH_CreateHook(vt[6], reinterpret_cast<void*>(&coop_detour), reinterpret_cast<void**>(&o_coop)) == MH_OK) MH_EnableHook(vt[6]);
    }
}
HRESULT WINAPI ds_create_detour(LPCGUID g, LPDIRECTSOUND* out, LPUNKNOWN u) {
    const HRESULT hr = o_ds_create(g, out, u);
    BWLOG("audio: ds: DirectSoundCreate: %08lX -> %p (from %p)", static_cast<unsigned long>(hr), out ? static_cast<void*>(*out) : nullptr, _ReturnAddress());
    if (SUCCEEDED(hr) && out) hook_ds(*out);
    return hr;
}
// (QMixer makes its DirectSound through COM.)
using CoCreateFn = HRESULT(WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
CoCreateFn o_cocreate = nullptr;
HRESULT WINAPI cocreate_detour(REFCLSID c, LPUNKNOWN u, DWORD ctx, REFIID iid, LPVOID* out) {
    const HRESULT hr = o_cocreate(c, u, ctx, iid, out);
    if (IsEqualCLSID(c, CLSID_DirectSound) || IsEqualCLSID(c, CLSID_DirectSound8)) {
        BWLOG("audio: ds: CoCreateInstance(DirectSound): %08lX -> %p (from %p)", static_cast<unsigned long>(hr), out ? *out : nullptr, _ReturnAddress());
        if (SUCCEEDED(hr) && out && (IsEqualIID(iid, IID_IDirectSound) || IsEqualIID(iid, IID_IDirectSound8))) hook_ds(static_cast<IDirectSound*>(*out));
    }
    return hr;
}

DSCreateFn o_ds_create8 = nullptr;
HRESULT WINAPI ds_create8_detour(LPCGUID g, LPDIRECTSOUND* out, LPUNKNOWN u) {
    BWLOG("audio: ds: DirectSoundCreate8 (from %p)", _ReturnAddress());
    const DSCreateFn keep = o_ds_create;
    o_ds_create = o_ds_create8;
    const HRESULT hr = ds_create_detour(g, out, u);
    o_ds_create = keep;
    return hr;
}

}  // namespace

// (From mod::install, before the hooks are enabled.)
void install_ds_trace() {
    char env[8] = {};
    if (GetEnvironmentVariableA("BWVR_MIXER_TRACE", env, sizeof(env)) == 0) return;
    InitializeCriticalSection(&g_lock);
    LoadLibraryW(L"dsound.dll");
    if (MH_CreateHookApi(L"dsound.dll", "DirectSoundCreate", reinterpret_cast<void*>(&ds_create_detour), reinterpret_cast<void**>(&o_ds_create)) == MH_OK)
        BWLOG("audio: ds: BWVR_MIXER_TRACE: DirectSound's calls logged");
    MH_CreateHookApi(L"dsound.dll", "DirectSoundCreate8", reinterpret_cast<void*>(&ds_create8_detour), reinterpret_cast<void**>(&o_ds_create8));
    LoadLibraryW(L"ole32.dll");
    if (MH_CreateHookApi(L"ole32.dll", "CoCreateInstance", reinterpret_cast<void*>(&cocreate_detour), reinterpret_cast<void**>(&o_cocreate)) != MH_OK)
        BWLOG("audio: ds: CoCreateInstance not hooked");
}

}  // namespace bw::audio_meter
