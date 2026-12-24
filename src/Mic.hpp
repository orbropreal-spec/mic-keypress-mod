#pragma once

// Платформо-нейтральный интерфейс «слушателя микрофона».
// Здесь нет ни Geode, ни windows.h — это упрощает сборку и проверку.

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace micmod {

// Снимок настроек: пишет главный поток, читает поток микрофона.
struct Config {
    std::atomic<float> ratio{2.5f};        // порог = фон * ratio
    std::atomic<float> minLevel{0.0008f};  // абсолютный минимум (линейный RMS 1-мс кадра, 0..1)
    std::atomic<float> sharpness{1.6f};    // насколько громче, чем 3..9 мс назад (<=1 = выкл.)
    std::atomic<int> filterHz{1200};       // фильтр высоких частот
    std::atomic<int> voiceFilter{60};      // строгость фильтра голоса 0..100 (0 = выкл.)
    std::atomic<int> cooldownMs{130};      // «мёртвое время» после срабатывания
    std::atomic<int> holdMs{100};          // сколько держать кнопку
    std::atomic<bool> extendHold{true};    // новый щелчок продлевает удержание
    std::atomic<bool> keyMode{false};      // true: нажимать клавишу Windows из потока микрофона
    std::atomic<int> vk{0x20};             // виртуальный код клавиши для keyMode
};

// Результаты работы: пишет поток микрофона, читает главный поток.
struct State {
    std::atomic<bool> micOpen{false};
    std::atomic<float> levelDb{-90.f};      // пик громкости за ~100 мс после фильтра (дБ)
    std::atomic<float> floorDb{-90.f};      // оценка шума (дБ)
    std::atomic<float> thresholdDb{-90.f};  // текущий порог (дБ)
    std::atomic<std::uint32_t> clickCount{0};
    std::atomic<std::int64_t> lastClickMs{0};
    std::atomic<std::int64_t> lastRejectMs{0};  // когда звук отброшен как «не клавиша»
};

Config& config();
State& state();

// Запустить / остановить слушателя. devicePattern — часть названия
// микрофона (без учёта регистра); пустая строка = устройство по умолчанию.
void start(std::string const& devicePattern);
void stop();
bool isRunning();
std::string activeDevicePattern();
std::vector<std::string> listDevices();

// Монотонные миллисекунды (steady_clock).
std::int64_t nowMs();

// "Space", "Up", "Z", "7" -> код виртуальной клавиши. Неизвестное -> Space.
int vkFromName(std::string const& name);

// Логгер: level 0 = info, 1 = warn, 2 = error.
using LogFn = void (*)(int level, char const* message);
void setLogger(LogFn fn);

}  // namespace micmod
