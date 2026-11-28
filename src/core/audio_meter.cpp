#include "core/audio_meter.h"

#include <windows.h>

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "core/log.h"

namespace bw::audio_meter {
namespace {

// ActivateAudioInterfaceAsync's answer (process loopback is only reached through it).
class Activated final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HRESULT hr = E_FAIL;
    IAudioClient* client = nullptr;

    ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(InterlockedIncrement(&ref_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG r = InterlockedDecrement(&ref_);
        if (!r) {
            CloseHandle(done);
            delete this;
        }
        return ULONG(r);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IActivateAudioInterfaceCompletionHandler))
            *out = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
        else if (iid == __uuidof(IAgileObject))
            *out = static_cast<IAgileObject*>(this);
        else
            return *out = nullptr, E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override {
        HRESULT got = E_FAIL;
        IUnknown* unk = nullptr;
        hr = op->GetActivateResult(&got, &unk);
        if (SUCCEEDED(hr)) hr = got;
        if (SUCCEEDED(hr) && unk) hr = unk->QueryInterface(__uuidof(IAudioClient), reinterpret_cast<void**>(&client));
        if (unk) unk->Release();
        SetEvent(done);
        return S_OK;
    }

private:
    LONG ref_ = 1;
};

struct Sample {
    LONGLONG t;
    int peak;
};
struct Mark {
    LONGLONG t;
    std::string what;
};
constexpr size_t kRing = 4096;  // (a packet every 10 ms or so: about 40 s)
CRITICAL_SECTION g_lock;
std::vector<Sample> g_ring(kRing, Sample{0, 0});
size_t g_next = 0;
std::vector<Mark> g_marks;
volatile LONG g_state = 0;  // 0 off, 1 starting, 2 running, -1 refused
LARGE_INTEGER g_freq;

LONGLONG now_ticks() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
LONGLONG ms_ticks(int ms) { return g_freq.QuadPart * ms / 1000; }

int peak_between(LONGLONG from, LONGLONG to) {
    int p = 0;
    EnterCriticalSection(&g_lock);
    for (const Sample& s : g_ring)
        if (s.t >= from && s.t < to) p = std::max(p, s.peak);
    LeaveCriticalSection(&g_lock);
    return p;
}

double dbfs(int p) { return p > 0 ? 20.0 * std::log10(double(p) / 32767.0) : -99.0; }

void fail(const char* what, HRESULT hr) {
    BWLOG("audio meter: the game's own output can't be listened to (%s, %08lX)", what, static_cast<unsigned long>(hr));
    InterlockedExchange(&g_state, -1);
}

DWORD WINAPI meter_thread(void*) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return fail("COM", E_FAIL), 0;
    using ActivateFn = HRESULT(WINAPI*)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*,
                                        IActivateAudioInterfaceAsyncOperation**);
    HMODULE mm = LoadLibraryW(L"Mmdevapi.dll");
    const auto activate = mm ? reinterpret_cast<ActivateFn>(GetProcAddress(mm, "ActivateAudioInterfaceAsync")) : nullptr;
    if (!activate) return fail("no ActivateAudioInterfaceAsync", E_NOTIMPL), 0;
    AUDIOCLIENT_ACTIVATION_PARAMS ap{};
    ap.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    ap.ProcessLoopbackParams.TargetProcessId = GetCurrentProcessId();
    ap.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT pv{};
    pv.vt = VT_BLOB;
    pv.blob.cbSize = sizeof(ap);
    pv.blob.pBlobData = reinterpret_cast<BYTE*>(&ap);
    auto* handler = new Activated;
    IActivateAudioInterfaceAsyncOperation* op = nullptr;
    HRESULT hr = activate(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &pv, handler, &op);
    if (SUCCEEDED(hr)) hr = WaitForSingleObject(handler->done, 5000) == WAIT_OBJECT_0 ? handler->hr : HRESULT_FROM_WIN32(WAIT_TIMEOUT);
    IAudioClient* ac = SUCCEEDED(hr) ? handler->client : nullptr;
    if (!ac && handler->client) handler->client->Release();
    handler->client = nullptr;
    if (op) op->Release();
    handler->Release();
    if (!ac) return fail("activation", hr), 0;
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM, fmt.nChannels = 2, fmt.nSamplesPerSec = 48000, fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4, fmt.nAvgBytesPerSec = 48000 * 4;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    IAudioCaptureClient* cap = nullptr;
    hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                        200000, 0, &fmt, nullptr);
    if (SUCCEEDED(hr)) hr = ac->SetEventHandle(ev);
    if (SUCCEEDED(hr)) hr = ac->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&cap));
    if (SUCCEEDED(hr)) hr = ac->Start();
    if (FAILED(hr)) return fail("the capture stream", hr), 0;
    InterlockedExchange(&g_state, 2);
    BWLOG("audio meter: listening to the game's own output (Windows' process loopback, 48 kHz): its peak levels only, nothing recorded");
    for (;;) {
        WaitForSingleObject(ev, 50);
        UINT32 n = 0;
        while (SUCCEEDED(cap->GetNextPacketSize(&n)) && n) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
            int pk = 0;
            if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data) {
                const auto* s = reinterpret_cast<const int16_t*>(data);
                for (UINT32 i = 0; i < frames * 2; ++i) pk = std::max(pk, std::abs(int(s[i])));
            }
            cap->ReleaseBuffer(frames);
            EnterCriticalSection(&g_lock);
            g_ring[g_next] = {now_ticks(), std::min(pk, 32767)};
            g_next = (g_next + 1) % kRing;
            LeaveCriticalSection(&g_lock);
        }
        // Marks whose windows have passed: their peaks, after against before.
        const LONGLONG now = now_ticks();
        std::vector<Mark> due;
        EnterCriticalSection(&g_lock);
        for (size_t i = 0; i < g_marks.size();)
            if (g_marks[i].t + ms_ticks(700) <= now) due.push_back(g_marks[i]), g_marks.erase(g_marks.begin() + ptrdiff_t(i));
            else ++i;
        LeaveCriticalSection(&g_lock);
        for (const Mark& m : due) {
            const int after = peak_between(m.t, m.t + ms_ticks(600)), before = peak_between(m.t - ms_ticks(600), m.t);
            BWLOG("audio meter: %s: the game's output peaked at %d (%.0f dBFS) in the 600 ms after, %d (%.0f dBFS) in the 600 ms before",
                  m.what.c_str(), after, dbfs(after), before, dbfs(before));
        }
    }
}

}  // namespace

bool start() {
    static bool init = false;
    if (!init) {
        init = true;
        InitializeCriticalSection(&g_lock);
        QueryPerformanceFrequency(&g_freq);
    }
    if (InterlockedCompareExchange(&g_state, 1, 0) != 0) return g_state == 2;
    if (HANDLE t = CreateThread(nullptr, 0, &meter_thread, nullptr, 0, nullptr)) CloseHandle(t);
    return true;
}

bool running() { return g_state == 2; }

void mark(const char* what) {
    if (g_state != 2) return;
    EnterCriticalSection(&g_lock);
    if (g_marks.size() < 64) g_marks.push_back({now_ticks(), what ? what : "?"});
    LeaveCriticalSection(&g_lock);
}

int peak(int ms) {
    if (g_state != 2) return -1;
    const LONGLONG now = now_ticks();
    return peak_between(now - ms_ticks(ms), now + 1);
}

}  // namespace bw::audio_meter
