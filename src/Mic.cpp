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
#pragma comment(lib, "winmm.lib")
#endif

namespace micmod {

namespace {

Config g_config;
State g_state;
LogFn g_logger = nullptr;

std::mutex g_controlMutex;
std::string g_devicePattern;
std::shared_ptr<std::atomic<bool>> g_stopFlag;
std::thread g_thread;

void logMsg(int level, char const* fmt, ...) {
    if (!g_logger) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_logger(level, buf);
}

std::int64_t nowMsImpl() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        clock::now().time_since_epoch()).count();
}

#ifdef _WIN32

// High-pass filter (simple one-pole) to reduce low-frequency noise / room rumble.
struct HpFilter {
    float a = 0.f;
    float prevX = 0.f;
    float prevY = 0.f;
    void setCutoff(float sampleRate, float cutoffHz) {
        float rc = 1.f / (2.f * 3.14159265f * cutoffHz);
        float dt = 1.f / sampleRate;
        a = rc / (rc + dt);
    }
    float process(float x) {
        float y = a * (prevY + x - prevX);
        prevX = x;
        prevY = y;
        return y;
    }
};

void pressVk(int vk) {
    INPUT in[2] = {};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = static_cast<WORD>(vk);
    in[1].type = INPUT_KEYBOARD;
    in[1].ki.wVk = static_cast<WORD>(vk);
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

void holdVk(int vk, int ms) {
    INPUT down = {};
    down.type = INPUT_KEYBOARD;
    down.ki.wVk = static_cast<WORD>(vk);
    SendInput(1, &down, sizeof(INPUT));
    Sleep(static_cast<DWORD>(std::max(1, ms)));
    INPUT up = {};
    up.type = INPUT_KEYBOARD;
    up.ki.wVk = static_cast<WORD>(vk);
    up.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &up, sizeof(INPUT));
}

