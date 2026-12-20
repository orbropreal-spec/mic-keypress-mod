#include "Mic.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#endif

namespace micmod {

namespace {

Config g_config;
State g_state;
LogFn g_log = nullptr;

std::mutex g_controlMutex;
std::shared_ptr<std::atomic<bool>> g_stopFlag;  // не null и false => слушатель работает
std::string g_devicePattern;

void say(int level, char const* fmt, ...) {
    if (!g_log) return;
    char buf[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    g_log(level, buf);
}

std::string lowerCopy(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trimCopy(std::string const& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

}  // namespace

Config& config() { return g_config; }
State& state() { return g_state; }

void setLogger(LogFn fn) { g_log = fn; }

std::int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

int vkFromName(std::string const& name) {
    std::string s = lowerCopy(trimCopy(name));
    struct Named {
        char const* name;
        int vk;
    };
    static Named const table[] = {
        {"space", 0x20}, {"up", 0x26},    {"down", 0x28},  {"left", 0x25},
        {"right", 0x27}, {"enter", 0x0D}, {"return", 0x0D}, {"tab", 0x09},
        {"shift", 0x10}, {"ctrl", 0x11},  {"control", 0x11}, {"backspace", 0x08},
    };
    for (auto const& n : table) {
        if (s == n.name) return n.vk;
    }
    if (s.size() == 1) {
        char c = s[0];
        if (c >= 'a' && c <= 'z') return 'A' + (c - 'a');
        if (c >= '0' && c <= '9') return c;
    }
    if (s.size() >= 2 && s.size() <= 3 && s[0] == 'f') {
        int n = std::atoi(s.c_str() + 1);
        if (n >= 1 && n <= 12) return 0x70 + (n - 1);
    }
    return 0x20;  // Space
}

#ifdef _WIN32

namespace {

constexpr int kRate = 44100;   // Гц, 16 бит, моно
constexpr int kBlock = 256;    // отсчётов в блоке (~5.8 мс)
constexpr int kBuffers = 8;

std::string toUtf8(wchar_t const* w) {
    int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), len, nullptr, nullptr);
    return out;
}

bool isExtendedKey(int vk) {
    switch (vk) {
        case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
        case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END:
        case VK_PRIOR: case VK_NEXT: case VK_RCONTROL: case VK_RMENU:
            return true;
        default:
            return false;
    }
}

bool gameIsForeground() {
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    return pid == GetCurrentProcessId();
}

void sendKey(int vk, bool down) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    UINT scan = MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
    if (scan != 0) {
        in.ki.wScan = static_cast<WORD>(scan);
        in.ki.dwFlags = KEYEVENTF_SCANCODE;
        if (isExtendedKey(vk)) in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    } else {
        in.ki.wVk = static_cast<WORD>(vk);
    }
    if (!down) in.ki.dwFlags |= KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(INPUT));
}

// Нажимает настоящую клавишу Windows и отпускает её через holdMs.
// Работает только пока окно GD в фокусе — чтобы клавиша не улетела в другую программу.
struct KeyPresser {
    bool down = false;
    int vk = 0;
    std::int64_t releaseAt = 0;

    void press(int key, int holdMs, bool extend) {
        std::int64_t now = nowMs();
        if (down) {
            if (extend) releaseAt = now + holdMs;
            return;
        }
        if (!gameIsForeground()) return;
        vk = key;
        sendKey(vk, true);
        down = true;
        releaseAt = now + holdMs;
    }
    void tick() {
        if (down && nowMs() >= releaseAt) {
            sendKey(vk, false);
            down = false;
        }
    }
    void releaseAll() {
        if (down) {
            sendKey(vk, false);
            down = false;
        }
    }
};

// Ищет «щелчок клавиши»: резкий всплеск высоких частот на фоне тишины.
struct Detector {
    // Два каскада фильтра высоких частот (~1.5 кГц): убирают голос, гул и стук по столу.
    float a = 0.82f;
    float px1 = 0.f, py1 = 0.f, px2 = 0.f, py2 = 0.f;

