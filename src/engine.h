// Audio engine: mic + sounds -> virtual cable, sounds -> headphones.
// Plain WASAPI shared mode and Media Foundation. No hooks, no injection.
#pragma once
#include <windows.h>
#include <mmdeviceapi.h>
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

constexpr int RATE = 48000;
constexpr UINT WM_ENGINE = WM_APP + 1;      // wParam: Engine::Event, lParam: clip id

struct Device { std::wstring id, name; };

struct Voice {
    static constexpr UINT64 CAP = 1 << 15;  // frames, about 0.68 s
    std::unique_ptr<float[]> ring{new float[CAP * 2]};
    std::atomic<UINT64> w{0}, r[2]{};       // one writer, one read cursor per output
    std::atomic<bool> stop{false}, loop{false}, paused{false};
    std::atomic<float> gain{1};
    double start = 0;                       // seconds into the file
    std::atomic<double> seconds{0};
    float ramp[2]{1, 1};                    // each owned by its output thread
    std::wstring path;
    int clip = 0;
};

struct PlayState { double pos = 0, len = 0; bool paused = false; };

class Engine {
public:
    enum Out { Cable = 0, Phones = 1, Mic = 2 };
    enum Event { DevicesChanged, PlayFailed };

    // Safe to change at any time.
    std::atomic<float> micVol{1}, soundVol{0.7f}, phonesVol{0.4f};
    std::atomic<bool> micMuted{false};
    // Peak meters; the reader resets them with exchange(0).
    std::atomic<float> micPeak{0}, peak[2]{};

    void start(HWND notifyWindow);
    void shutdown();

    void setDevice(int which, const std::wstring& id);   // empty id = automatic
    std::wstring deviceName(int which);                  // empty = not running
    static std::vector<Device> devices(bool capture);
    static bool isCable(const std::wstring& name);

    void play(const std::wstring& path, int clip, float gain, bool loop, double from = 0, bool paused = false);
    void setPaused(int clip, bool paused);
    void seek(int clip, double seconds);
    void stop(int clip);                                 // clip 0 = everything
    void setClip(int clip, float gain, bool loop);
    bool state(int clip, PlayState& s);                  // false when stopped
    bool anyPlaying();                                   // paused sounds count
    bool holdsFile(int clip);
    static double duration(const std::wstring& path);    // 0 when Windows cannot decode it

    // Public for the offline tests.
    void mix(int out, float* buf, UINT32 frames);
    void pushMic(const float* mono, UINT32 frames);
    std::atomic<bool> active[2]{};

private:
    void renderThread(int out);
    void micThread();
    void decode(std::shared_ptr<Voice> v);
    bool resolve(int which, Device& d);
    bool audible();
    float readMic();
    void post(Event e, int clip = 0);

    HWND hwnd = nullptr;
    std::atomic<bool> quit{false};
    std::atomic<int> decoders{0};
    std::thread threads[3];
    HANDLE wake[3]{};
    std::atomic<unsigned> deviceGen{0};
    IMMDeviceEnumerator* enumerator = nullptr;
    struct Notifier* notifier = nullptr;
    friend struct Notifier;

    SRWLOCK voiceLock = SRWLOCK_INIT, nameLock = SRWLOCK_INIT;
    std::vector<std::shared_ptr<Voice>> voices;
    std::wstring wanted[3], running[3];

    // Mic ring. The mic and the cable run on different clocks, so the reader
    // resamples by a fraction of a percent to hold a steady ~20 ms of buffer.
    static constexpr UINT64 MICCAP = 1 << 14;
    float micRing[MICCAP]{};
    std::atomic<UINT64> micW{0};
    double micR = 0, micFill = 0, micStep = 1;
    bool micPrimed = false;
};
