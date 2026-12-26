// Soundboard: window, tray, global hotkeys, sound library.
// Hotkeys use RegisterHotKey (no keyboard hook). Drawing is software Direct2D, so the GPU stays free for games.
#include "engine.h"
#include <windowsx.h>
#include <commdlg.h>
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
using Microsoft::WRL::ComPtr;
using std::wstring;

constexpr UINT WM_TRAY = WM_APP + 2, WM_IMPORTED = WM_APP + 3, WM_DURATION = WM_APP + 4, WM_FETCH = WM_APP + 5;
constexpr int HK_STOP = 0xB001, HK_MUTE = 0xB002;
static wstring CLASS = L"SoundboardWindow";   // SOUNDBOARD_TEST renames it, so tests can run beside a real copy
constexpr UINT PALETTE[] = {0xed4245, 0xf28c38, 0xf0c232, 0x3ba55d, 0x1fb5a8, 0x3d9be9, 0x5865f2, 0x9b59d0, 0xeb5fa6, 0x949ba4};
constexpr wchar_t RUNKEY[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

enum : UINT { BG = 0x1e1f22, DEEP = 0x232428, PANEL = 0x2b2d31, HOVER = 0x35373c, LINE = 0x3f4147, TRACK = 0x4e5058,
              MUTED = 0xa3a8b0, TEXT = 0xe6e8eb, ACCENT = 0x5865f2, GREEN = 0x3ba55d, RED = 0xed4245, AMBER = 0xf0b232 };

struct Hotkey { UINT vk = 0, mods = 0; };
struct Clip { int id = 0; wstring file, name; Hotkey key; float vol = 1; bool loop = false, missing = false; double secs = 0; int cat = 0; };
struct Cat { int id = 0; wstring name; UINT color = 0; };
enum Kind { None, Tile, Play, Stop, Name, Category, Pill, Add, StopAll, Menu, Mute, GetCable, DevCable, DevPhones, DevMic,
            DlgSave, DlgCancel, DlgDelete, DlgColor,
            VolCable, VolPhones, VolMic, Seek, TileVol };       // everything from VolCable on is dragged
struct Hit { Kind k = None; int id = 0; bool operator==(const Hit&) const = default; };

static Engine eng;
static HWND wnd, edit;
static HFONT editFont;
static UINT msgTaskbar, msgShow;
static wstring root, soundsDir;
static std::vector<Clip> clips;
static std::vector<Cat> cats;
static int nextId = 1, nextCat = 1, filter = 0, capturing = 0, renaming = 0;
static struct { bool open = false; int cat = 0, clip = 0; UINT color = 0; wstring error; } dlg;
static Hotkey keyStop, keyMute;
static bool solo = false, toldTray = false, importing = false, focused = false;
static wstring wantDev[3], search, toast;
static RECT savedRect{};                         // last normal (not maximized) window position
static bool openMaximized = false;
static ULONGLONG toastEnd = 0;
static float scroll = 0, W = 0, H = 0, scale = 1, shown[3]{};
static Hit hover;
static Kind drag = None;
static int dragId = 0;
static float seekAt = 0;

static ComPtr<ID2D1Factory> d2d;
static ComPtr<IDWriteFactory> dw;
static ComPtr<ID2D1HwndRenderTarget> rt;
static ComPtr<ID2D1SolidColorBrush> brush;
static ComPtr<IDWriteTextFormat> fTitle, fName, fBody, fSmall, fIcon, fIconSmall;

static void repaint() { InvalidateRect(wnd, nullptr, FALSE); }
static void say(const wstring& s) { toast = s; toastEnd = GetTickCount64() + 5000; repaint(); }
static Clip* byId(int id) { for (auto& c : clips) if (c.id == id) return &c; return nullptr; }
static Cat* catById(int id) { for (auto& c : cats) if (c.id == id) return &c; return nullptr; }
static bool isRunning(int which) { return eng.active[which]; }

// ---- settings --------------------------------------------------------------

static std::string utf8(const wstring& s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string o(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), o.data(), n, nullptr, nullptr);
    return o;
}
static wstring wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    wstring o(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), o.data(), n);
    return o;
}
static std::vector<wstring> split(const wstring& s, wchar_t sep) {
    std::vector<wstring> out;
    size_t a = 0;
    for (size_t b; (b = s.find(sep, a)) != s.npos; a = b + 1) out.push_back(s.substr(a, b - a));
    out.push_back(s.substr(a));
    return out;
}