    float floorRms = 0.f;   // оценка шума
    int warm = 0;           // блоков прогрева (первые ~0.25 с идёт усреднение шума)
    float prevRms = 0.f;
    double streamMs = 0.0;  // время по числу обработанных отсчётов
    double lastTrigMs = -1e9;
    float lastTrigLevel = 0.f;

    void process(short const* s, int n, KeyPresser& keys) {
        if (n <= 0) return;
        Config& cfg = g_config;
        State& st = g_state;

        float sum = 0.f;
        for (int i = 0; i < n; ++i) {
            float v = static_cast<float>(s[i]) * (1.f / 32768.f);
            float y1 = a * (py1 + v - px1);
            px1 = v;
            py1 = y1;
            float y2 = a * (py2 + y1 - px2);
            px2 = y1;
            py2 = y2;
            sum += y2 * y2;
        }
        float rms = std::sqrt(sum / static_cast<float>(n));
        streamMs += n * 1000.0 / kRate;

        int cooldown = cfg.cooldownMs.load();
        double since = streamMs - lastTrigMs;

        // Шум: быстро следуем за тишиной, медленно ползём вверх при постоянном фоне.
        constexpr int kWarmBlocks = 40;
        if (warm < kWarmBlocks) {
            floorRms += (rms - floorRms) / static_cast<float>(warm + 1);
            ++warm;
        } else if (since > cooldown) {
            float g = (rms < floorRms * 2.0f) ? 0.02f : 0.0004f;
            floorRms += (rms - floorRms) * g;
        }
        floorRms = (std::max)(floorRms, 1e-5f);

        float thr = (std::max)(cfg.minLevel.load(), floorRms * cfg.ratio.load());
        // Звук отпускания клавиши тише нажатия: сразу после щелчка порог выше и плавно падает.
        if (lastTrigLevel > 0.f && since < 600.0) {
            float guard = lastTrigLevel * 0.8f * std::exp(-static_cast<float>(since) / 220.f);
            thr = (std::max)(thr, guard);
        }

        bool onset = rms > thr && prevRms <= thr;
        if (warm >= kWarmBlocks && onset && since >= cooldown) {
            lastTrigMs = streamMs;
            lastTrigLevel = rms;
            st.clickCount.fetch_add(1);
            st.lastClickMs.store(nowMs());
            if (cfg.keyMode.load()) {
                keys.press(cfg.vk.load(), cfg.holdMs.load(), cfg.extendHold.load());
            }
        }
        prevRms = rms;

        auto toDb = [](float v) { return 20.f * std::log10((std::max)(v, 1e-6f)); };
        st.levelDb.store(toDb(rms));
        st.floorDb.store(toDb(floorRms));
        st.thresholdDb.store(toDb(thr));
    }
};

UINT pickDevice(std::string const& pattern, std::string& nameOut) {
    UINT count = waveInGetNumDevs();
    std::string want = lowerCopy(pattern);
    if (!want.empty()) {
        for (UINT i = 0; i < count; ++i) {
            WAVEINCAPSW caps{};
            if (waveInGetDevCapsW(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
            std::string name = toUtf8(caps.szPname);
            if (lowerCopy(name).find(want) != std::string::npos) {
                nameOut = name;
                return i;
            }
        }
        say(1, "Microphone matching \"%s\" not found, using the default one", pattern.c_str());
    }
    nameOut = "default microphone";
    return WAVE_MAPPER;
}

// Одна сессия записи. Возвращает управление, когда нас остановили
// или когда устройство перестало присылать звук.
void runSession(std::atomic<bool> const& stop, std::string const& pattern) {
    std::string devName;
    UINT dev = pickDevice(pattern, devName);

    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ev) return;

    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 1;
    fmt.nSamplesPerSec = kRate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 2;
    fmt.nAvgBytesPerSec = kRate * 2;

    HWAVEIN h = nullptr;
    MMRESULT r = waveInOpen(&h, dev, &fmt, reinterpret_cast<DWORD_PTR>(ev), 0, CALLBACK_EVENT);
    if (r != MMSYSERR_NOERROR) {
        wchar_t err[256] = L"";
        waveInGetErrorTextW(r, err, 256);
        say(2, "Cannot open microphone (%s): %s", devName.c_str(), toUtf8(err).c_str());
        CloseHandle(ev);
        return;
    }

    std::vector<std::vector<short>> data(kBuffers, std::vector<short>(kBlock));
    WAVEHDR hdr[kBuffers] = {};
    for (int i = 0; i < kBuffers; ++i) {
        hdr[i].lpData = reinterpret_cast<LPSTR>(data[i].data());
        hdr[i].dwBufferLength = kBlock * sizeof(short);
        waveInPrepareHeader(h, &hdr[i], sizeof(WAVEHDR));
        waveInAddBuffer(h, &hdr[i], sizeof(WAVEHDR));
    }
    waveInStart(h);
    g_state.micOpen.store(true);
    say(0, "Listening to: %s", devName.c_str());

    Detector det;
    KeyPresser keys;
    int next = 0;
    auto lastData = std::chrono::steady_clock::now();

    while (!stop.load()) {
        WaitForSingleObject(ev, 10);
        keys.tick();

        bool got = false;
        while (hdr[next].dwFlags & WHDR_DONE) {
            got = true;
            det.process(data[next].data(), static_cast<int>(hdr[next].dwBytesRecorded / sizeof(short)), keys);
            keys.tick();
            waveInAddBuffer(h, &hdr[next], sizeof(WAVEHDR));
            next = (next + 1) % kBuffers;
        }

        auto now = std::chrono::steady_clock::now();
        if (got) {
            lastData = now;
        } else if (now - lastData > std::chrono::seconds(3)) {
            say(1, "Microphone stopped delivering audio, reopening");
            break;
        }
    }

    keys.releaseAll();
    waveInStop(h);
    waveInReset(h);
    for (int i = 0; i < kBuffers; ++i) waveInUnprepareHeader(h, &hdr[i], sizeof(WAVEHDR));
    waveInClose(h);
    CloseHandle(ev);
    g_state.micOpen.store(false);
}

void workerMain(std::shared_ptr<std::atomic<bool>> stop, std::string pattern) {
    timeBeginPeriod(1);
    while (!stop->load()) {
        runSession(*stop, pattern);
        g_state.micOpen.store(false);
        for (int i = 0; i < 20 && !stop->load(); ++i) Sleep(100);  // повтор через ~2 с
    }
    timeEndPeriod(1);
}

}  // namespace

std::vector<std::string> listDevices() {
    std::vector<std::string> out;
    UINT count = waveInGetNumDevs();
    for (UINT i = 0; i < count; ++i) {
        WAVEINCAPSW caps{};
        if (waveInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            out.push_back(toUtf8(caps.szPname));
        }
    }
    return out;
}

void start(std::string const& devicePattern) {
    std::lock_guard<std::mutex> lock(g_controlMutex);
    if (g_stopFlag) g_stopFlag->store(true);
    g_stopFlag = std::make_shared<std::atomic<bool>>(false);
    g_devicePattern = devicePattern;
    std::thread(workerMain, g_stopFlag, devicePattern).detach();
}

void stop() {
    std::lock_guard<std::mutex> lock(g_controlMutex);
    if (g_stopFlag) g_stopFlag->store(true);
    g_stopFlag.reset();
    g_devicePattern.clear();
}

#else  // не Windows: мод работает только на Windows

std::vector<std::string> listDevices() { return {}; }

void start(std::string const&) {
    std::lock_guard<std::mutex> lock(g_controlMutex);
    g_stopFlag = std::make_shared<std::atomic<bool>>(false);
    say(2, "Microphone listening is only implemented for Windows");
}

void stop() {
    std::lock_guard<std::mutex> lock(g_controlMutex);
    g_stopFlag.reset();
}

#endif

bool isRunning() {
    std::lock_guard<std::mutex> lock(g_controlMutex);
    return g_stopFlag && !g_stopFlag->load();
}

std::string activeDevicePattern() {
    std::lock_guard<std::mutex> lock(g_controlMutex);
    return g_devicePattern;
}

}  // namespace micmod
