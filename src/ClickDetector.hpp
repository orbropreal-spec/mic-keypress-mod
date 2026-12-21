#pragma once

// Детектор щелчков клавиши. Платформо-нейтральный: нет ни Geode, ни windows.h, ни часов —
// время считается в кадрах, поэтому детектор можно проверять офлайн (см. tests/).
//
// Как это работает:
//   сэмплы -> фильтр высоких частот (Баттерворт 4-го порядка) -> кадры по 1 мс (RMS)
//   фон        = медиана уровней кадров 8..63 мс назад (щелчки и всплески на неё не влияют)
//   порог      = max(фон * ratio, minLevel)
//   щелчок     = уровень >= порог
//                И уровень >= sharpness * (максимум за 3..9 мс назад)   <- резкий фронт: не речь и не музыка
//                И прошла пауза cooldown после прошлого щелчка
//                И через confirmMs звук затух (щелчок короткий, а голос и музыка держатся)
//
// Почему 1 мс, а не 20 мс: щелчок клавиши длится 1-5 мс. В 20-миллисекундном блоке его энергия
// разбавляется в разы, и тихие щелчки пропадают. Фон по медиане адаптируется и вверх, и вниз,
// поэтому рост шума (вентилятор, музыка) не приводит к постоянным ложным срабатываниям.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace micmod {

struct DetectorParams {
    float ratio = 4.f;          // щелчок должен быть громче фона в ratio раз
    float minLevel = 0.0025f;   // абсолютный минимум (линейный RMS 1-мс кадра после фильтра)
    float sharpness = 2.5f;     // и громче, чем 3..9 мс назад, в sharpness раз (<=1 = проверка выключена)
    int cooldownMs = 130;       // пауза после щелчка: нажатие и отпускание щёлкают оба
    float filterHz = 1500.f;    // частота среза фильтра высоких частот
    int confirmMs = 6;          // проверка затухания: ждём столько мс после фронта (0 = выкл., быстрее)
};

class ClickDetector {
public:
    explicit ClickDetector(float sampleRate = 48000.f) { reset(sampleRate); }

    void reset(float sampleRate) {
        fs_ = std::max(sampleRate, 4000.f);
        frameLen_ = std::max(8, static_cast<int>(std::lround(fs_ / 1000.f)));
        frameMs_ = 1000.0 * frameLen_ / fs_;
        hist_.fill(0.f);
        head_ = 0;
        inFrame_ = 0;
        accum_ = 0.0;
        timeMs_ = 0.0;
        lastClickMs_ = -1e9;
        warm_ = 0;
        pending_ = false;
        peak_ = 0.f;
        floor_ = kMinFloor;
        thr_ = 0.f;
        curHz_ = -1.f;
        designFilter(1500.f);
    }

    // Подать блок сэмплов (-1..1). onClick(levelDb, thresholdDb) вызывается на каждый найденный щелчок.
    // Возвращает число щелчков в этом блоке.
    template <class OnClick>
    int process(float const* x, int n, DetectorParams const& p, OnClick&& onClick) {
        designFilter(p.filterHz);
        int clicks = 0;
        for (int i = 0; i < n; ++i) {
            float y = hp2_.process(hp1_.process(x[i]));
            accum_ += static_cast<double>(y) * y;
            if (++inFrame_ >= frameLen_) {
                float level = std::sqrt(static_cast<float>(accum_ / frameLen_));
                accum_ = 0.0;
                inFrame_ = 0;
                if (step(level, p)) {
                    ++clicks;
                    onClick(toDb(fireLevel_), toDb(thr_));
                }
            }
        }
        return clicks;
    }

    // Для индикатора: пик за последние ~100 мс, фон и порог (дБ).
    float levelDb() const { return toDb(peak_); }
    float floorDb() const { return toDb(floor_); }
    float thresholdDb() const { return toDb(thr_); }

    static float toDb(float lin) { return 20.f * std::log10(std::max(lin, 1e-8f)); }

private:
    static constexpr int kHist = 64;          // длина истории, кадров (мс)
    static constexpr int kRefFrom = 2;        // «до щелчка»: кадры 3..9 мс назад
    static constexpr int kRefTo = 8;
    static constexpr int kFloorFrom = 7;      // фон: кадры 8..64 мс назад
    static constexpr int kWarmFrames = 320;   // после старта 0.3 с не срабатываем (щелчок открытия микрофона)
    static constexpr float kMinFloor = 1e-6f;
    static constexpr float kPeakDecay = 0.977f;  // ~ -20 дБ за 100 мс
    static constexpr float kDecayRatio = 0.6f;   // «хвост» должен быть не выше 60% пика (-4.4 дБ)