static void save() {
    wchar_t b[256];
    wstring s;
    auto num = [&](const wchar_t* k, double v) { swprintf_s(b, L"%s=%.3f\n", k, v); s += b; };
    num(L"mic", eng.micVol); num(L"sounds", eng.soundVol); num(L"phones", eng.phonesVol);
    num(L"muted", eng.micMuted); num(L"solo", solo); num(L"toldTray", toldTray);
    swprintf_s(b, L"keyStop=%u,%u\nkeyMute=%u,%u\n", keyStop.vk, keyStop.mods, keyMute.vk, keyMute.mods); s += b;
    s += L"devCable=" + wantDev[0] + L"\ndevPhones=" + wantDev[1] + L"\ndevMic=" + wantDev[2] + L"\n";
    WINDOWPLACEMENT wp{sizeof wp};
    if (wnd && GetWindowPlacement(wnd, &wp)) {
        bool max = openMaximized || IsZoomed(wnd) || (IsIconic(wnd) && (wp.flags & WPF_RESTORETOMAXIMIZED));
        RECT r = wp.rcNormalPosition;
        swprintf_s(b, L"window=%ld,%ld,%ld,%ld,%d\n", r.left, r.top, r.right, r.bottom, max);
        s += b;
    }
    for (auto& c : cats) { swprintf_s(b, L"cat=%06X\t", c.color); s += b + c.name + L"\n"; }
    for (auto& c : clips) {
        swprintf_s(b, L"\t%u\t%u\t%.3f\t%d\t%.2f\t", c.key.vk, c.key.mods, c.vol, c.loop, c.secs);
        Cat* k = catById(c.cat);
        s += L"clip=" + c.file + L"\t" + c.name + b + (k ? k->name : L"") + L"\n";
    }
    // Write to the side and swap, so a crash can never leave half a file.
    wstring path = root + L"settings.ini", tmp = path + L".tmp";
    std::string o = utf8(s);
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { say(L"Could not save settings. Is this folder read-only?"); return; }
    DWORD n = 0;
    bool ok = WriteFile(f, o.data(), (DWORD)o.size(), &n, nullptr) && n == o.size();
    CloseHandle(f);
    if (ok) MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

static void load() {
    HANDLE f = CreateFileW((root + L"settings.ini").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    std::string raw(GetFileSize(f, nullptr), 0);
    DWORD n = 0;
    if (!ReadFile(f, raw.data(), (DWORD)raw.size(), &n, nullptr)) n = 0;
    CloseHandle(f);
    raw.resize(n);
    std::erase(raw, '\r');                      // survives being edited in Notepad
    for (auto& line : split(wide(raw), L'\n')) {
        size_t eq = line.find(L'=');
        if (eq == line.npos) continue;
        wstring k = line.substr(0, eq), v = line.substr(eq + 1);
        auto unit = [&](float hi) { return std::clamp((float)_wtof(v.c_str()), 0.f, hi); };
        auto key = [&](Hotkey& h) { swscanf_s(v.c_str(), L"%u,%u", &h.vk, &h.mods); };
        if (k == L"mic") eng.micVol = unit(2);
        else if (k == L"sounds") eng.soundVol = unit(1);
        else if (k == L"phones") eng.phonesVol = unit(1);
        else if (k == L"muted") eng.micMuted = unit(1) > 0;
        else if (k == L"solo") solo = unit(1) > 0;
        else if (k == L"toldTray") toldTray = unit(1) > 0;
        else if (k == L"window") {
            int max = 0;
            RECT r{};
            if (swscanf_s(v.c_str(), L"%ld,%ld,%ld,%ld,%d", &r.left, &r.top, &r.right, &r.bottom, &max) == 5 && r.right > r.left && r.bottom > r.top) {
                savedRect = r;
                openMaximized = max != 0;
            }
        }
        else if (k == L"keyStop") key(keyStop);
        else if (k == L"keyMute") key(keyMute);
        else if (k == L"devCable") wantDev[0] = v;
        else if (k == L"devPhones") wantDev[1] = v;
        else if (k == L"devMic") wantDev[2] = v;
        else if (k == L"cat" && v.size() > 7) cats.push_back({nextCat++, v.substr(7), (UINT)wcstoul(v.substr(0, 6).c_str(), nullptr, 16)});
        else if (k == L"clip") {
            auto p = split(v, L'\t');
            if (p.size() < 7) continue;
            Clip c;
            c.id = nextId++;
            c.file = p[0]; c.name = p[1];
            c.key = {(UINT)_wtoi(p[2].c_str()), (UINT)_wtoi(p[3].c_str())};
            c.vol = std::clamp((float)_wtof(p[4].c_str()), 0.f, 2.f);
            c.loop = _wtoi(p[5].c_str()) != 0;
            c.secs = _wtof(p[6].c_str());
            if (p.size() > 7) for (auto& x : cats) if (x.name == p[7]) c.cat = x.id;
            clips.push_back(c);
        }
    }
}

// ---- hotkeys ---------------------------------------------------------------

static wstring keyName(Hotkey h) {
    if (!h.vk) return L"";
    wstring s;
    if (h.mods & MOD_CONTROL) s += L"Ctrl+";
    if (h.mods & MOD_ALT) s += L"Alt+";
    if (h.mods & MOD_SHIFT) s += L"Shift+";
    if (h.vk >= VK_NUMPAD0 && h.vk <= VK_NUMPAD9) return s + L"Num " + (wchar_t)(L'0' + h.vk - VK_NUMPAD0);
    if (h.vk >= VK_F1 && h.vk <= VK_F24) return s + L"F" + std::to_wstring(h.vk - VK_F1 + 1);
    UINT sc = MapVirtualKeyW(h.vk, MAPVK_VK_TO_VSC_EX);
    LONG lp = (LONG)((sc & 0xff) << 16);
    if ((sc & 0xff00) || (h.vk >= VK_PRIOR && h.vk <= VK_DELETE) || h.vk == VK_DIVIDE) lp |= 1 << 24;
    wchar_t b[64]{};
    GetKeyNameTextW(lp, b, 64);
    return s + (b[0] ? b : L"Key " + std::to_wstring(h.vk));
}

static void unregisterKeys() {
    for (auto& c : clips) UnregisterHotKey(wnd, c.id);
    UnregisterHotKey(wnd, HK_STOP);
    UnregisterHotKey(wnd, HK_MUTE);
}
static void registerKeys() {
    wstring bad;
    auto reg = [&](int id, Hotkey h) {
        if (h.vk && !RegisterHotKey(wnd, id, h.mods | MOD_NOREPEAT, h.vk)) bad += (bad.empty() ? L"" : L", ") + keyName(h);
    };
    for (auto& c : clips) if (!c.missing) reg(c.id, c.key);
    reg(HK_STOP, keyStop);
    reg(HK_MUTE, keyMute);
    if (!bad.empty()) say(L"Already taken by Windows or another program: " + bad);
}

static void beginCapture(int target) { unregisterKeys(); capturing = target; SetFocus(wnd); repaint(); }
static void endCapture() { capturing = 0; registerKeys(); save(); repaint(); }

static void captureKey(UINT vk) {
    if (vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN) return;
    Clip* c = byId(capturing);
    Hotkey& dst = capturing == HK_STOP ? keyStop : capturing == HK_MUTE ? keyMute : c ? c->key : keyStop;
    if (vk == VK_ESCAPE || (capturing < HK_STOP && !c)) { endCapture(); return; }
    if (vk == VK_BACK) { dst = {}; endCapture(); return; }
    UINT mods = (GetKeyState(VK_CONTROL) < 0 ? MOD_CONTROL : 0) | (GetKeyState(VK_MENU) < 0 ? MOD_ALT : 0) |
                (GetKeyState(VK_SHIFT) < 0 ? MOD_SHIFT : 0);
    // A global hotkey swallows the key everywhere, so typing keys need Ctrl or Alt.
    bool typing = (vk >= '0' && vk <= 'Z') || vk == VK_SPACE || vk == VK_RETURN || vk == VK_TAB || vk >= VK_OEM_1;
    if (typing && !(mods & (MOD_CONTROL | MOD_ALT))) {
        say(L"Add Ctrl or Alt to that key, or you could not type it anymore. F-keys and numpad work alone.");
        return;
    }
    Hotkey h{vk, mods};
    auto drop = [&](Hotkey& o) { if (o.vk == h.vk && o.mods == h.mods) o = {}; };
    for (auto& x : clips) drop(x.key);
    drop(keyStop); drop(keyMute);
    dst = h;
    endCapture();
}

// ---- library ---------------------------------------------------------------

static bool isAudio(const wstring& f) {
    static const wchar_t* ext[] = {L".mp3", L".wav", L".m4a", L".aac", L".flac", L".wma", L".mp4", L".ogg", L".oga", L".opus", L".webm"};
    const wchar_t* e = PathFindExtensionW(f.c_str());
    return std::any_of(std::begin(ext), std::end(ext), [&](auto x) { return !_wcsicmp(x, e); });
}
static std::vector<wstring> listAudio(const wstring& dir) {
    std::vector<wstring> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && isAudio(fd.cFileName)) out.push_back(fd.cFileName);
    while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

// The sounds folder is the library: files added or removed there show up here.
static void rescan(int intoCat = 0) {
    auto files = listAudio(soundsDir);
    bool changed = false;
    for (auto& c : clips) {
        bool miss = std::none_of(files.begin(), files.end(), [&](auto& f) { return !_wcsicmp(f.c_str(), c.file.c_str()); });
        changed |= miss != c.missing;
        c.missing = miss;                       // hidden, but its hotkey and volume are remembered
    }
    for (auto& f : files) {
        if (std::any_of(clips.begin(), clips.end(), [&](auto& c) { return !_wcsicmp(f.c_str(), c.file.c_str()); })) continue;
        Clip c;
        c.id = nextId++;
        c.file = f;
        c.name = f.substr(0, f.size() - wcslen(PathFindExtensionW(f.c_str())));
        c.cat = intoCat;
        clips.push_back(c);
        changed = true;
    }
    std::vector<std::pair<int, wstring>> todo;
    for (auto& c : clips) if (!c.missing && c.secs == 0) { todo.push_back({c.id, soundsDir + L"\\" + c.file}); c.secs = -1; }
    if (!todo.empty())
        std::thread([todo, w = wnd] {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            for (auto& [id, p] : todo) PostMessageW(w, WM_DURATION, id, (LPARAM)(Engine::duration(p) * 1000));
            CoUninitialize();
        }).detach();
    if (changed) { unregisterKeys(); if (!capturing) registerKeys(); save(); repaint(); }
}

static bool convert(const wstring& src, const wstring& dst) {
    wchar_t exe[MAX_PATH];
    if (!SearchPathW(nullptr, L"ffmpeg.exe", nullptr, MAX_PATH, exe, nullptr)) return false;
    wstring cmd = L"\"" + wstring(exe) + L"\" -v error -nostdin -n -i \"" + src + L"\" -vn -ar 48000 -ac 2 -sample_fmt s16 \"" + dst + L"\"";
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (code) DeleteFileW(dst.c_str());         // only ever our own partial output
    return code == 0;
}

static void import(std::vector<wstring> paths) {
    if (paths.empty() || importing) return;
    importing = true;
    say(L"Adding sounds\x2026");
    std::thread([paths, w = wnd] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::vector<wstring> files;
        for (auto& p : paths) {
            if (PathIsDirectoryW(p.c_str())) for (auto& f : listAudio(p)) files.push_back(p + L"\\" + f);
            else files.push_back(p);
        }
        int added = 0;
        auto* failed = new wstring;
        for (auto& f : files) {
            bool native = Engine::duration(f) > 0;
            wstring base = PathFindFileNameW(f.c_str()), ext = native ? PathFindExtensionW(f.c_str()) : L".flac";
            base.resize(base.size() - wcslen(PathFindExtensionW(base.c_str())));
            wstring dst = soundsDir + L"\\" + base + ext;
            for (int i = 2; PathFileExistsW(dst.c_str()); i++) dst = soundsDir + L"\\" + base + L" (" + std::to_wstring(i) + L")" + ext;
            if (native ? CopyFileW(f.c_str(), dst.c_str(), TRUE) : convert(f, dst)) added++;
            else *failed += (failed->empty() ? L"" : L", ") + wstring(PathFindFileNameW(f.c_str()));
        }
        CoUninitialize();
        if (!PostMessageW(w, WM_IMPORTED, added, (LPARAM)failed)) delete failed;
    }).detach();
}

// ---- links (yt-dlp) --------------------------------------------------------

static wstring findTool() {
    wstring own = root + L"yt-dlp.exe";
    if (PathFileExistsW(own.c_str())) return own;
    wchar_t p[MAX_PATH];
    return SearchPathW(nullptr, L"yt-dlp.exe", nullptr, MAX_PATH, p, nullptr) ? p : L"";
}

// Runs yt-dlp hidden and hands over its output line by line. It is killed if Soundboard exits.
template <class F> static DWORD runTool(const wstring& exe, const wstring& args, F onLine) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return 1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    wstring cmd = L"\"" + exe + L"\" " + args;
    BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS, nullptr, root.c_str(), &si, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); return 1; }
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    std::string line;
    char buf[1024];
    for (DWORD n; ReadFile(rd, buf, sizeof buf, &n, nullptr) && n;)
        for (DWORD i = 0; i < n; i++) {
            if (buf[i] == '\n' || buf[i] == '\r') { if (!line.empty()) onLine(line); line.clear(); }
            else if (line.size() < 4096) line += buf[i];
        }
    if (!line.empty()) onLine(line);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    for (HANDLE h : {rd, pi.hThread, pi.hProcess, job}) CloseHandle(h);
    return code;
}

