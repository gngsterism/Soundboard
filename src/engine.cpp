#include "engine.h"
#include <audioclient.h>
#include <avrt.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
using Microsoft::WRL::ComPtr;

namespace {
struct ComInit {
    ComInit() { CoInitializeEx(nullptr, COINIT_MULTITHREADED); }
    ~ComInit() { CoUninitialize(); }
};
struct Shared {
    SRWLOCK& l;
    explicit Shared(SRWLOCK& x) : l(x) { AcquireSRWLockShared(&l); }
    ~Shared() { ReleaseSRWLockShared(&l); }
};
struct Exclusive {
    SRWLOCK& l;
    explicit Exclusive(SRWLOCK& x) : l(x) { AcquireSRWLockExclusive(&l); }
    ~Exclusive() { ReleaseSRWLockExclusive(&l); }
};

WAVEFORMATEX floatFormat(WORD channels) {
    WAVEFORMATEX f{};
    f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    f.nChannels = channels;
    f.nSamplesPerSec = RATE;
    f.wBitsPerSample = 32;
    f.nBlockAlign = channels * 4;
    f.nAvgBytesPerSec = RATE * f.nBlockAlign;
    return f;
}

bool describe(IMMDevice* dev, Device& d) {
    LPWSTR id = nullptr;
    if (FAILED(dev->GetId(&id))) return false;
    d.id = id;
    CoTaskMemFree(id);
    ComPtr<IPropertyStore> props;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) &&
        SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
        d.name = v.pwszVal;
    PropVariantClear(&v);
    return true;
}

// Opens an event-driven shared stream. Windows converts to the device's own format.
ComPtr<IAudioClient> openClient(const std::wstring& id, WORD channels, HANDLE ev) {
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> dev;
    ComPtr<IAudioClient> c;
    WAVEFORMATEX f = floatFormat(channels);
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
        FAILED(en->GetDevice(id.c_str(), &dev)) ||
        FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &c)) ||
        FAILED(c->Initialize(AUDCLNT_SHAREMODE_SHARED,
                             AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                 AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                             300000, 0, &f, nullptr)) ||
        FAILED(c->SetEventHandle(ev)))
        return nullptr;
    return c;
}

ComPtr<IMFSourceReader> openReader(const std::wstring& path) {
    ComPtr<IMFSourceReader> r;
    ComPtr<IMFMediaType> t;
    const DWORD a = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &r))) return nullptr;
    r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (FAILED(r->SetStreamSelection(a, TRUE)) || FAILED(MFCreateMediaType(&t))) return nullptr;
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 32);
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, RATE);
    t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 8);
    t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, RATE * 8);
    if (FAILED(r->SetCurrentMediaType(a, nullptr, t.Get()))) return nullptr;
    return r;
}

double readerSeconds(IMFSourceReader* r) {
    PROPVARIANT v;
    PropVariantInit(&v);
    double s = 0;
    if (SUCCEEDED(r->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &v)))
        s = v.uhVal.QuadPart / 1e7;
    PropVariantClear(&v);
    return s;
}

float limit(float x) {                       // transparent below 0.9, never reaches 1
    float a = std::fabs(x);
    return a <= 0.9f ? x : std::copysign(0.9f + 0.1f * std::tanh((a - 0.9f) * 10), x);
}

void raise(std::atomic<float>& p, float v) {
    if (v > p.load(std::memory_order_relaxed)) p.store(v, std::memory_order_relaxed);
}
}  // namespace

struct Notifier : IMMNotificationClient {
    Engine* e;
    explicit Notifier(Engine* x) : e(x) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }      // owned by Engine
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID i, void** p) override {
        if (i == __uuidof(IUnknown) || i == __uuidof(IMMNotificationClient)) { *p = this; return S_OK; }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT changed() {
        e->deviceGen++;
        for (HANDLE h : e->wake) SetEvent(h);
        e->post(Engine::DevicesChanged);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return changed(); }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return changed(); }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return changed(); }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR) override { return changed(); }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
};

void Engine::post(Event e, int clip) { if (hwnd) PostMessageW(hwnd, WM_ENGINE, e, clip); }

