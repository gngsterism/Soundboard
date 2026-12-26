// Offline and live checks of the engine. Usage: test <fixture folder> decode|voices|seek|mic|live [live device name part]
#include "../src/engine.h"
#include <audioclient.h>
#include <mfapi.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
using Microsoft::WRL::ComPtr;
static int fails = 0;
#define CHECK(c, ...) do { bool ok_ = (c); printf("%s  ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); puts(""); if (!ok_) fails++; } while (0)

// Amplitude of a 1 kHz tone, and everything that is not that tone.
static void tone(const std::vector<float>& x, double& amp, double& residual) {
    double s = 0, c = 0, e = 0; size_t n = x.size();
    for (size_t i = 0; i < n; i++) { double p = 2 * 3.14159265358979 * 1000 * i / RATE; s += x[i] * sin(p); c += x[i] * cos(p); }
    s *= 2.0 / n; c *= 2.0 / n; amp = sqrt(s * s + c * c);
    for (size_t i = 0; i < n; i++) { double p = 2 * 3.14159265358979 * 1000 * i / RATE; double d = x[i] - s * sin(p) - c * cos(p); e += d * d; }
    residual = sqrt(e / n);
}

int wmain(int, wchar_t** argv) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    std::wstring dir = std::wstring(argv[1]) + L"\\";
    std::wstring part = argv[2]; float buf[960];
    if (part == L"decode") {
        static Engine e; e.active[0] = true; e.soundVol = 1;
        for (auto f : {L"mono44.wav", L"st48.mp3", L"st.m4a", L"st96.flac"}) {
            double dur = Engine::duration(dir + f);
            LARGE_INTEGER q, a, b; QueryPerformanceFrequency(&q); QueryPerformanceCounter(&a);
            e.play(dir + f, 1, 1, false);
            std::vector<float> all; double lat = -1;
            while (e.anyPlaying()) {
                e.mix(0, buf, 480);
                bool snd = false; for (float s : buf) snd |= fabs(s) > 1e-3;
                if (snd && lat < 0) { QueryPerformanceCounter(&b); lat = 1000.0 * (b.QuadPart - a.QuadPart) / q.QuadPart; }
                if (snd) for (int i = 0; i < 480; i++) all.push_back(buf[i * 2]);
                Sleep(1);
            }
            double amp = 0, res = 0;
            if (all.size() > 96000) tone({all.begin() + 24000, all.begin() + 96000}, amp, res);
            CHECK(fabs(dur - 3) < .15 && fabs(all.size() / 48000. - 3) < .15 && amp > .3 && res < amp * .02,
                  "decode %ls: %.2fs, heard %.2fs, amp %.3f, residual %.5f, first sound %.0f ms", f, dur, all.size() / 48000., amp, res, lat);
        }
        for (auto f : {L"st.ogg", L"st.opus"}) CHECK(Engine::duration(dir + f) == 0, "%ls not native here, so the app converts it", f);
        CHECK(Engine::duration(dir + L"bad.mp3") == 0, "broken file rejected");
        e.play(dir + L"bad.mp3", 1, 1, false); Sleep(300);
        CHECK(!e.anyPlaying(), "broken file cleans up");

    }
    if (part == L"voices") {
        static Engine e; e.active[0] = true; e.soundVol = 1;
        for (int i = 0; i < 6; i++) e.play(dir + L"st48.mp3", 1, 1, false);
        float mx = 0; Sleep(200);
        for (int i = 0; i < 40; i++) { e.mix(0, buf, 480); for (float s : buf) mx = fmaxf(mx, fabs(s)); Sleep(2); }
        CHECK(mx > .9 && mx <= 1, "six loud sounds limited to %.3f", mx);
        e.stop(0); float last = 1; for (int i = 0; i < 10; i++) { e.mix(0, buf, 480); last = fabs(buf[958]); Sleep(10); }
        CHECK(last == 0 && !e.anyPlaying(), "stop all fades out and cleans up");

        e.play(dir + L"st48.mp3", 1, 1, true); double heard = 0;
        for (int i = 0; i < 800; i++) { e.mix(0, buf, 480); for (float s : buf) if (fabs(s) > .1) { heard += .01; break; } Sleep(2); }
        CHECK(heard > 7, "3 s loop still going after %.1f s", heard); e.stop(0); Sleep(100);
    }
    if (part == L"seek") {   // The tone climbs 10 Hz every second, so its pitch tells where we are in the file.
        static Engine e; e.active[0] = true; e.soundVol = 1;
        auto where = [&](int blocks) {
            std::vector<float> x; for (int i = 0; i < blocks; i++) { e.mix(0, buf, 480); for (int k = 0; k < 480; k++) x.push_back(buf[k * 2]); Sleep(2); }
            double first = -1, last = 0; int n = 0;
            for (size_t i = 1; i < x.size(); i++) if (x[i - 1] < 0 && x[i] >= 0) { double z = i - 1 + x[i - 1] / (x[i - 1] - x[i]); if (first < 0) first = z; last = z; n++; }
            return n > 2 ? ((n - 1) * RATE / (last - first) - 500) / 10 : -1;
        };
        auto loud = [&] { e.mix(0, buf, 480); float p = 0; for (float s : buf) p = fmaxf(p, fabs(s)); return p; };
        for (auto f : {L"climbv.mp3", L"climb.wav", L"climb.m4a", L"climb.flac"}) {
            const double tol = .6;
            PlayState s; e.play(dir + f, 1, 1, false); Sleep(120); where(20);
            for (double to : {90.0, 12.0, 110.0}) {
                e.seek(1, to); Sleep(250); where(8); double got = where(20); e.state(1, s);
                CHECK(fabs(got - to) < tol && fabs(s.pos - to) < .6, "%ls: seek to %.0f s, hearing %.2f s, showing %.2f s", f, to, got, s.pos);
            }
            e.setPaused(1, true); where(3); e.state(1, s); double held = s.pos; float quiet = 0; for (int i = 0; i < 50; i++) quiet = fmaxf(quiet, loud());
            e.state(1, s); CHECK(s.paused && quiet == 0 && s.pos == held, "%ls: paused, silent, holding %.2f s", f, held);
            e.setPaused(1, false); double on = where(20); CHECK(fabs(on - held) < tol, "%ls: resumes at %.2f s", f, on);
            e.setPaused(1, true); where(3); e.seek(1, 40); Sleep(250); quiet = loud(); e.state(1, s); CHECK(quiet == 0 && s.paused && fabs(s.pos - 40) < .1, "%ls: seek while paused stays paused at %.1f s", f, s.pos);
            e.setPaused(1, false); double r = where(20); CHECK(fabs(r - 40) < tol, "%ls: plays from there, %.2f s", f, r);
            e.setPaused(1, true); e.stop(0); for (int i = 0; i < 30 && e.anyPlaying(); i++) { loud(); Sleep(10); } CHECK(!e.anyPlaying(), "%ls: stop works while paused", f);
        }
    }
    if (part == L"mic") {   // Mic path with clocks 300 ppm apart and jittery delivery, ten simulated minutes.
        static Engine e; e.active[0] = true; e.micVol = 1;
        double phase = 0, due = 0; std::vector<float> tail; int gaps = 0; UINT64 total = 0; srand(1);
        for (int i = 0; i < 60000; i++) {
            due += 480 * 1.0003;
            if (rand() % 4 || due > 960) while (due >= 480) {
                float m[480]; for (float& s : m) { s = .5f * (float)sin(phase); phase += 2 * 3.14159265358979 * 1000 / RATE; }
                e.pushMic(m, 480); due -= 480; total += 480;
            }
            e.mix(0, buf, 480);
            if (i > 100) { float p = 0; for (float s : buf) p = fmaxf(p, fabs(s)); gaps += p < .4f; }
        }
        CHECK(gaps == 0, "mic: %d dropouts in 10 min with drifting clocks", gaps);
    }
    if (part == L"live") {   // Live: very quiet tone + real mic into a real device, read back by loopback.
        static Engine e; std::wstring id, name;
        for (auto& d : Engine::devices(false)) if (d.name.find(argv[3]) != d.name.npos) { id = d.id; name = d.name; }
        e.setDevice(Engine::Cable, id); e.soundVol = .004f; e.phonesVol = 0; e.micMuted = true;
        e.start(nullptr); Sleep(800);
        printf("live: cable=%ls | phones=%ls | mic=%ls\n", e.deviceName(0).c_str(), e.deviceName(1).c_str(), e.deviceName(2).c_str());
        ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> dev; ComPtr<IAudioClient> c; ComPtr<IAudioCaptureClient> cc;
        CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)); en->GetDevice(id.c_str(), &dev);
        dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &c);
        WAVEFORMATEX f{WAVE_FORMAT_IEEE_FLOAT, 2, RATE, RATE * 8, 8, 32, 0};
        HRESULT hr = c->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM, 10000000, 0, &f, nullptr);
        CHECK(SUCCEEDED(hr), "loopback opened"); c->GetService(IID_PPV_ARGS(&cc)); c->Start();
        e.play(dir + L"st48.mp3", 1, 1, false);
        std::vector<float> got; float micPk = 0;
        for (int i = 0; i < 250; i++) {
            Sleep(10); UINT32 n; micPk = fmaxf(micPk, e.micPeak);
            while (SUCCEEDED(cc->GetNextPacketSize(&n)) && n) { BYTE* p; DWORD fl; cc->GetBuffer(&p, &n, &fl, nullptr, nullptr); for (UINT32 k = 0; k < n; k++) got.push_back(((float*)p)[k * 2]); cc->ReleaseBuffer(n); }
        }
        double amp = 0, res = 1; if (got.size() > 90000) tone({got.begin() + 40000, got.begin() + 88000}, amp, res);
        CHECK(amp > 1e-4 && res < amp * .1, "live tone arrives cleanly: amp %.5f residual %.6f", amp, res);
        CHECK(micPk > 0, "live mic delivers samples (level only, nothing stored): %.5f", micPk);
        e.shutdown(); puts("live shutdown ok");
    }
    printf("%d failure(s)\n", fails); return fails;
}