// WM_FETCH wParam: 0-100 progress, 200 done, 201 failed (lParam: message to delete)
static void fetch(wstring url) {
    while (!url.empty() && iswspace(url.back())) url.pop_back();
    bool link = url.rfind(L"https://", 0) == 0 || url.rfind(L"http://", 0) == 0;
    if (!link || url.size() > 2000 || std::any_of(url.begin(), url.end(), [](wchar_t c) { return c <= L' ' || c == L'"'; })) {
        say(L"Copy a video or sound link first, then press Ctrl+V here.");
        return;
    }
    if (importing) { say(L"One at a time. Still adding the last one."); return; }
    wstring exe = findTool();
    if (exe.empty()) { say(L"Links need yt-dlp.exe in the Soundboard folder."); return; }
    importing = true;
    toast = L"Getting the sound\x2026";
    toastEnd = ~0ull;
    repaint();
    std::thread([url, exe, w = wnd] {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        // Work files stay in temp, so the board only ever sees the finished MP3.
        wstring args = L"--ignore-config --no-playlist -I 1 --match-filters !is_live --js-runtimes node -x --audio-format mp3 --audio-quality 0 "
                       L"--no-mtime --windows-filenames --trim-filenames 100 --encoding utf-8 --newline --progress --no-simulate "
                       L"--progress-template \"download:P%(progress._percent_str)s\" --print \"after_move:F%(title)s\" "
                       L"-P \"home:" + soundsDir + L"\" -P \"temp:" + tmp + L"Soundboard\" -o \"%(title)s.%(ext)s\" ";
        // Page titles there end in " - Sound Button", in whichever language the page is.
        if (StrStrIW(url.c_str(), L"myinstants.com/")) args += L"--replace-in-metadata title \" - [^-]+$\" \"\" ";
        args += L"-- \"" + url + L"\"";
        wstring title, error;
        DWORD code = runTool(exe, args, [&](const std::string& l) {
            if (l[0] == 'P') PostMessageW(w, WM_FETCH, (WPARAM)std::clamp(atoi(l.c_str() + 1), 0, 100), 0);
            else if (l[0] == 'F') title = wide(l.substr(1));
            else if (l.rfind("ERROR:", 0) == 0) error = wide(l.substr(6));
        });
        bool ok = code == 0 && !title.empty();
        auto* msg = new wstring(ok ? L"Added \x201c" + title + L"\x201d."
                                   : L"Could not get that link." + (error.empty() ? L" It may be live or unavailable." : error));
        if (!PostMessageW(w, WM_FETCH, ok ? 200 : 201, (LPARAM)msg)) delete msg;
    }).detach();
}

static void updateTool() {
    wstring exe = findTool();
    if (exe.empty() || importing) { say(exe.empty() ? L"Links need yt-dlp.exe in the Soundboard folder." : L"Busy, try again in a moment."); return; }
    importing = true;
    say(L"Updating the link downloader\x2026");
    std::thread([exe, w = wnd] {
        DWORD code = runTool(exe, L"--ignore-config -U", [](const std::string&) {});
        auto* msg = new wstring(code ? L"The update failed. Check your internet connection." : L"The link downloader is up to date.");
        if (!PostMessageW(w, WM_FETCH, code ? 201 : 200, (LPARAM)msg)) delete msg;
    }).detach();
}

static wstring clipboardText() {
    wstring s;
    if (!OpenClipboard(wnd)) return s;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT))
        if (auto p = (const wchar_t*)GlobalLock(h)) { s = p; GlobalUnlock(h); }
    CloseClipboard();
    return s;
}

static void browse() {
    std::vector<wchar_t> buf(65536);
    OPENFILENAMEW o{sizeof o};
    o.hwndOwner = wnd;
    o.lpstrFilter = L"Audio\0*.mp3;*.wav;*.m4a;*.aac;*.flac;*.wma;*.mp4;*.ogg;*.oga;*.opus;*.webm\0All files\0*.*\0";
    o.lpstrFile = buf.data();
    o.nMaxFile = (DWORD)buf.size();
    o.Flags = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&o)) return;
    std::vector<wstring> files;
    wstring first = buf.data();
    const wchar_t* p = buf.data() + first.size() + 1;
    if (!*p) files.push_back(first);
    for (; *p; p += wcslen(p) + 1) files.push_back(first + L"\\" + p);
    import(files);
}

static void start(Clip& c, double from) {
    if (solo) eng.stop(0);
    if (!isRunning(Engine::Cable) && !isRunning(Engine::Phones)) { say(L"No audio device is running."); return; }
    eng.play(soundsDir + L"\\" + c.file, c.id, c.vol, c.loop, from);
    repaint();
}
// The play button and the hotkey: play, pause, resume.
static void toggle(Clip& c) {
    PlayState s;
    if (eng.state(c.id, s)) { eng.setPaused(c.id, !s.paused); repaint(); }
    else start(c, 0);
}

// ---- layout ----------------------------------------------------------------

constexpr float PAD = 16, HEAD = 56, FOOT = 142, TILEH = 102, TILEW = 240, GAP = 8, BANNER = 52, PILLH = 28;
static D2D1_RECT_F box(float x, float y, float w, float h) { return D2D1::RectF(x, y, x + w, y + h); }
static bool in(D2D1_RECT_F r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
static float textWidth(const wstring& s, IDWriteTextFormat* f) {
    ComPtr<IDWriteTextLayout> l;
    DWRITE_TEXT_METRICS m{};
    if (SUCCEEDED(dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 4000, 100, &l))) l->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}
// Category filters under the search box. id 0 = all, -1 = new category.
struct PillBox { D2D1_RECT_F r; int id; wstring label; };
static std::vector<PillBox> pills;
static float pillsHeight = PILLH;
static float pillsTop() { return HEAD + (isRunning(Engine::Cable) ? 0 : BANNER + GAP); }
static void layoutPills() {
    pills.clear();
    float x = PAD, y = pillsTop();
    auto add = [&](int id, const wstring& s, float extra) {
        float w = std::min(textWidth(s, fSmall.Get()) + 24 + extra, W - PAD * 2);
        if (x > PAD && x + w > W - PAD) { x = PAD; y += PILLH + 6; }
        pills.push_back({box(x, y, w, PILLH), id, s});
        x += w + 6;
    };
    if (!cats.empty()) add(0, L"All", 0);
    for (auto& c : cats) {
        auto n = std::count_if(clips.begin(), clips.end(), [&](auto& k) { return !k.missing && k.cat == c.id; });
        add(c.id, c.name + L"  " + std::to_wstring(n), 14);
    }
    add(-1, L"+ New category", 0);
    pillsHeight = y + PILLH - pillsTop();
}
static float gridTop() { return pillsTop() + pillsHeight + 10; }
static float gridBottom() { return H - FOOT; }
static D2D1_RECT_F rMenu() { return box(W - PAD - 36, 14, 36, 32); }
static D2D1_RECT_F rStop() { return box(W - PAD - 36 - GAP - 128, 14, 128, 32); }
static D2D1_RECT_F rAdd() { return box(W - PAD - 36 - GAP - 128 - GAP - 104, 14, 104, 32); }
static D2D1_RECT_F rSearch() { return box(PAD, 14, std::min(300.f, rAdd().left - PAD - GAP), 32); }
static D2D1_RECT_F rBanner() { return box(PAD, HEAD, W - PAD * 2, BANNER); }
static D2D1_RECT_F rGet() { return box(W - PAD - 132, HEAD + 10, 122, 32); }
// Footer columns, left to right: mic, sounds to others, sounds to you.
static D2D1_RECT_F rCol(int i) { float w = (W - PAD * 2 - GAP * 2) / 3; return box(PAD + i * (w + GAP), H - FOOT + 10, w, 92); }
static D2D1_RECT_F rDev(int i) { auto c = rCol(i); return box(c.left + 12, c.top + 30, c.right - c.left - 24, 20); }
static D2D1_RECT_F rVol(int i) { auto c = rCol(i); return box(c.left + 12, c.top + 56, c.right - c.left - 24, 28); }
static D2D1_RECT_F rMute() { auto c = rCol(0); return box(c.right - 72, c.top + 6, 60, 22); }
constexpr Kind DEV[] = {DevMic, DevCable, DevPhones}, VOL[] = {VolMic, VolCable, VolPhones};

static std::vector<Clip*> visible() {
    std::vector<Clip*> v;
    for (auto& c : clips) {
        if (c.missing || (filter && c.cat != filter)) continue;
        Cat* k = catById(c.cat);
        if (search.empty() || StrStrIW(c.name.c_str(), search.c_str()) || (k && StrStrIW(k->name.c_str(), search.c_str()))) v.push_back(&c);
    }
    return v;
}
static int columns() { return std::max(1, (int)((W - PAD * 2 + GAP) / (TILEW + GAP))); }
static D2D1_RECT_F rTile(int i) {
    int n = columns();
    float w = (W - PAD * 2 - GAP * (n - 1)) / n;
    return box(PAD + (i % n) * (w + GAP), gridTop() + (i / n) * (TILEH + GAP) - scroll, w, TILEH);
}
struct Parts { D2D1_RECT_F play, name, info, stop, seek, cat, vol; };
static Parts parts(D2D1_RECT_F r) {
    float l = r.left + 12, e = r.right - 12, w = e - l;
    Parts p;
    p.play = box(l, r.top + 9, 36, 36);
    p.stop = box(e - 26, r.top + 9, 26, 26);
    p.name = D2D1::RectF(l + 46, r.top + 7, e - 30, r.top + 28);
    p.info = D2D1::RectF(l + 46, r.top + 28, e, r.top + 46);
    p.seek = D2D1::RectF(l, r.top + 49, e, r.top + 67);
    p.cat = D2D1::RectF(l, r.top + 71, l + w * .44f, r.top + 93);
    p.vol = D2D1::RectF(p.cat.right + 30, r.top + 71, e - 36, r.top + 93);
    return p;
}
static float part01(D2D1_RECT_F r, float x) { return std::clamp((x - r.left) / (r.right - r.left), 0.f, 1.f); }