// ---- devices ---------------------------------------------------------------

bool Engine::isCable(const std::wstring& n) {
    return n.find(L"VB-Audio") != n.npos || n.find(L"CABLE ") == 0 || n.find(L"Virtual Cable") != n.npos;
}

std::vector<Device> Engine::devices(bool capture) {
    std::vector<Device> out;
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDeviceCollection> list;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
        FAILED(en->EnumAudioEndpoints(capture ? eCapture : eRender, DEVICE_STATE_ACTIVE, &list)))
        return out;
    UINT n = 0;
    list->GetCount(&n);
    for (UINT i = 0; i < n; i++) {
        ComPtr<IMMDevice> dev;
        Device d;
        if (SUCCEEDED(list->Item(i, &dev)) && describe(dev.Get(), d)) out.push_back(d);
    }
    return out;
}

bool Engine::resolve(int which, Device& d) {
    std::wstring want;
    { Shared s(nameLock); want = wanted[which]; }
    auto list = devices(which == Mic);
    for (auto& x : list)
        if (!want.empty() && x.id == want) { d = x; return true; }
    if (which == Cable) {
        for (auto& x : list)
            if (isCable(x.name) && x.name.find(L"16") == x.name.npos) { d = x; return true; }
        return false;
    }
    // Automatic: the Windows default, unless VB-CABLE made itself the default.
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> def;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(which == Mic ? eCapture : eRender,
                                              which == Mic ? eCommunications : eConsole, &def)) &&
        describe(def.Get(), d) && !isCable(d.name))
        return true;
    for (auto& x : list)
        if (!isCable(x.name)) { d = x; return true; }
    return false;
}

void Engine::setDevice(int which, const std::wstring& id) {
    { Exclusive x(nameLock); wanted[which] = id; }
    deviceGen++;
    if (wake[which]) SetEvent(wake[which]);
}

std::wstring Engine::deviceName(int which) {
    Shared s(nameLock);
    return running[which];
}

// ---- lifetime --------------------------------------------------------------

void Engine::start(HWND n) {
    hwnd = n;
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    for (HANDLE& h : wake) h = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
        notifier = new Notifier(this);
        enumerator->RegisterEndpointNotificationCallback(notifier);
    }
    threads[Cable] = std::thread([this] { renderThread(Cable); });
    threads[Phones] = std::thread([this] { renderThread(Phones); });
    threads[Mic] = std::thread([this] { micThread(); });
}

void Engine::shutdown() {
    hwnd = nullptr;
    if (enumerator) {
        enumerator->UnregisterEndpointNotificationCallback(notifier);
        enumerator->Release();
        enumerator = nullptr;
        delete notifier;
    }
    stop(0);
    quit = true;
    for (HANDLE h : wake) if (h) SetEvent(h);
    for (auto& t : threads) if (t.joinable()) t.join();
    while (decoders) Sleep(5);
    MFShutdown();
}

// ---- voices ----------------------------------------------------------------

void Engine::play(const std::wstring& path, int clip, float gain, bool loop, double from, bool paused) {
    auto v = std::make_shared<Voice>();
    v->path = path;
    v->clip = clip;
    v->gain = gain;
    v->loop = loop;
    v->paused = paused;
    v->start = std::max(0.0, from);
    if (v->start > 0) v->ramp[0] = v->ramp[1] = 0;       // fade in when starting mid-file
    {
        Exclusive x(voiceLock);
        if (voices.size() >= 24) return;
        voices.push_back(v);
    }
    decoders++;
    std::thread([this, v] { decode(v); decoders--; }).detach();
    if (wake[Phones]) SetEvent(wake[Phones]);
}

void Engine::stop(int clip) {
    Shared s(voiceLock);
    for (auto& v : voices) if (!clip || v->clip == clip) v->stop = true;
}

void Engine::setPaused(int clip, bool paused) {
    {
        Shared s(voiceLock);
        for (auto& v : voices) if (v->clip == clip) v->paused = paused;
    }
    if (wake[Phones]) SetEvent(wake[Phones]);
}

