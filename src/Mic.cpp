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

#include "ClickDetector.hpp"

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
std::atomic<std::int64_t> g_lastFailMs{0};  // когда микрофон не открылся (пауза перед повтором)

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

void sendKey(int vk, bool down) {
    INPUT in = {};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = static_cast<WORD>(vk);
    if (!down) in.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(INPUT));
}

UINT findDeviceId(std::string const& pattern) {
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

// Драйвер ставит WHDR_DONE из другого потока, поэтому читаем через volatile.
bool isDone(WAVEHDR const& h) {
    return (*reinterpret_cast<volatile DWORD const*>(&h.dwFlags) & WHDR_DONE) != 0;
}

void micThreadMain(std::shared_ptr<std::atomic<bool>> stop, std::string devicePattern) {
    constexpr int NUM_BUFFERS = 16;
    constexpr int BLOCK_MS = 5;  // маленькие блоки = маленькая задержка
    constexpr int kRates[] = {48000, 44100, 16000};

    auto fail = [&]() {
        g_state.micOpen.store(false);
        g_lastFailMs.store(nowMsImpl());
        stop->store(true);  // isRunning() станет false, мод попробует снова через паузу
    };

    UINT deviceId = findDeviceId(devicePattern);

    // Событие: Windows будит поток, как только заполнен очередной блок (без опроса через Sleep).
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ev) {
        logMsg(2, "CreateEvent failed");
        fail();
        return;
    }

    // Чем выше частота, тем лучше слышен щелчок: пробуем 48, 44.1 и 16 кГц.
    HWAVEIN hWave = nullptr;
    int rate = 0;
    MMRESULT openRes = MMSYSERR_ERROR;
    for (int r : kRates) {
        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_PCM;
        fmt.nChannels = 1;
        fmt.nSamplesPerSec = static_cast<DWORD>(r);
        fmt.wBitsPerSample = 16;
        fmt.nBlockAlign = 2;
        fmt.nAvgBytesPerSec = static_cast<DWORD>(r) * 2;
        openRes = waveInOpen(&hWave, deviceId, &fmt, reinterpret_cast<DWORD_PTR>(ev), 0, CALLBACK_EVENT);
        if (openRes == MMSYSERR_NOERROR) {
            rate = r;
            break;
        }
        logMsg(1, "waveInOpen at %d Hz failed: %u", r, static_cast<unsigned>(openRes));
        hWave = nullptr;
    }
    if (openRes != MMSYSERR_NOERROR) {
        logMsg(2, "Could not open the microphone (check Windows privacy settings for the microphone)");
        CloseHandle(ev);
        fail();
        return;
    }
    g_state.micOpen.store(true);
    logMsg(0, "Microphone opened (device %u, %d Hz, %d ms blocks)", deviceId, rate, BLOCK_MS);

    const int blockSamples = rate * BLOCK_MS / 1000;
    const int blockBytes = blockSamples * 2;
    std::vector<std::vector<std::int16_t>> buffers(NUM_BUFFERS, std::vector<std::int16_t>(blockSamples));
    std::vector<WAVEHDR> headers(NUM_BUFFERS);

    bool ok = true;
    int prepared = 0;
    for (int i = 0; i < NUM_BUFFERS && ok; ++i) {
        headers[i] = {};
        headers[i].lpData = reinterpret_cast<LPSTR>(buffers[i].data());
        headers[i].dwBufferLength = static_cast<DWORD>(blockBytes);
        if (waveInPrepareHeader(hWave, &headers[i], sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            logMsg(2, "waveInPrepareHeader failed");
            ok = false;
            break;
        }
        ++prepared;
        if (waveInAddBuffer(hWave, &headers[i], sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            logMsg(2, "waveInAddBuffer failed");
            ok = false;
        }
    }
    if (ok && waveInStart(hWave) != MMSYSERR_NOERROR) {
        logMsg(2, "waveInStart failed");
        ok = false;
    }
    if (!ok) fail();

    ClickDetector det(static_cast<float>(rate));
    std::vector<float> fbuf(blockSamples);

    // Клавиша Windows: нажали при щелчке, отпустим по таймеру (без Sleep, звук не пропадает).
    bool keyDown = false;
    int keyVk = 0;
    std::int64_t keyReleaseAt = 0;

    auto onClick = [&](float peakDb, float thrDb) {
        auto now = nowMsImpl();
        g_state.lastClickMs.store(now);
        g_state.clickCount.fetch_add(1);

        if (g_config.keyMode.load()) {
            int hold = g_config.holdMs.load();
            if (keyDown) {
                if (g_config.extendHold.load()) keyReleaseAt = now + hold;
            } else {
                keyVk = g_config.vk.load();
                sendKey(keyVk, true);
                keyDown = true;
                keyReleaseAt = now + hold;
            }
        }
        logMsg(0, "CLICK! peak=%.1f dB thr=%.1f dB", peakDb, thrDb);
    };

    int next = 0;  // блоки обрабатываем строго по порядку очереди
    int addFailures = 0;

    while (ok && !stop->load()) {
        WaitForSingleObject(ev, 5);  // 5 мс: и сигнал о данных, и таймер отпускания клавиши

        DetectorParams p;
        p.ratio = g_config.ratio.load();
        p.minLevel = g_config.minLevel.load();
        p.sharpness = g_config.sharpness.load();
        p.cooldownMs = g_config.cooldownMs.load();
        p.filterHz = static_cast<float>(g_config.filterHz.load());
        p.voiceFilter = g_config.voiceFilter.load();

        for (int guard = 0; guard < NUM_BUFFERS && isDone(headers[next]); ++guard) {
            WAVEHDR& h = headers[next];
            int n = std::min(blockSamples, static_cast<int>(h.dwBytesRecorded / 2));
            for (int i = 0; i < n; ++i) fbuf[i] = buffers[next][i] / 32768.f;
            auto rejectedBefore = det.rejectedCount();
            det.process(fbuf.data(), n, p, onClick);
            if (det.rejectedCount() != rejectedBefore) g_state.lastRejectMs.store(nowMsImpl());

            // Важно: флаги не трогаем (WHDR_PREPARED должен остаться), иначе Windows вернёт WAVERR_UNPREPARED.
            h.dwBytesRecorded = 0;
            MMRESULT r = waveInAddBuffer(hWave, &h, sizeof(WAVEHDR));
            if (r != MMSYSERR_NOERROR && addFailures++ < 3) {
                logMsg(2, "waveInAddBuffer failed: %u", static_cast<unsigned>(r));
            }
            next = (next + 1) % NUM_BUFFERS;
        }

        g_state.levelDb.store(det.levelDb());
        g_state.floorDb.store(det.floorDb());
        g_state.thresholdDb.store(det.thresholdDb());

        if (keyDown && nowMsImpl() >= keyReleaseAt) {
            sendKey(keyVk, false);
            keyDown = false;
        }
    }

    if (keyDown) sendKey(keyVk, false);
    waveInStop(hWave);
    waveInReset(hWave);
    for (int i = 0; i < prepared; ++i) {
        waveInUnprepareHeader(hWave, &headers[i], sizeof(WAVEHDR));
    }
    waveInClose(hWave);
    CloseHandle(ev);
    g_state.micOpen.store(false);
    logMsg(0, "Microphone closed");
}

#endif // _WIN32

} // anonymous namespace

Config& config() { return g_config; }
State& state() { return g_state; }

std::int64_t nowMs() { return nowMsImpl(); }

int vkFromName(std::string const& name) {
    // Коды виртуальных клавиш Windows записаны числами, чтобы файл не зависел от windows.h.
    std::string n = name;
    std::transform(n.begin(), n.end(), n.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (n == "SPACE" || n.empty()) return 0x20;
    if (n == "UP") return 0x26;
    if (n == "DOWN") return 0x28;
    if (n == "LEFT") return 0x25;
    if (n == "RIGHT") return 0x27;
    if (n == "ENTER" || n == "RETURN") return 0x0D;
    if (n == "TAB") return 0x09;
    if (n == "SHIFT") return 0x10;
    if (n == "CTRL" || n == "CONTROL") return 0x11;
    if (n.size() == 1 && n[0] >= 'A' && n[0] <= 'Z') return n[0];
    if (n.size() == 1 && n[0] >= '0' && n[0] <= '9') return n[0];
    if (n.size() >= 2 && n[0] == 'F') {
        int f = std::atoi(n.c_str() + 1);
        if (f >= 1 && f <= 12) return 0x70 + (f - 1);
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
    } else {
        // Поток мог завершиться сам (микрофон не открылся): повторяем не чаще раза в 3 с.
        auto failed = g_lastFailMs.load();
        if (failed != 0 && nowMsImpl() - failed < 3000) return;
    }
    if (g_thread.joinable()) g_thread.join();  // завершившийся поток нужно join-нуть до нового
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