static D2D1_RECT_F rDlg() { return box((W - 356) / 2, (H - 214) / 2, 356, 214); }
static D2D1_RECT_F rDlgEdit() { auto d = rDlg(); return box(d.left + 20, d.top + 52, 316, 34); }
static D2D1_RECT_F rDlgColor(int i) { auto d = rDlg(); return box(d.left + 20 + i * 31.8f, d.top + 100, 30, 30); }
static D2D1_RECT_F rDlgSave() { auto d = rDlg(); return box(d.right - 20 - 84, d.bottom - 50, 84, 32); }
static D2D1_RECT_F rDlgCancel() { auto d = rDlg(); return box(d.right - 20 - 84 - 8 - 84, d.bottom - 50, 84, 32); }
static D2D1_RECT_F rDlgDelete() { auto d = rDlg(); return box(d.left + 20, d.bottom - 50, 84, 32); }

static float maxScroll(size_t count) {
    return std::max(0.f, ((count + columns() - 1) / columns()) * (TILEH + GAP) - (gridBottom() - gridTop()));
}

static Hit hitTest(float x, float y) {
    if (dlg.open) {
        if (in(rDlgSave(), x, y)) return {DlgSave};
        if (in(rDlgCancel(), x, y)) return {DlgCancel};
        if (dlg.cat && in(rDlgDelete(), x, y)) return {DlgDelete};
        for (int i = 0; i < 10; i++) if (in(rDlgColor(i), x, y)) return {DlgColor, i};
        return {};
    }
    for (auto& p : pills) if (in(p.r, x, y)) return {Pill, p.id};
    if (in(rMenu(), x, y)) return {Menu};
    if (in(rStop(), x, y)) return {StopAll};
    if (in(rAdd(), x, y)) return {Add};
    if (!isRunning(Engine::Cable) && in(rGet(), x, y)) return {GetCable};
    if (in(rMute(), x, y)) return {Mute};
    for (int i = 0; i < 3; i++) {
        if (in(rDev(i), x, y)) return {DEV[i]};
        if (in(rVol(i), x, y)) return {VOL[i]};
    }
    if (y >= gridTop() && y < gridBottom()) {
        auto v = visible();
        for (int i = 0; i < (int)v.size(); i++) {
            auto r = rTile(i);
            if (!in(r, x, y)) continue;
            int id = v[i]->id;
            Parts p = parts(r);
            PlayState s;
            if (in(p.play, x, y)) return {Play, id};
            if (in(p.name, x, y)) return {Name, id};
            if (in(p.stop, x, y) && eng.state(id, s)) return {Stop, id};
            if (in(p.seek, x, y) && v[i]->secs > 0) return {Seek, id};
            if (in(p.cat, x, y)) return {Category, id};
            if (in(p.vol, x, y)) return {TileVol, id};
            return {Tile, id};
        }
    }
    return {};
}

// ---- drawing ---------------------------------------------------------------