// A seek fades out the old voice and starts a fresh one at the new spot, so nothing has to be flushed mid-play.
void Engine::seek(int clip, double seconds) {
    std::shared_ptr<Voice> old;
    {
        Shared s(voiceLock);
        for (auto& v : voices) if (v->clip == clip && !v->stop) old = v;
    }
    if (!old) return;
    stop(clip);
    play(old->path, clip, old->gain, old->loop, seconds, old->paused);
}

void Engine::setClip(int clip, float gain, bool loop) {
    Shared s(voiceLock);
    for (auto& v : voices) if (v->clip == clip) { v->gain = gain; v->loop = loop; }
}

bool Engine::anyPlaying() {
    Shared s(voiceLock);
    return !voices.empty();
}

bool Engine::audible() {
    Shared s(voiceLock);
    return std::any_of(voices.begin(), voices.end(), [](auto& v) { return !v->paused; });
}

bool Engine::holdsFile(int clip) {
    Shared s(voiceLock);
    return std::any_of(voices.begin(), voices.end(), [&](auto& v) { return v->clip == clip; });
}

bool Engine::state(int clip, PlayState& st) {
    Shared s(voiceLock);
    for (auto it = voices.rbegin(); it != voices.rend(); ++it) {
        Voice& v = **it;
        if (v.clip != clip || v.stop) continue;
        st.len = v.seconds;
        st.pos = v.start + (double)v.r[active[Cable] ? Cable : Phones] / RATE;
        st.paused = v.paused;
        if (st.len > 0) st.pos = v.loop ? std::fmod(st.pos, st.len) : std::min(st.pos, st.len);
        return true;
    }
    return false;
}

double Engine::duration(const std::wstring& path) {
    auto r = openReader(path);
    return r ? readerSeconds(r.Get()) : 0;
}

// Streams one file into its ring, so a 10 minute song costs the same memory as a 1 second clip.
void Engine::decode(std::shared_ptr<Voice> v) {
    ComInit com;
    const DWORD a = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;
    auto room = [&] {
        UINT64 w = v->w, used = 0;
        for (int o = 0; o < 2; o++)
            if (active[o]) used = std::max(used, std::min(w - v->r[o].load(), Voice::CAP));
        return Voice::CAP - used;
    };
    UINT64 sinceSeek = v->start > 0;             // starting at the very end is not an empty file
    bool ok = v->start > 0;
    if (auto reader = openReader(v->path)) {
        v->seconds = readerSeconds(reader.Get());
        auto jump = [&](double s) {
            PROPVARIANT p;
            PropVariantInit(&p);
            p.vt = VT_I8;
            p.hVal.QuadPart = (LONGLONG)(s * 1e7);
            return SUCCEEDED(reader->SetCurrentPosition(GUID_NULL, p));
        };
        // Check where a seek really landed: retry once, then decode ahead to the spot. Windows seeks FLAC up to
        // two seconds off while claiming otherwise, so FLAC always decodes ahead (about 1000x real time).
        double target = v->start;
        bool flac = v->path.size() > 5 && !_wcsicmp(v->path.c_str() + v->path.size() - 5, L".flac"), retried = flac;
        if (target > 0 && !flac) jump(target);
        while (!v->stop) {
            DWORD flags = 0;
            LONGLONG stamp = 0;
            ComPtr<IMFSample> sample;
            if (FAILED(reader->ReadSample(a, 0, nullptr, &flags, &stamp, &sample))) break;
            if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)) break;
            if (sample && target > 0) {
                if (stamp / 1e7 < target - 0.25) {
                    if (!retried) { retried = true; jump(target); }
                    continue;
                }
                target = 0;
            }
            if (sample) {
                ComPtr<IMFMediaBuffer> mb;
                BYTE* data = nullptr;
                DWORD bytes = 0;
                if (FAILED(sample->ConvertToContiguousBuffer(&mb)) || FAILED(mb->Lock(&data, nullptr, &bytes))) break;
                const float* src = (const float*)data;
                UINT64 left = bytes / 8;
                sinceSeek += left;
                ok |= left > 0;
                while (left && !v->stop) {
                    UINT64 n = std::min(left, room());
                    if (!n) { Sleep(60); continue; }
                    UINT64 w = v->w;
                    for (UINT64 i = 0; i < n; i++) {
                        UINT64 k = ((w + i) & (Voice::CAP - 1)) * 2;
                        v->ring[k] = src[i * 2];
                        v->ring[k + 1] = src[i * 2 + 1];
                    }
                    v->w = w + n;
                    src += n * 2;
                    left -= n;
                }
                mb->Unlock();
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (!v->loop || !sinceSeek) break;
                sinceSeek = 0;
                if (!jump(0)) break;
            }
        }
    }
    if (!ok && !v->stop) post(PlayFailed, v->clip);
    while (!v->stop && room() < Voice::CAP) Sleep(v->paused ? 60 : 10);
    if (v->stop) Sleep(40);                  // let the outputs finish the fade
    Exclusive x(voiceLock);
    voices.erase(std::find(voices.begin(), voices.end(), v));
}