    struct Biquad {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;

        // RBJ high-pass
        void highpass(double fs, double fc, double q) {
            double w0 = 2.0 * 3.14159265358979323846 * fc / fs;
            double cw = std::cos(w0);
            double alpha = std::sin(w0) / (2.0 * q);
            double a0 = 1.0 + alpha;
            b0 = (1.0 + cw) / 2.0 / a0;
            b1 = -(1.0 + cw) / a0;
            b2 = (1.0 + cw) / 2.0 / a0;
            a1 = -2.0 * cw / a0;
            a2 = (1.0 - alpha) / a0;
        }
        float process(float x) {
            double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1; x1 = x;
            y2 = y1; y1 = y;
            return static_cast<float>(y);
        }
    };

    void designFilter(float hz) {
        hz = std::clamp(hz, 100.f, 0.45f * fs_);
        if (std::fabs(hz - curHz_) < 0.5f) return;
        curHz_ = hz;
        // Баттерворт 4-го порядка = два звена с этими добротностями
        hp1_.highpass(fs_, hz, 0.5411961);
        hp2_.highpass(fs_, hz, 1.3065630);
    }

    int confirmFrames(int confirmMs) const {
        if (confirmMs <= 0) return 0;
        return std::max(4, static_cast<int>(std::lround(confirmMs / frameMs_)));
    }

    float at(int age) const { return hist_[(head_ + kHist - age) % kHist]; }

    bool step(float level, DetectorParams const& p) {
        peak_ = std::max(level, peak_ * kPeakDecay);

        // Фон: медиана кадров 8..64 мс назад. Свежие кадры (где может быть начало щелчка) не берём.
        float tmp[kHist];
        int n = 0;
        for (int a = kFloorFrom; a < kHist; ++a) tmp[n++] = at(a);
        std::nth_element(tmp, tmp + n / 2, tmp + n);
        float floor = std::max(tmp[n / 2], kMinFloor);

        float ref = 0.f;
        for (int a = kRefFrom; a <= kRefTo; ++a) ref = std::max(ref, at(a));

        float thr = std::max(floor * p.ratio, p.minLevel);
        floor_ = floor;
        thr_ = thr;

        bool fire = false;
        if (warm_ < kWarmFrames) {
            ++warm_;
        } else if (pending_) {
            // Кандидат найден: ждём confirmMs и смотрим, затух ли звук.
            ++pendFrames_;
            if (pendFrames_ <= pendPeakUntil_) pendPeak_ = std::max(pendPeak_, level);
            if (pendFrames_ >= pendConfirm_) {
                float tail = (level + at(0) + at(1)) / 3.f;
                pending_ = false;
                if (tail <= kDecayRatio * pendPeak_) {
                    fire = true;
                    fireLevel_ = pendPeak_;
                } else {
                    lastClickMs_ = prevClickMs_;  // это был не щелчок: пауза не нужна
                }
            }
        } else {
            bool loud = level >= thr;
            bool sharp = p.sharpness <= 1.01f || level >= p.sharpness * std::max(ref, floor);
            bool ready = (timeMs_ - lastClickMs_) >= static_cast<double>(p.cooldownMs);
            if (loud && sharp && ready) {
                prevClickMs_ = lastClickMs_;
                lastClickMs_ = timeMs_;  // пауза считается от начала щелчка
                int cf = confirmFrames(p.confirmMs);
                if (cf == 0) {
                    fire = true;
                    fireLevel_ = level;
                } else {
                    pending_ = true;
                    pendFrames_ = 0;
                    pendConfirm_ = cf;
                    pendPeakUntil_ = cf - 3;  // пик ищем в начале, «хвост» берём из последних 3 кадров
                    pendPeak_ = level;
                }
            }
        }

        head_ = (head_ + 1) % kHist;
        hist_[head_] = level;
        timeMs_ += frameMs_;
        return fire;
    }

    float fs_ = 48000.f;
    int frameLen_ = 48;
    double frameMs_ = 1.0;

    Biquad hp1_, hp2_;
    float curHz_ = -1.f;

    std::array<float, kHist> hist_{};
    int head_ = 0;
    int inFrame_ = 0;
    double accum_ = 0.0;

    double timeMs_ = 0.0;
    double lastClickMs_ = -1e9;
    double prevClickMs_ = -1e9;
    int warm_ = 0;

    bool pending_ = false;
    int pendFrames_ = 0;
    int pendConfirm_ = 0;
    int pendPeakUntil_ = 0;
    float pendPeak_ = 0.f;
    float fireLevel_ = 0.f;

    float peak_ = 0.f;
    float floor_ = kMinFloor;
    float thr_ = 0.f;
};

}  // namespace micmod