static ID2D1SolidColorBrush* col(UINT c) { brush->SetColor(D2D1::ColorF(c)); return brush.Get(); }
static void fill(D2D1_RECT_F r, UINT c, float rad = 6) { rt->FillRoundedRectangle({r, rad, rad}, col(c)); }
static void text(const wstring& s, D2D1_RECT_F r, IDWriteTextFormat* f, UINT c, DWRITE_TEXT_ALIGNMENT a = DWRITE_TEXT_ALIGNMENT_LEADING) {
    f->SetTextAlignment(a);
    rt->DrawTextW(s.c_str(), (UINT32)s.size(), f, r, col(c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}
static void icon(const wchar_t* s, D2D1_RECT_F r, UINT c, bool tiny = false) { text(s, r, (tiny ? fIconSmall : fIcon).Get(), c, DWRITE_TEXT_ALIGNMENT_CENTER); }
static void button(D2D1_RECT_F r, const wstring& s, Kind k, UINT base, UINT over, UINT fg = TEXT) {
    fill(r, hover.k == k ? over : base);
    text(s, r, fBody.Get(), fg, DWRITE_TEXT_ALIGNMENT_CENTER);
}
static wstring clock(double s) {
    wchar_t b[32];
    if (s <= 0) return L"";
    if (s < 10) swprintf_s(b, L"%.1f s", s); else swprintf_s(b, L"%d:%02d", (int)(s + .5) / 60, (int)(s + .5) % 60);
    return b;
}

static wstring mmss(double s) {
    wchar_t b[32];
    int t = (int)s;
    if (t >= 3600) swprintf_s(b, L"%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60); else swprintf_s(b, L"%d:%02d", t / 60, t % 60);
    return b;
}

static void drawTile(Clip& c, D2D1_RECT_F r) {
    PlayState s;
    bool on = eng.state(c.id, s), mine = hover.id == c.id;
    auto over = [&](Kind k) { return mine && hover.k == k; };
    Parts p = parts(r);
    Cat* cat = catById(c.cat);
    fill(r, PANEL);
    if (cat) fill(D2D1::RectF(r.left, r.top + 10, r.left + 3, r.bottom - 10), cat->color, 1.5f);
    if (on) rt->DrawRoundedRectangle({D2D1::RectF(r.left + .75f, r.top + .75f, r.right - .75f, r.bottom - .75f), 6, 6}, col(s.paused ? TRACK : ACCENT), 1.5f);

    bool playing = on && !s.paused;
    fill(p.play, playing || over(Play) ? ACCENT : LINE, 18);
    icon(playing ? L"\xE769" : L"\xE768", p.play, 0xffffff);
    if (on) {
        if (over(Stop)) fill(p.stop, LINE);
        fill(D2D1::RectF(p.stop.left + 8, p.stop.top + 8, p.stop.right - 8, p.stop.bottom - 8), over(Stop) ? TEXT : MUTED, 1.5f);
    }
    if (renaming != c.id) {
        text(c.name, p.name, fName.Get(), TEXT);
        if (over(Name)) {
            float w = std::min(textWidth(c.name, fName.Get()), p.name.right - p.name.left);
            fill(D2D1::RectF(p.name.left, p.name.bottom - 2, p.name.left + w, p.name.bottom - 1), MUTED, 0);
        }
    }

    bool dragging = drag == Seek && dragId == c.id;
    double len = on && s.len > 0 ? s.len : std::max(0., c.secs), pos = dragging ? seekAt * len : on ? s.pos : 0;
    if (capturing == c.id) text(L"Press a key\x2026 Esc cancels", p.info, fSmall.Get(), AMBER);
    else {
        wstring info = c.secs < 0 ? L"Can't be played" : on || dragging ? mmss(pos) + L" / " + mmss(len) : clock(c.secs);
        if (c.loop) info += L"  \x00b7  loop";
        text(info, p.info, fSmall.Get(), MUTED);
        text(keyName(c.key), p.info, fSmall.Get(), TEXT, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    if (c.secs > 0) {
        float f = len > 0 ? std::clamp((float)(pos / len), 0.f, 1.f) : 0, y = p.seek.top + 7, x = p.seek.left + (p.seek.right - p.seek.left) * f;
        fill(D2D1::RectF(p.seek.left, y, p.seek.right, y + 4), TRACK, 2);
        if (x > p.seek.left) fill(D2D1::RectF(p.seek.left, y, x, y + 4), ACCENT, 2);
        if (on || over(Seek) || dragging) rt->FillEllipse({{std::clamp(x, p.seek.left + 5, p.seek.right - 5), y + 2}, over(Seek) || dragging ? 7.f : 5.f, over(Seek) || dragging ? 7.f : 5.f}, col(TEXT));
    }

    if (over(Category)) fill(p.cat, LINE);
    if (cat) {
        rt->FillEllipse({{p.cat.left + 8, (p.cat.top + p.cat.bottom) / 2}, 4.5f, 4.5f}, col(cat->color));
        text(cat->name, D2D1::RectF(p.cat.left + 18, p.cat.top, p.cat.right - 4, p.cat.bottom), fSmall.Get(), TEXT);
    } else text(L"+ Category", D2D1::RectF(p.cat.left + 4, p.cat.top, p.cat.right, p.cat.bottom), fSmall.Get(), MUTED);

    bool hot = over(TileVol) || (drag == TileVol && dragId == c.id);
    icon(c.vol < .005f ? L"\xE74F" : L"\xE767", D2D1::RectF(p.vol.left - 24, p.vol.top, p.vol.left - 6, p.vol.bottom), MUTED, true);
    float y = (p.vol.top + p.vol.bottom) / 2, x = p.vol.left + (p.vol.right - p.vol.left) * c.vol / 2;
    fill(D2D1::RectF(p.vol.left, y - 1.5f, p.vol.right, y + 1.5f), TRACK, 1.5f);
    fill(D2D1::RectF(p.vol.left, y - 1.5f, x, y + 1.5f), MUTED, 1.5f);
    rt->FillEllipse({{std::clamp(x, p.vol.left + 4, p.vol.right - 4), y}, hot ? 6.5f : 4.5f, hot ? 6.5f : 4.5f}, col(TEXT));
    text(std::to_wstring((int)(c.vol * 100 + .5f)) + L"%", D2D1::RectF(p.vol.right, p.vol.top, r.right - 10, p.vol.bottom), fSmall.Get(), hot ? TEXT : MUTED, DWRITE_TEXT_ALIGNMENT_TRAILING);
}

static void drawPills() {
    for (auto& p : pills) {
        Cat* c = p.id > 0 ? catById(p.id) : nullptr;
        bool sel = p.id >= 0 && p.id == filter && !cats.empty(), over = hover == Hit{Pill, p.id};
        fill(p.r, sel ? LINE : over ? HOVER : DEEP, PILLH / 2);
        if (sel) rt->DrawRoundedRectangle({D2D1::RectF(p.r.left + .75f, p.r.top + .75f, p.r.right - .75f, p.r.bottom - .75f), PILLH / 2, PILLH / 2}, col(c ? c->color : ACCENT), 1.5f);
        if (c) rt->FillEllipse({{p.r.left + 15, (p.r.top + p.r.bottom) / 2}, 4.5f, 4.5f}, col(c->color));
        text(p.label, D2D1::RectF(p.r.left + (c ? 25 : 12), p.r.top, p.r.right - 6, p.r.bottom), fSmall.Get(), sel || over ? TEXT : MUTED);
    }
}

static void drawDialog() {
    if (!dlg.open) return;
    auto shade = col(0);
    shade->SetOpacity(.6f);
    rt->FillRectangle(D2D1::RectF(0, 0, W, H), shade);
    shade->SetOpacity(1);
    auto d = rDlg();
    fill(d, PANEL, 10);
    text(dlg.cat ? L"Edit category" : L"New category", D2D1::RectF(d.left + 20, d.top + 14, d.right - 20, d.top + 42), fTitle.Get(), TEXT);
    fill(rDlgEdit(), BG);
    for (int i = 0; i < 10; i++) {
        auto r = rDlgColor(i);
        D2D1_POINT_2F c{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        rt->FillEllipse({c, 10.5f, 10.5f}, col(PALETTE[i]));
        if (PALETTE[i] == dlg.color) rt->DrawEllipse({c, 14, 14}, col(TEXT), 2);
        else if (hover == Hit{DlgColor, i}) rt->DrawEllipse({c, 14, 14}, col(TRACK), 2);
    }
    text(dlg.error, D2D1::RectF(d.left + 20, d.top + 134, d.right - 20, d.top + 156), fSmall.Get(), AMBER);
    if (dlg.cat) button(rDlgDelete(), L"Delete", DlgDelete, LINE, RED);
    button(rDlgCancel(), L"Cancel", DlgCancel, LINE, TRACK);
    button(rDlgSave(), dlg.cat ? L"Save" : L"Create", DlgSave, ACCENT, 0x4752c4, 0xffffff);
}

static void drawColumn(int i) {
    static const wchar_t* title[] = {L"Your mic", L"Sounds to others", L"Sounds to you"};
    const int which[] = {Engine::Mic, Engine::Cable, Engine::Phones};
    const float vol[] = {eng.micVol / 2, eng.soundVol, eng.phonesVol};
    auto c = rCol(i);
    bool dim = i == 0 && eng.micMuted;
    fill(c, DEEP, 8);
    text(title[i], D2D1::RectF(c.left + 12, c.top + 6, c.right - 12, c.top + 28), fName.Get(), TEXT);
    if (i == 0) button(rMute(), dim ? L"Muted" : L"Mute", Mute, dim ? RED : LINE, dim ? 0xc93b3e : TRACK);
    else text(std::to_wstring((int)(vol[i] * 100 + .5f)) + L"%", D2D1::RectF(c.left, c.top + 6, c.right - 12, c.top + 28), fSmall.Get(), MUTED, DWRITE_TEXT_ALIGNMENT_TRAILING);
    wstring dev = eng.deviceName(which[i]);
    if (dev.empty()) dev = i == 1 ? L"No virtual cable" : i == 0 && !isRunning(Engine::Cable) ? L"Off until a virtual cable is found" : L"Not found";
    text(dev + L"  \x25be", rDev(i), fSmall.Get(), hover.k == DEV[i] ? TEXT : MUTED);
    auto v = rVol(i);
    float y = v.top + 9, x = v.left + (v.right - v.left) * vol[i];
    fill(D2D1::RectF(v.left, y, v.right, y + 4), TRACK, 2);
    fill(D2D1::RectF(v.left, y, x, y + 4), dim ? MUTED : ACCENT, 2);
    float rad = hover.k == VOL[i] || drag == VOL[i] ? 8.f : 6.5f;
    rt->FillEllipse({{std::clamp(x, v.left + 6, v.right - 6), y + 2}, rad, rad}, col(TEXT));
    if (shown[i] > .001f) {
        float db = std::clamp((20 * std::log10(shown[i]) + 54) / 54, 0.f, 1.f);
        fill(D2D1::RectF(v.left, y + 14, v.left + (v.right - v.left) * db, y + 17), shown[i] > .9f ? AMBER : GREEN, 1.5f);
    }
}

static void createTarget() {
    RECT r;
    GetClientRect(wnd, &r);
    float dpi = (float)GetDpiForWindow(wnd);
    if (FAILED(d2d->CreateHwndRenderTarget(D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(), dpi, dpi),
            D2D1::HwndRenderTargetProperties(wnd, D2D1::SizeU(r.right, r.bottom), D2D1_PRESENT_OPTIONS_RETAIN_CONTENTS), &rt))) return;
    rt->CreateSolidColorBrush(D2D1::ColorF(0), &brush);
}

static void paint(RECT dirty) {
    bool fresh = !rt;
    if (fresh) createTarget();
    if (!rt) return;
    layoutPills();
    auto d = fresh ? D2D1::RectF(0, 0, W, H) : D2D1::RectF(dirty.left / scale, dirty.top / scale, dirty.right / scale, dirty.bottom / scale);
    rt->BeginDraw();
    rt->PushAxisAlignedClip(d, D2D1_ANTIALIAS_MODE_ALIASED);
    rt->Clear(D2D1::ColorF(BG));
    if (d.top < gridBottom()) {
    auto s = rSearch();
    fill(s, DEEP);
    text(search.empty() ? L"Type to search" : search + L"|", D2D1::RectF(s.left + 12, s.top, s.right - 12, s.bottom), fBody.Get(), search.empty() ? MUTED : TEXT);
    button(rAdd(), L"Add sounds", Add, ACCENT, 0x4752c4, 0xffffff);
    wstring k = keyName(keyStop);
    button(rStop(), capturing == HK_STOP ? L"Press a key\x2026" : k.empty() ? L"Stop all" : L"Stop all  \x00b7  " + k, StopAll, LINE, TRACK, capturing == HK_STOP ? AMBER : TEXT);
    button(rMenu(), L"\x2022\x2022\x2022", Menu, LINE, TRACK);

    if (!isRunning(Engine::Cable)) {
        auto b = rBanner();
        fill(b, DEEP, 8);
        text(L"Others can't hear your sounds yet", D2D1::RectF(b.left + 14, b.top + 6, rGet().left - 12, b.top + 27), fName.Get(), AMBER);
        text(L"Install the free VB-CABLE virtual microphone, then restart your PC.", D2D1::RectF(b.left + 14, b.top + 26, rGet().left - 12, b.top + 46), fSmall.Get(), MUTED);
        button(rGet(), L"Get VB-CABLE", GetCable, LINE, TRACK);
    }

    drawPills();
    auto v = visible();
    scroll = std::clamp(scroll, 0.f, maxScroll(v.size()));
    auto area = D2D1::RectF(0, gridTop(), W, gridBottom());
    rt->PushAxisAlignedClip(area, D2D1_ANTIALIAS_MODE_ALIASED);
    for (int i = 0; i < (int)v.size(); i++) {
        auto r = rTile(i);
        if (r.bottom > std::max(area.top, d.top) && r.top < std::min(area.bottom, d.bottom)) drawTile(*v[i], r);
    }
    if (v.empty())
        text(search.empty() && filter ? L"Nothing in this category yet. Drop sounds here to add them to it." : search.empty() ? L"Drop sounds here, or press Ctrl+V to paste a YouTube or MyInstants link" : L"Nothing matches \x201c" + search + L"\x201d", area, fTitle.Get(), MUTED, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (float m = maxScroll(v.size()); m > 0) {
        float h = area.bottom - area.top, t = std::max(24.f, h * h / (h + m));
        fill(box(W - 8, area.top + (h - t) * scroll / m, 4, t), TRACK, 2);
    }
    rt->PopAxisAlignedClip();
    }

    for (int i = 0; i < 3; i++) drawColumn(i);
    wstring note = capturing == HK_MUTE ? L"Press a key to mute and unmute your mic. Esc cancels."
                 : !toast.empty() ? toast
                 : isRunning(Engine::Cable) ? L"In Discord and in games, choose \x201c" L"CABLE Output\x201d as your microphone."
                 : L"Right-click a sound to set a hotkey or loop.";
    text(note, box(PAD + 2, H - 34, W - PAD * 2, 24), fSmall.Get(), !toast.empty() || capturing == HK_MUTE ? AMBER : MUTED);
    drawDialog();
    rt->PopAxisAlignedClip();
    if (rt->EndDraw() == D2DERR_RECREATE_TARGET) { brush.Reset(); rt.Reset(); repaint(); }
}

static ComPtr<IDWriteTextFormat> font(float size, DWRITE_FONT_WEIGHT w, const wchar_t* face = L"Segoe UI") {
    ComPtr<IDWriteTextFormat> f;
    dw->CreateTextFormat(face, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &f);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    DWRITE_TRIMMING t{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> dots;
    dw->CreateEllipsisTrimmingSign(f.Get(), &dots);
    f->SetTrimming(&t, dots.Get());
    return f;
}

// ---- actions ---------------------------------------------------------------

static UINT popup(HMENU m) {
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(wnd);
    UINT r = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, wnd, nullptr);
    DestroyMenu(m);
    return r;
}
static void item(HMENU m, UINT id, const wstring& s, bool check = false) { AppendMenuW(m, MF_STRING | (check ? MF_CHECKED : 0), id, s.c_str()); }
static void line(HMENU m) { AppendMenuW(m, MF_SEPARATOR, 0, nullptr); }

static void chooseDevice(int which) {
    auto list = Engine::devices(which == Engine::Mic);
    HMENU m = CreatePopupMenu();
    item(m, 1, L"Automatic", wantDev[which].empty());
    line(m);
    for (size_t i = 0; i < list.size(); i++)
        if (which == Engine::Cable || !Engine::isCable(list[i].name))      // a cable as mic or headphones would echo
            item(m, (UINT)i + 2, list[i].name, wantDev[which] == list[i].id);
    UINT r = popup(m);
    if (!r) return;
    wantDev[which] = r == 1 ? L"" : list[r - 2].id;
    eng.setDevice(which, wantDev[which]);
    save();
}

static void finishRename(bool keep) {
    if (!renaming) return;
    Clip* c = byId(renaming);
    renaming = 0;
    wchar_t b[128];
    GetWindowTextW(edit, b, 128);
    HWND e = edit;
    edit = nullptr;
    DestroyWindow(e);
    if (keep && c && b[0]) { c->name = b; std::replace(c->name.begin(), c->name.end(), L'\t', L' '); save(); }
    repaint();
}
static void closeDialog() {
    if (!dlg.open) return;
    dlg = {};
    HWND e = edit;
    edit = nullptr;
    DestroyWindow(e);
    SetFocus(wnd);
    repaint();
}
static void saveDialog() {
    wchar_t b[64];
    GetWindowTextW(edit, b, 64);
    wstring name = b;
    std::replace(name.begin(), name.end(), L'\t', L' ');
    while (!name.empty() && name.back() == L' ') name.pop_back();
    while (!name.empty() && name.front() == L' ') name.erase(0, 1);
    bool taken = std::any_of(cats.begin(), cats.end(), [&](auto& c) { return c.id != dlg.cat && !_wcsicmp(c.name.c_str(), name.c_str()); });
    if (name.empty() || taken) {
        dlg.error = taken ? L"You already have a category with that name." : L"Give it a name first.";
        SetFocus(edit);
        repaint();
        return;
    }
    if (Cat* c = catById(dlg.cat)) { c->name = name; c->color = dlg.color; }
    else {
        cats.push_back({nextCat++, name, dlg.color});
        if (Clip* k = byId(dlg.clip)) k->cat = cats.back().id;
    }
    closeDialog();
    save();
}
static void deleteCategory() {                  // the sounds stay, they just lose the label
    for (auto& c : clips) if (c.cat == dlg.cat) c.cat = 0;
    if (filter == dlg.cat) filter = 0;
    std::erase_if(cats, [](auto& c) { return c.id == dlg.cat; });
    closeDialog();
    save();
}
static LRESULT CALLBACK editProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_KEYDOWN && (w == VK_RETURN || w == VK_ESCAPE)) {
        if (!dlg.open) finishRename(w == VK_RETURN);
        else if (w == VK_RETURN) saveDialog();
        else closeDialog();
        return 0;
    }
    if (m == WM_CHAR && (w == VK_RETURN || w == VK_ESCAPE)) return 0;
    if (m == WM_KILLFOCUS && renaming) { finishRename(true); return 0; }
    return DefSubclassProc(h, m, w, l);
}
static void openEdit(D2D1_RECT_F r, const wstring& s, int limit) {
    edit = CreateWindowExW(0, L"EDIT", s.c_str(), WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, (int)(r.left * scale), (int)(r.top * scale),
                           (int)((r.right - r.left) * scale), (int)((r.bottom - r.top) * scale), wnd, nullptr, nullptr, nullptr);
    SendMessageW(edit, EM_LIMITTEXT, limit, 0);
    SendMessageW(edit, WM_SETFONT, (WPARAM)editFont, TRUE);
    SendMessageW(edit, EM_SETSEL, 0, -1);
    SetWindowSubclass(edit, editProc, 0, 0);
}
static D2D1_RECT_F dialogField() { auto r = rDlgEdit(); return D2D1::RectF(r.left + 10, r.top + 7, r.right - 10, r.bottom - 6); }
static void openDialog(int cat, int clip) {
    finishRename(true);
    Cat* c = catById(cat);
    dlg = {true, c ? cat : 0, clip, c ? c->color : PALETTE[cats.size() % 10], L""};
    openEdit(dialogField(), c ? c->name : L"", 30);
    SetFocus(edit);
    hover = {};
    repaint();
}
static void beginRename(int id) {
    auto v = visible();
    for (int i = 0; i < (int)v.size(); i++) if (v[i]->id == id) {
        auto r = rTile(i);                       // bring a half hidden tile fully into view first
        if (r.top < gridTop()) scroll -= gridTop() - r.top;
        if (r.bottom > gridBottom()) scroll += r.bottom - gridBottom();
        scroll = std::clamp(scroll, 0.f, maxScroll(v.size()));
        auto n = parts(rTile(i)).name;
        openEdit(D2D1::RectF(n.left - 2, n.top, n.right, n.bottom), v[i]->name, 100);
        renaming = id;
        SetFocus(edit);
        repaint();
    }
}

static HBITMAP dot(UINT c) {
    int n = GetSystemMetrics(SM_CXMENUCHECK);
    BITMAPINFO bi{{sizeof(BITMAPINFOHEADER), n, n, 1, 32}};
    UINT* px = nullptr;
    HBITMAP b = CreateDIBSection(nullptr, &bi, 0, (void**)&px, nullptr, 0);
    if (!b) return nullptr;
    float mid = (n - 1) / 2.f;
    for (int i = 0; i < n * n; i++) {
        float a = std::clamp(n * .36f - std::hypot(i % n - mid, i / n - mid) + .5f, 0.f, 1.f);
        auto ch = [&](int sh) { return (UINT)(((c >> sh) & 255) * a) << sh; };
        px[i] = (UINT)(a * 255) << 24 | ch(16) | ch(8) | ch(0);
    }
    return b;
}
constexpr UINT M_NOCAT = 50, M_NEWCAT = 51, M_CAT = 100;
static HMENU categoryMenu(const Clip& c, std::vector<HBITMAP>& dots) {
    HMENU m = CreatePopupMenu();
    for (auto& k : cats) {
        item(m, M_CAT + k.id, k.name + (k.id == c.cat ? L"\t\x2713" : L""));
        dots.push_back(dot(k.color));
        MENUITEMINFOW mi{sizeof mi, MIIM_BITMAP};
        mi.hbmpItem = dots.back();
        SetMenuItemInfoW(m, M_CAT + k.id, FALSE, &mi);
    }
    if (!cats.empty()) line(m);
    if (c.cat) item(m, M_NOCAT, L"No category");
    item(m, M_NEWCAT, L"New category\x2026");
    return m;
}
static void pickedCategory(int clip, UINT r) {
    Clip* c = byId(clip);
    if (!c || !r) return;
    if (r == M_NEWCAT) { openDialog(0, clip); return; }
    c->cat = r == M_NOCAT ? 0 : (int)(r - M_CAT);
    save();
    repaint();
}

static void tileMenu(int id) {
    Clip* c = byId(id);
    if (!c) return;
    std::vector<HBITMAP> dots;
    HMENU m = CreatePopupMenu();
    item(m, 1, L"Set hotkey\x2026");
    if (c->key.vk) item(m, 2, L"Clear hotkey");
    item(m, 4, L"Loop", c->loop);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)categoryMenu(*c, dots), L"Category");
    line(m);
    item(m, 5, L"Move to Recycle Bin");
    UINT r = popup(m);
    for (HBITMAP b : dots) DeleteObject(b);
    c = byId(id);
    if (!r || !c) return;
    if (r >= M_NOCAT) { pickedCategory(id, r); return; }
    if (r == 1) { beginCapture(id); return; }
    if (r == 2) { unregisterKeys(); c->key = {}; registerKeys(); }
    if (r == 4) { c->loop = !c->loop; eng.setClip(id, c->vol, c->loop); }
    if (r == 5) {
        eng.stop(id);
        for (int i = 0; i < 60 && eng.holdsFile(id); i++) Sleep(10);
        wstring from = soundsDir + L"\\" + c->file + L'\0';
        SHFILEOPSTRUCTW op{wnd, FO_DELETE, from.c_str(), nullptr, FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI};
        if (SHFileOperationW(&op) || op.fAnyOperationsAborted) { say(L"Could not remove " + c->name + L". Stop it first and try again."); return; }
        unregisterKeys();
        std::erase_if(clips, [&](auto& x) { return x.id == id; });
        registerKeys();
    }
    save();
    repaint();
}

static bool startsWithWindows() { return RegGetValueW(HKEY_CURRENT_USER, RUNKEY, L"Soundboard", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS; }
static void toggleStartup() {
    if (startsWithWindows()) { RegDeleteKeyValueW(HKEY_CURRENT_USER, RUNKEY, L"Soundboard"); return; }
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wstring v = L"\"" + wstring(exe) + L"\" --tray";
    RegSetKeyValueW(HKEY_CURRENT_USER, RUNKEY, L"Soundboard", REG_SZ, v.c_str(), (DWORD)(v.size() + 1) * 2);
}

static void toggleMute() { eng.micMuted = !eng.micMuted; save(); repaint(); }

static void tray(DWORD op, const wchar_t* tip = nullptr) {
    NOTIFYICONDATAW n{sizeof n};
    n.hWnd = wnd;
    n.uID = 1;
    n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | (tip ? NIF_INFO : 0);
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    wcscpy_s(n.szTip, L"Soundboard");
    if (tip) { wcscpy_s(n.szInfoTitle, L"Soundboard is still running"); wcscpy_s(n.szInfo, tip); }
    Shell_NotifyIconW(op, &n);
}
static void showWindow() {
    ShowWindow(wnd, openMaximized ? SW_SHOWMAXIMIZED : IsIconic(wnd) ? SW_RESTORE : SW_SHOW);
    openMaximized = false;
    SetForegroundWindow(wnd);
}
static void mainMenu(bool fromTray) {
    HMENU m = CreatePopupMenu();
    if (fromTray) { item(m, 1, L"Open"); item(m, 2, L"Mute mic", eng.micMuted); item(m, 3, L"Stop all sounds"); }
    else {
        item(m, 4, L"Set \x201cStop all\x201d hotkey\x2026");
        item(m, 5, L"Set \x201cMute mic\x201d hotkey\x2026" + (keyMute.vk ? L"\t" + keyName(keyMute) : L""));
        line(m);
        item(m, 6, L"Play one sound at a time", solo);
        item(m, 7, L"Start with Windows", startsWithWindows());
        item(m, 8, L"Open sounds folder");
        item(m, 10, L"Update link downloader");
    }
    line(m);
    item(m, 9, L"Exit");
    switch (popup(m)) {
        case 1: showWindow(); break;
        case 2: toggleMute(); break;
        case 3: eng.stop(0); break;
        case 4: beginCapture(HK_STOP); break;
        case 5: beginCapture(HK_MUTE); break;
        case 6: solo = !solo; save(); break;
        case 7: toggleStartup(); break;
        case 8: ShellExecuteW(wnd, L"open", soundsDir.c_str(), nullptr, nullptr, SW_SHOW); break;
        case 9: DestroyWindow(wnd); break;
        case 10: updateTool(); break;
    }
}

static void slide(float x) {
    if (drag == Seek || drag == TileVol) {
        auto t = visible();
        for (int i = 0; i < (int)t.size(); i++) if (t[i]->id == dragId) {
            Parts p = parts(rTile(i));
            if (drag == Seek) seekAt = part01(p.seek, x);
            else {
                float v = part01(p.vol, x) * 2;
                t[i]->vol = std::fabs(v - 1) < .06f ? 1 : v;        // 100% sits in the middle
                eng.setClip(dragId, t[i]->vol, t[i]->loop);
            }
        }
        repaint();
        return;
    }
    int i = drag == VolMic ? 0 : drag == VolCable ? 1 : 2;
    auto r = rVol(i);
    float v = std::clamp((x - r.left) / (r.right - r.left), 0.f, 1.f);
    if (i == 0) { v *= 2; if (std::fabs(v - 1) < .05f) v = 1; eng.micVol = v; }   // 100% sits in the middle
    else (i == 1 ? eng.soundVol : eng.phonesVol) = v;
    repaint();
}

static void finishSeek(int id) {
    Clip* c = byId(id);
    PlayState s;
    if (!c) return;
    if (eng.state(id, s)) eng.seek(id, seekAt * (s.len > 0 ? s.len : c->secs));
    else start(*c, seekAt * c->secs);
}

static void click(Hit h) {
    Clip* c = byId(h.id);
    switch (h.k) {
        case Play: if (c) toggle(*c); break;
        case Stop: eng.stop(h.id); repaint(); break;
        case Name: beginRename(h.id); break;
        case Category:
            if (c) {
                std::vector<HBITMAP> dots;
                UINT r = popup(categoryMenu(*c, dots));
                for (HBITMAP b : dots) DeleteObject(b);
                pickedCategory(h.id, r);
            }
            break;
        case Pill:
            if (h.id < 0) openDialog(0, 0);
            else { filter = filter == h.id ? 0 : h.id; scroll = 0; repaint(); }
            break;
        case DlgSave: saveDialog(); break;
        case DlgCancel: closeDialog(); break;
        case DlgDelete: deleteCategory(); break;
        case DlgColor: dlg.color = PALETTE[h.id]; SetFocus(edit); repaint(); break;
        case Add: {
            HMENU m = CreatePopupMenu();
            item(m, 1, L"Choose files\x2026");
            item(m, 2, L"Paste link (YouTube, MyInstants\x2026)\tCtrl+V");
            UINT r = popup(m);
            if (r == 1) browse();
            if (r == 2) fetch(clipboardText());
            break;
        }
        case StopAll: eng.stop(0); break;
        case Menu: mainMenu(false); break;
        case Mute: toggleMute(); break;
        case GetCable: ShellExecuteW(wnd, L"open", L"https://vb-audio.com/Cable/", nullptr, nullptr, SW_SHOW); break;
        case DevCable: chooseDevice(Engine::Cable); break;
        case DevPhones: chooseDevice(Engine::Phones); break;
        case DevMic: chooseDevice(Engine::Mic); break;
        default: break;
    }
}

// Repaint only the meters, and the tiles whose progress bar is moving.
static void repaintPart(D2D1_RECT_F r) {
    RECT p{(LONG)(r.left * scale) - 1, (LONG)(r.top * scale) - 1, (LONG)(r.right * scale) + 2, (LONG)(r.bottom * scale) + 2};
    InvalidateRect(wnd, &p, FALSE);
    UpdateWindow(wnd);
}

static void tick() {
    static int skip = 0;
    if (!focused && ++skip % 4) return;         // left open behind a game: 5 updates a second
    static int wasPlaying = 0;
    const float now[] = {eng.micPeak.exchange(0), eng.peak[0].exchange(0), eng.peak[1].exchange(0)};
    bool dirty = false;
    int playing = 0;
    PlayState st;
    for (auto& c : clips) playing += eng.state(c.id, st) && !st.paused;
    for (int i = 0; i < 3; i++) {
        float v = std::max(now[i], shown[i] * .8f);
        if (v < .001f) v = 0;
        dirty |= std::fabs(v - shown[i]) > .002f;
        shown[i] = v;
    }
    if (!toast.empty() && GetTickCount64() > toastEnd) { toast.clear(); dirty = true; }
    if (playing != wasPlaying) repaint();
    else {
        if (dirty) repaintPart(D2D1::RectF(0, gridBottom(), W, H));
        if (playing) {
            auto v = visible();
            for (int i = 0; i < (int)v.size(); i++) {
                auto r = rTile(i);
                if (r.bottom > gridTop() && r.top < gridBottom() && eng.state(v[i]->id, st) && !st.paused) repaintPart(r);
            }
        }
    }
    wasPlaying = playing;
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    float x = GET_X_LPARAM(l) / scale, y = GET_Y_LPARAM(l) / scale;
    if (m == msgShow && m) { showWindow(); return 0; }
    if (m == msgTaskbar && m) { tray(NIM_ADD); return 0; }
    switch (m) {
        case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); paint(ps.rcPaint); EndPaint(h, &ps); return 0; }
        case WM_ERASEBKGND: return 1;
        case WM_SIZE:
            W = LOWORD(l) / scale; H = HIWORD(l) / scale;
            if (rt) rt->Resize(D2D1::SizeU(LOWORD(l), HIWORD(l)));
            finishRename(true);
            if (dlg.open) { auto r = dialogField(); SetWindowPos(edit, nullptr, (int)(r.left * scale), (int)(r.top * scale), 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE); }
            repaint();
            return 0;
        case WM_SHOWWINDOW:
            // Hidden in the tray: no timer, no drawing surface, just audio and hotkeys.
            if (w) SetTimer(h, 1, 50, nullptr);
            else { KillTimer(h, 1); brush.Reset(); rt.Reset(); }
            break;
        case WM_DPICHANGED: {
            scale = LOWORD(w) / 96.f;
            brush.Reset(); rt.Reset();
            auto r = (RECT*)l;
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_GETMINMAXINFO: ((MINMAXINFO*)l)->ptMinTrackSize = {(LONG)(680 * scale), (LONG)(460 * scale)}; return 0;
        case WM_TIMER: if (!IsIconic(h)) tick(); return 0;
        case WM_ACTIVATE: focused = LOWORD(w) != 0; if (focused) rescan(); else if (capturing) endCapture(); break;
        case WM_LBUTTONDOWN: {
            SetFocus(h);
            Hit t = hitTest(x, y);
            if (capturing) { endCapture(); return 0; }
            if (t.k >= VolCable) { drag = t.k; dragId = t.id; SetCapture(h); slide(x); }
            else click(t);
            if (dlg.open && edit) SetFocus(edit);
            return 0;
        }
        case WM_LBUTTONUP:
            if (drag) {
                Kind k = drag;
                drag = None;
                ReleaseCapture();
                if (k == Seek) finishSeek(dragId); else save();
                repaint();
            }
            return 0;
        case WM_CAPTURECHANGED: drag = None; return 0;
        case WM_RBUTTONUP: {
            Hit t = hitTest(x, y);
            if ((t.k >= Tile && t.k <= Category) || t.k == Seek || t.k == TileVol) tileMenu(t.id);
            else if (t.k == Pill && t.id > 0) openDialog(t.id, 0);
            else if (t.k == StopAll) beginCapture(HK_STOP);
            else if (t.k == Mute) beginCapture(HK_MUTE);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (drag) { slide(x); return 0; }
            Hit t = hitTest(x, y);
            if (!(t == hover)) { hover = t; repaint(); }
            TRACKMOUSEEVENT e{sizeof e, TME_LEAVE, h, 0};
            TrackMouseEvent(&e);
            return 0;
        }
        case WM_MOUSELEAVE: hover = {}; repaint(); return 0;
        case WM_SETCURSOR:
            if (LOWORD(l) == HTCLIENT && (HWND)w == h) { SetCursor(LoadCursorW(nullptr, hover.k == Name ? IDC_IBEAM : hover.k > Tile ? IDC_HAND : IDC_ARROW)); return TRUE; }
            break;
        case WM_MOUSEWHEEL: if (dlg.open) return 0; finishRename(true); scroll -= GET_WHEEL_DELTA_WPARAM(w) / 120.f * 76; repaint(); return 0;
        case WM_KEYDOWN: case WM_SYSKEYDOWN:
            if (capturing) { captureKey((UINT)w); return 0; }
            if (m == WM_KEYDOWN && w == 'V' && GetKeyState(VK_CONTROL) < 0) { fetch(clipboardText()); return 0; }
            if (m == WM_KEYDOWN && w == VK_ESCAPE && !search.empty()) { search.clear(); repaint(); return 0; }
            break;
        case WM_CHAR:
            if (capturing) return 0;
            if (w == VK_BACK) { if (!search.empty()) search.pop_back(); }
            else if (w == VK_RETURN) { auto v = visible(); if (!search.empty() && !v.empty()) toggle(*v[0]); }
            else if (w >= 32 && w != 127 && !(w == ' ' && search.empty())) search += (wchar_t)w;
            scroll = 0;
            repaint();
            return 0;
        case WM_SYSCHAR: if (capturing) return 0; break;
        case WM_CTLCOLOREDIT: {
            static HBRUSH b = CreateSolidBrush(RGB(0x1e, 0x1f, 0x22));
            SetTextColor((HDC)w, RGB(0xe6, 0xe8, 0xeb));
            SetBkColor((HDC)w, RGB(0x1e, 0x1f, 0x22));
            return (LRESULT)b;
        }
        case WM_HOTKEY:
            if (w == HK_STOP) eng.stop(0);
            else if (w == HK_MUTE) toggleMute();
            else if (Clip* c = byId((int)w)) toggle(*c);
            return 0;
        case WM_DROPFILES: {
            std::vector<wstring> f;
            UINT n = DragQueryFileW((HDROP)w, UINT_MAX, nullptr, 0);
            for (UINT i = 0; i < n; i++) {
                wstring s(DragQueryFileW((HDROP)w, i, nullptr, 0), 0);
                DragQueryFileW((HDROP)w, i, s.data(), (UINT)s.size() + 1);
                f.push_back(s);
            }
            DragFinish((HDROP)w);
            import(f);
            return 0;
        }
        case WM_IMPORTED: {
            auto* failed = (wstring*)l;
            importing = false;
            rescan(filter);
            if (failed->empty()) say(w == 1 ? L"Added 1 sound." : L"Added " + std::to_wstring(w) + L" sounds.");
            else say(L"Could not read: " + *failed);
            delete failed;
            return 0;
        }
        case WM_FETCH:
            if (w <= 100) {
                toast = w < 100 ? L"Downloading\x2026 " + std::to_wstring(w) + L"%" : L"Converting to MP3\x2026";
                toastEnd = ~0ull;
                repaint();
                return 0;
            }
            importing = false;
            rescan(filter);
            say(*(wstring*)l);
            if (w == 201) toastEnd += 7000;
            delete (wstring*)l;
            return 0;
        case WM_DURATION: if (Clip* c = byId((int)w)) { c->secs = l > 0 ? l / 1000. : -1; save(); repaint(); } return 0;
        case WM_ENGINE:
            if (w == Engine::PlayFailed) if (Clip* c = byId((int)l))
                say(L"Windows can't play \x201c" + c->name + L"\x201d. Drag the file in here instead, so it gets converted.");
            repaint();
            return 0;
        case WM_TRAY:
            if (l == WM_LBUTTONUP) showWindow();
            else if (l == WM_RBUTTONUP) mainMenu(true);
            return 0;
        case WM_EXITSIZEMOVE: save(); return 0;
        case WM_CLOSE:
            save();
            ShowWindow(h, SW_HIDE);
            if (!toldTray) { toldTray = true; save(); tray(NIM_MODIFY, L"Your mic and hotkeys keep working. Right-click this icon to exit."); }
            return 0;
        case WM_ENDSESSION: if (w) save(); return 0;
        case WM_DESTROY:
            unregisterKeys();
            tray(NIM_DELETE);
            save();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR args, int) {
    msgShow = RegisterWindowMessageW(L"SoundboardShow");
    wchar_t test[32]{};
    if (GetEnvironmentVariableW(L"SOUNDBOARD_TEST", test, 32)) CLASS += test;
    CreateMutexW(nullptr, FALSE, (CLASS + L"SingleInstance").c_str());
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        AllowSetForegroundWindow(ASFW_ANY);
        PostMessageW(FindWindowW(CLASS.c_str(), nullptr), msgShow, 0, 0);
        return 0;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    *PathFindFileNameW(exe) = 0;
    root = exe;
    soundsDir = root + L"sounds";
    CreateDirectoryW(soundsDir.c_str(), nullptr);

    // Dark context menus. Undocumented but stable since Windows 10 1903; skipped if missing.
    if (HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
        if (auto f = (int(WINAPI*)(int))(void*)GetProcAddress(ux, MAKEINTRESOURCEA(135))) f(2);

    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf());
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf());
    if (!d2d || !dw) return 1;
    fTitle = font(17, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    fName = font(14, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    fBody = font(13.5f, DWRITE_FONT_WEIGHT_NORMAL);
    fSmall = font(12.5f, DWRITE_FONT_WEIGHT_NORMAL);
    fIcon = font(15, DWRITE_FONT_WEIGHT_NORMAL, L"Segoe MDL2 Assets");
    fIconSmall = font(12, DWRITE_FONT_WEIGHT_NORMAL, L"Segoe MDL2 Assets");

    msgTaskbar = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = CLASS.c_str();
    RegisterClassExW(&wc);
    scale = GetDpiForSystem() / 96.f;
    load();
    wnd = CreateWindowExW(0, CLASS.c_str(), L"Soundboard", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, (int)(880 * scale), (int)(680 * scale), nullptr, nullptr, inst, nullptr);
    if (savedRect.right) {
        // Windows pulls this back on screen if that monitor is gone. The second call undoes any rescaling
        // from crossing to a monitor with a different zoom level.
        WINDOWPLACEMENT wp{sizeof wp, 0, SW_HIDE, {}, {}, savedRect};
        SetWindowPlacement(wnd, &wp);
        SetWindowPlacement(wnd, &wp);
    }
    scale = GetDpiForWindow(wnd) / 96.f;
    editFont = CreateFontW((int)(-14 * scale), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    BOOL dark = TRUE;
    DwmSetWindowAttribute(wnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    DragAcceptFiles(wnd, TRUE);
    tray(NIM_ADD);

    for (int i = 0; i < 3; i++) eng.setDevice(i, wantDev[i]);
    eng.start(wnd);
    rescan();
    registerKeys();
    if (!wcsstr(args, L"--tray")) showWindow();
    if (!wcsncmp(args, L"http", 4)) fetch(args);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    eng.shutdown();
    return 0;
}