// ---- mixing ----------------------------------------------------------------

void Engine::pushMic(const float* mono, UINT32 n) {
    UINT64 w = micW.load(std::memory_order_relaxed);
    float pk = 0;
    for (UINT32 i = 0; i < n; i++) {
        float s = mono ? mono[i] : 0;
        micRing[(w + i) & (MICCAP - 1)] = s;
        pk = std::max(pk, std::fabs(s));
    }
    micW.store(w + n, std::memory_order_release);
    raise(micPeak, pk);
}

float Engine::readMic() {
    UINT64 i = (UINT64)micR;
    float t = (float)(micR - (double)i);
    auto at = [&](UINT64 k) { return micRing[k & (MICCAP - 1)]; };
    float a = at(i - 1), b = at(i), c = at(i + 1), d = at(i + 2);
    micR += micStep;
    return b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
}

void Engine::mix(int out, float* buf, UINT32 frames) {
    std::fill(buf, buf + frames * 2, 0.f);
    const float fade = 1.f / (RATE * 0.006f);
    const float master = soundVol * (out == Phones ? phonesVol.load() : 1.f);
    {
        Shared s(voiceLock);
        for (auto& vp : voices) {
            Voice& v = *vp;
            UINT64 w = v.w.load(std::memory_order_acquire), r = v.r[out];
            if (w - r > Voice::CAP) r = std::min(w, v.r[1 - out].load());   // output joined late
            UINT32 n = (UINT32)std::min<UINT64>(frames, w - r);
            bool hold = v.paused;
            float target = v.stop || hold ? 0.f : v.gain * master, g = v.ramp[out];
            if (r == 0 && v.start == 0) g = target;                          // keep the attack crisp
            for (UINT32 i = 0; i < n; i++) {
                if (hold && g == 0) { n = i; break; }                        // faded out: stay right here
                g += std::clamp(target - g, -fade, fade);
                UINT64 k = ((r + i) & (Voice::CAP - 1)) * 2;
                buf[i * 2] += v.ring[k] * g;
                buf[i * 2 + 1] += v.ring[k + 1] * g;
            }
            v.ramp[out] = g;
            v.r[out].store(r + n, std::memory_order_release);
        }
    }
    if (out == Cable) {
        const double target = 1200;                                          // 25 ms
        double fill = (double)micW.load(std::memory_order_acquire) - micR;
        if (!micPrimed && fill >= target) {
            micR += std::floor(fill - target);
            micFill = target;
            micPrimed = true;
        } else if (micPrimed && (fill > 6000 || fill < frames * 1.01 + 4)) {
            micPrimed = false;                                               // stalled: refill first
        }
        if (micPrimed) {
            micFill += (fill - micFill) * 0.02;
            micStep = 1 + std::clamp((micFill - target) / target * 0.01, -0.005, 0.005);
            float vol = micMuted ? 0.f : micVol.load();
            for (UINT32 i = 0; i < frames; i++) {
                float m = readMic() * vol;
                buf[i * 2] += m;
                buf[i * 2 + 1] += m;
            }
        }
    }
    float pk = 0;
    for (UINT32 i = 0; i < frames * 2; i++) {
        buf[i] = limit(buf[i]);
        pk = std::max(pk, std::fabs(buf[i]));
    }
    raise(peak[out], pk);
}