uint32_t findDeviceId(std::string const& pattern) {
    UINT n = waveInGetNumDevs();
    if (n == 0) return WAVE_MAPPER;
    if (pattern.empty()) return WAVE_MAPPER;

    std::string lower = pattern;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    for (UINT i = 0; i < n; ++i) {
        WAVEINCAPS caps{};
        if (waveInGetDevCaps(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
        std::string name = caps.szPname;
        std::string nameLower = name;
        std::transform(nameLower.begin(), nameLower.end(), nameLower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (nameLower.find(lower) != std::string::npos) {
            logMsg(0, "Selected mic device [%u]: %s", i, name.c_str());
            return i;
        }
    }
    logMsg(1, "Device pattern '%s' not found, using default", pattern.c_str());
    return WAVE_MAPPER;
}

void micThreadMain(std::shared_ptr<std::atomic<bool>> stop, std::string devicePattern) {
    constexpr int SAMPLE_RATE = 16000;
    constexpr int CHANNELS = 1;
    constexpr int BITS = 16;
    constexpr int BLOCK_MS = 20;
    constexpr int BLOCK_SAMPLES = SAMPLE_RATE * BLOCK_MS / 1000;
    constexpr int BLOCK_BYTES = BLOCK_SAMPLES * (BITS / 8) * CHANNELS;
    constexpr int NUM_BUFFERS = 4;

    UINT deviceId = findDeviceId(devicePattern);

    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = CHANNELS;
    fmt.nSamplesPerSec = SAMPLE_RATE;
    fmt.wBitsPerSample = BITS;
    fmt.nBlockAlign = CHANNELS * (BITS / 8);
    fmt.nAvgBytesPerSec = SAMPLE_RATE * fmt.nBlockAlign;

    HWAVEIN hWave = nullptr;
    MMRESULT openRes = waveInOpen(&hWave, deviceId, &fmt, 0, 0, CALLBACK_NULL);
    if (openRes != MMSYSERR_NOERROR) {
        logMsg(2, "waveInOpen failed: %u", openRes);
        g_state.micOpen.store(false);
        return;
    }
    g_state.micOpen.store(true);
    logMsg(0, "Microphone opened (device %u, %d Hz)", deviceId, SAMPLE_RATE);

    std::vector<std::vector<char>> buffers(NUM_BUFFERS, std::vector<char>(BLOCK_BYTES));
    std::vector<WAVEHDR> headers(NUM_BUFFERS);

    for (int i = 0; i < NUM_BUFFERS; ++i) {
        headers[i] = {};
        headers[i].lpData = buffers[i].data();
        headers[i].dwBufferLength = BLOCK_BYTES;
        waveInPrepareHeader(hWave, &headers[i], sizeof(WAVEHDR));
        waveInAddBuffer(hWave, &headers[i], sizeof(WAVEHDR));
    }
    waveInStart(hWave);

    HpFilter hp;
    hp.setCutoff(static_cast<float>(SAMPLE_RATE), 800.f); // high-pass ~800 Hz for key clicks

    float noiseFloor = 0.002f; // linear
    float alphaNoise = 0.05f;  // slow adapt
    std::int64_t lastClick = 0;

    while (!stop->load()) {
        // Find a filled buffer
        bool got = false;
        for (int i = 0; i < NUM_BUFFERS; ++i) {
            if (headers[i].dwFlags & WHDR_DONE) {
                // Process samples
                int16_t const* samples = reinterpret_cast<int16_t const*>(buffers[i].data());
                float sumSq = 0.f;
                for (int s = 0; s < BLOCK_SAMPLES; ++s) {
                    float x = samples[s] / 32768.f;
                    float y = hp.process(x);
                    sumSq += y * y;
                }
                float rms = std::sqrt(sumSq / BLOCK_SAMPLES);
                float levelDb = 20.f * std::log10(std::max(rms, 1e-8f));

                // Update noise floor when quiet
                float ratio = g_config.ratio.load();
                float minLevel = g_config.minLevel.load();
                if (rms < noiseFloor * 1.5f) {
                    noiseFloor = (1.f - alphaNoise) * noiseFloor + alphaNoise * rms;
                }
                float threshold = std::max(noiseFloor * ratio, minLevel);
                float thresholdDb = 20.f * std::log10(std::max(threshold, 1e-8f));
                float floorDb = 20.f * std::log10(std::max(noiseFloor, 1e-8f));

                g_state.levelDb.store(levelDb);
                g_state.floorDb.store(floorDb);
                g_state.thresholdDb.store(thresholdDb);

                auto now = nowMsImpl();
                int cooldown = g_config.cooldownMs.load();
                if (rms >= threshold && (now - lastClick) >= cooldown) {
                    lastClick = now;
                    g_state.lastClickMs.store(now);
                    g_state.clickCount.fetch_add(1);

                    if (g_config.keyMode.load()) {
                        int vk = g_config.vk.load();
                        int hold = g_config.holdMs.load();
                        // Fire-and-forget hold in this thread is ok for keyMode
                        holdVk(vk, hold);
                    }
                    logMsg(0, "CLICK! level=%.1f thr=%.1f", levelDb, thresholdDb);
                }

                // Re-queue buffer
                headers[i].dwFlags = 0;
                headers[i].dwBytesRecorded = 0;
                waveInAddBuffer(hWave, &headers[i], sizeof(WAVEHDR));
                got = true;
                break;
            }
        }
        if (!got) {
            Sleep(2);
        }
    }

    waveInStop(hWave);
    waveInReset(hWave);
    for (int i = 0; i < NUM_BUFFERS; ++i) {
        waveInUnprepareHeader(hWave, &headers[i], sizeof(WAVEHDR));
    }
    waveInClose(hWave);
    g_state.micOpen.store(false);
    logMsg(0, "Microphone closed");
}

#endif // _WIN32

} // anonymous namespace

Config& config() { return g_config; }
State& state() { return g_state; }

std::int64_t nowMs() { return nowMsImpl(); }

int vkFromName(std::string const& name) {
    std::string n = name;
    std::transform(n.begin(), n.end(), n.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (n == "SPACE" || n.empty()) return 0x20;
    if (n == "UP") return VK_UP;
    if (n == "DOWN") return VK_DOWN;
    if (n == "LEFT") return VK_LEFT;
    if (n == "RIGHT") return VK_RIGHT;
    if (n == "ENTER" || n == "RETURN") return VK_RETURN;
    if (n == "TAB") return VK_TAB;
    if (n == "SHIFT") return VK_SHIFT;
    if (n == "CTRL" || n == "CONTROL") return VK_CONTROL;
    if (n.size() == 1 && n[0] >= 'A' && n[0] <= 'Z') return n[0];
    if (n.size() == 1 && n[0] >= '0' && n[0] <= '9') return n[0];
    if (n.size() >= 2 && n[0] == 'F') {
        int f = std::atoi(n.c_str() + 1);
        if (f >= 1 && f <= 12) return VK_F1 + (f - 1);
    }
    return 0x20; // Space fallback
}

void setLogger(LogFn fn) { g_logger = fn; }

std::vector<std::string> listDevices() {
    std::vector<std::string> out;
#ifdef _WIN32
    UINT n = waveInGetNumDevs();
    for (UINT i = 0; i < n; ++i) {
        WAVEINCAPS caps{};
        if (waveInGetDevCaps(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            out.emplace_back(caps.szPname);
        }
    }
#endif
    return out;
}

void start(std::string const& devicePattern) {
#ifdef _WIN32
    std::lock_guard<std::mutex> lock(g_controlMutex);
    if (g_stopFlag && !g_stopFlag->load()) {
        // already running - restart if pattern changed
        if (g_devicePattern == devicePattern) return;
        g_stopFlag->store(true);
        if (g_thread.joinable()) g_thread.join();
    }
    g_devicePattern = devicePattern;
    g_stopFlag = std::make_shared<std::atomic<bool>>(false);
    g_thread = std::thread(micThreadMain, g_stopFlag, devicePattern);
#else
    (void)devicePattern;
    logMsg(2, "Mic Keypress only supports Windows");
#endif
}

void stop() {
#ifdef _WIN32
    std::lock_guard<std::mutex> lock(g_controlMutex);
    if (g_stopFlag) {
        g_stopFlag->store(true);
        if (g_thread.joinable()) g_thread.join();
        g_stopFlag.reset();
    }
#endif
}

bool isRunning() {
    std::lock_guard<std::mutex> lock(g_controlMutex);
    return g_stopFlag && !g_stopFlag->load();
}

std::string activeDevicePattern() {
    std::lock_guard<std::mutex> lock(g_controlMutex);
    return g_devicePattern;
}

}  // namespace micmod