// ---- device threads --------------------------------------------------------

void Engine::renderThread(int out) {
    ComInit com;
    DWORD task = 0;
    AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr), evs[2] = {ev, wake[out]};
    while (!quit) {
        unsigned gen = deviceGen;
        Device d;
        ComPtr<IAudioClient> c;
        ComPtr<IAudioRenderClient> rc;
        UINT32 size = 0;
        bool found = resolve(out, d);
        if (found) c = openClient(d.id, 2, ev);
        if (!c || FAILED(c->GetBufferSize(&size)) || FAILED(c->GetService(IID_PPV_ARGS(&rc)))) {
            WaitForSingleObject(wake[out], found ? 2000 : INFINITE);
            continue;
        }
        { Exclusive x(nameLock); running[out] = d.name; }
        active[out] = true;
        post(DevicesChanged);
        if (out == Cable) SetEvent(wake[Mic]);

        bool on = false, good = true;
        ULONGLONG lastSound = 0;
        while (!quit && good) {
            if (gen != deviceGen) {
                gen = deviceGen;
                Device now;
                if (!resolve(out, now) || now.id != d.id) break;
            }
            // Headphones sleep when nothing plays; the cable keeps carrying the mic.
            bool need = out == Cable || audible();
            if (need) lastSound = GetTickCount64();
            if (!need && (!on || GetTickCount64() - lastSound > 400)) {
                if (on) { c->Stop(); c->Reset(); on = false; }
                WaitForSingleObject(wake[out], INFINITE);
                continue;
            }
            UINT32 pad = 0;
            BYTE* p = nullptr;
            if (FAILED(c->GetCurrentPadding(&pad))) break;
            UINT32 n = size - pad;
            if (n) {
                if (FAILED(rc->GetBuffer(n, &p))) break;
                mix(out, (float*)p, n);
                good = SUCCEEDED(rc->ReleaseBuffer(n, 0));
            }
            if (!on) { if (FAILED(c->Start())) break; on = true; }
            WaitForMultipleObjects(2, evs, FALSE, 500);
        }
        active[out] = false;
        { Exclusive x(nameLock); running[out].clear(); }
        c->Stop();
        post(DevicesChanged);
        if (!quit && !good) Sleep(200);
    }
    CloseHandle(ev);
}

void Engine::micThread() {
    ComInit com;
    DWORD task = 0;
    AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr), evs[2] = {ev, wake[Mic]};
    while (!quit) {
        // Never touch the mic unless there is a cable to send it to.
        if (!active[Cable]) { WaitForSingleObject(wake[Mic], INFINITE); continue; }
        unsigned gen = deviceGen;
        Device d;
        ComPtr<IAudioClient> c;
        ComPtr<IAudioCaptureClient> cc;
        bool found = resolve(Mic, d);
        if (found) c = openClient(d.id, 1, ev);
        if (!c || FAILED(c->GetService(IID_PPV_ARGS(&cc))) || FAILED(c->Start())) {
            WaitForSingleObject(wake[Mic], found ? 2000 : INFINITE);
            continue;
        }
        { Exclusive x(nameLock); running[Mic] = d.name; }
        post(DevicesChanged);
        bool good = true;
        while (!quit && good && active[Cable]) {
            if (gen != deviceGen) {
                gen = deviceGen;
                Device now;
                if (!resolve(Mic, now) || now.id != d.id) break;
            }
            WaitForMultipleObjects(2, evs, FALSE, 500);
            UINT32 n = 0;
            while (SUCCEEDED(cc->GetNextPacketSize(&n)) && n) {
                BYTE* p = nullptr;
                DWORD fl = 0;
                if (FAILED(cc->GetBuffer(&p, &n, &fl, nullptr, nullptr))) { good = false; break; }
                pushMic(fl & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : (float*)p, n);
                cc->ReleaseBuffer(n);
            }
            UINT32 pad;
            if (FAILED(c->GetCurrentPadding(&pad))) good = false;
        }
        c->Stop();
        { Exclusive x(nameLock); running[Mic].clear(); }
        post(DevicesChanged);
        if (!quit && !good) Sleep(200);
    }
    CloseHandle(ev);
}
