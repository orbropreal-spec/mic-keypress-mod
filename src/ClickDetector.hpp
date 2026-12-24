#pragma once

// Детектор щелчков клавиши. Платформо-нейтральный: нет ни Geode, ни windows.h, ни часов —
// время считается в кадрах, поэтому детектор можно проверять офлайн (см. tests/).
//
// Как это работает:
//   1) Поиск кандидата: фильтр высоких частот -> кадры по 1 мс (RMS).
//      фон     = медиана уровней кадров 8..63 мс назад
//      порог   = max(фон * ratio, minLevel)
//      кандидат: уровень >= порог, уровень >= sharpness * (максимум за 3..9 мс назад), пауза прошла
//   2) Проверка «клавиша или голос»: ждём 10 мс, собираем 50 признаков (спектр по 6 полосам
//      до и после начала звука, форма затухания, наличие тона голоса) и отдаём маленькой
//      нейросети (VoiceModel.hpp). Она обучена на записях клавиатур и речи.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "VoiceModel.hpp"

namespace micmod {

struct DetectorParams {
    float ratio = 3.f;          // щелчок должен быть громче фона в ratio раз
    float minLevel = 0.001f;    // абсолютный минимум (линейный RMS 1-мс кадра после фильтра), -60 дБ
    float sharpness = 1.8f;     // и громче, чем 3..9 мс назад, в sharpness раз (<=1 = проверка выключена)
    int cooldownMs = 130;       // пауза после щелчка: нажатие и отпускание щёлкают оба
    float filterHz = 1200.f;    // частота среза фильтра высоких частот
    int voiceFilter = 50;       // строгость фильтра голоса 0..100 (0 = выкл.)
};

class ClickDetector {
public:
    static constexpr int kFeatures = voicemodel::kInputs;
    static constexpr int kWait = 10;  // сколько мс слушаем звук перед решением

    explicit ClickDetector(float sampleRate = 48000.f) { reset(sampleRate); }

    void reset(float sampleRate) {
        fs_ = std::max(sampleRate, 8000.f);
        frameLen_ = std::max(8, static_cast<int>(std::lround(fs_ / 1000.f)));
        frameMs_ = 1000.0 * frameLen_ / fs_;
        hist_.fill(0.f);
        for (auto& b : bandHist_) b.fill(0.f);
        bandAccum_.fill(0.0);
        pitch_.fill(0.f);
        pitchHead_ = 0;
        decim_ = std::max(1, static_cast<int>(std::lround(fs_ / 4000.f)));
        decimCount_ = 0;
        head_ = 0;
        inFrame_ = 0;
        accum_ = 0.0;
        timeMs_ = 0.0;
        lastClickMs_ = -1e9;
        prevClickMs_ = -1e9;
        holdoff_ = 0;
        warm_ = 0;
        pending_ = false;
        peak_ = 0.f;
        floor_ = kMinFloor;
        thr_ = 0.f;
        curHz_ = -1.f;
        designFilter(1200.f);
        designBands();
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
            analyse(x[i]);
            if (++inFrame_ >= frameLen_) {
                float level = std::sqrt(static_cast<float>(accum_ / frameLen_));
                accum_ = 0.0;
                for (int b = 0; b < kBands; ++b) {
                    bandHist_[b][(head_ + 1) % kHist] = static_cast<float>(bandAccum_[b] / frameLen_);
                    bandAccum_[b] = 0.0;
                }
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

    // Последняя проверка «клавиша или голос»: оценка 0..1, сколько звуков отброшено, признаки.
    float lastScore() const { return lastScore_; }
    std::uint32_t rejectedCount() const { return rejected_; }
    std::array<float, kFeatures> const& lastFeatures() const { return features_; }

    static float toDb(float lin) { return 20.f * std::log10(std::max(lin, 1e-8f)); }

private:
    static constexpr int kHist = 64;          // длина истории, кадров (мс)
    static constexpr int kRefFrom = 3;        // «до щелчка»: кадры 3..9 мс назад
    static constexpr int kRefTo = 9;
    static constexpr int kFloorFrom = 8;      // фон: кадры 8..63 мс назад
    static constexpr int kWarmFrames = 320;   // после старта 0.3 с не срабатываем (щелчок открытия микрофона)
    static constexpr float kMinFloor = 1e-6f;
    static constexpr float kPeakDecay = 0.977f;  // ~ -20 дБ за 100 мс
    static constexpr int kBands = 6;
    static constexpr int kPitchLen = 256;     // ~64 мс при 4 кГц

    struct Biquad {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;

        // RBJ high-pass / low-pass
        void design(double fs, double fc, double q, bool high) {
            fc = std::min(fc, 0.45 * fs);
            double w0 = 2.0 * 3.14159265358979323846 * fc / fs;
            double cw = std::cos(w0);
            double alpha = std::sin(w0) / (2.0 * q);
            double a0 = 1.0 + alpha;
            double k = high ? (1.0 + cw) : (1.0 - cw);
            b0 = k / 2.0 / a0;
            b1 = (high ? -k : k) / a0;
            b2 = b0;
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
        hp1_.design(fs_, hz, 0.5411961, true);
        hp2_.design(fs_, hz, 1.3065630, true);
    }

    // Фильтры для признаков. Ниже 100 Гц отрезаем гул сети, выше 7.5 кГц отрезаем всё,
    // чтобы признаки не зависели от частоты записи.
    void designBands() {
        static constexpr double edges[kBands + 1] = {0, 300, 700, 1500, 3000, 5000, 0};
        hum1_.design(fs_, 100, 0.5411961, true);
        hum2_.design(fs_, 100, 1.3065630, true);
        top1_.design(fs_, 7500, 0.5411961, false);
        top2_.design(fs_, 7500, 1.3065630, false);
        for (int b = 0; b < kBands; ++b) {
            if (edges[b] > 0) bandLow_[b].design(fs_, edges[b], 0.7071, true);
            if (edges[b + 1] > 0) bandHigh_[b].design(fs_, edges[b + 1], 0.7071, false);
        }
        pitchLp_.design(fs_, 900, 0.7071, false);
    }

    void analyse(float x) {
        float clean = hum2_.process(hum1_.process(x));
        float t = top2_.process(top1_.process(clean));
        for (int b = 0; b < kBands; ++b) {
            float v = t;
            if (b > 0) v = bandLow_[b].process(v);
            if (b < kBands - 1) v = bandHigh_[b].process(v);
            bandAccum_[b] += static_cast<double>(v) * v;
        }
        float low = pitchLp_.process(clean);
        if (++decimCount_ >= decim_) {
            decimCount_ = 0;
            pitchHead_ = (pitchHead_ + 1) % kPitchLen;
            pitch_[pitchHead_] = low;
        }
    }

    // Насколько периодичен звук (гласные и звонкие звуки голоса): 0..1.
    // Окно 30 мс, заканчивается endAgo отсчётов назад, периоды 2.5..14 мс (70..400 Гц).
    float periodicity(int endAgo) const {
        constexpr int kWin = 120, kLagMin = 10, kLagMax = 57;
        auto s = [&](int age) { return pitch_[(pitchHead_ + 2 * kPitchLen - age) % kPitchLen]; };
        float e0 = 0.f;
        for (int i = 0; i < kWin; ++i) e0 += s(endAgo + i) * s(endAgo + i);
        float best = 0.f;
        for (int lag = kLagMin; lag <= kLagMax; ++lag) {
            float c = 0.f, e1 = 0.f;
            for (int i = 0; i < kWin; ++i) {
                float a = s(endAgo + i), b = s(endAgo + i + lag);
                c += a * b;
                e1 += b * b;
            }
            if (e0 > 1e-12f && e1 > 1e-12f) best = std::max(best, c / std::sqrt(e0 * e1));
        }
        return best;
    }

    float at(int age) const { return hist_[(head_ + kHist - age) % kHist]; }
    float bandAt(int b, int age) const { return bandHist_[b][(head_ + kHist - age) % kHist]; }

    static float db10(float power) { return 10.f * std::log10(power + 1e-12f); }

    void buildFeatures() {
        // окна в кадрах «назад»: начало звука было kWait кадров назад
        static constexpr int win[6][2] = {{26, 50}, {13, 25}, {9, 11}, {6, 8}, {3, 5}, {0, 2}};
        float ref = 0.f;
        for (int b = 0; b < kBands; ++b)
            for (int a = 6; a <= 11; ++a) ref += bandAt(b, a) / 6.f;
        float refDb = db10(ref);

        int k = 0;
        for (auto const& w : win) {
            for (int b = 0; b < kBands; ++b) {
                float sum = 0.f;
                for (int a = w[0]; a <= w[1]; ++a) sum += bandAt(b, a);
                float d = db10(sum / static_cast<float>(w[1] - w[0] + 1)) - refDb;
                features_[k++] = std::clamp(d, -60.f, 30.f) / 20.f;
            }
        }
        // форма звука: огибающая верхних полос после начала
        float env[kWait + 1];
        float top = 1e-12f;
        for (int i = 0; i <= kWait; ++i) {
            int a = kWait - i;
            env[i] = bandAt(3, a) + bandAt(4, a) + bandAt(5, a);
            top = std::max(top, env[i]);
        }
        for (int i = 0; i <= kWait; ++i) features_[k++] = std::clamp(db10(env[i]) - db10(top), -60.f, 0.f) / 20.f;

        features_[k++] = periodicity(52);  // до начала звука (13 мс назад при 4 кГц)
        features_[k++] = periodicity(0);   // вместе с самим звуком
        features_[k++] = std::clamp(toDb(pendPeak_) - toDb(pendFloor_), 0.f, 60.f) / 40.f;
    }

    bool step(float level, DetectorParams const& p) {
        head_ = (head_ + 1) % kHist;
        hist_[head_] = level;
        peak_ = std::max(level, peak_ * kPeakDecay);

        // Фон: медиана кадров 8..63 мс назад. Свежие кадры (где может быть начало щелчка) не берём.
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
            // Кандидат найден: слушаем ещё немного и решаем, клавиша это или голос.
            ++pendFrames_;
            pendPeak_ = std::max(pendPeak_, level);
            if (pendFrames_ >= kWait) {
                pending_ = false;
                buildFeatures();
                lastScore_ = voicemodel::score(features_);
                // voiceFilter < 0 используется только для сбора признаков в тестах: пропускать всё
                if (p.voiceFilter < 0 || lastScore_ >= voicemodel::cutoff(p.voiceFilter)) {
                    fire = true;
                    fireLevel_ = pendPeak_;
                } else {
                    lastClickMs_ = prevClickMs_;  // это был не щелчок: длинная пауза не нужна
                    holdoff_ = 8;
                    ++rejected_;
                }
            }
        } else if (holdoff_ > 0) {
            --holdoff_;
        } else {
            bool loud = level >= thr;
            bool sharp = p.sharpness <= 1.01f || level >= p.sharpness * std::max(ref, floor);
            bool ready = (timeMs_ - lastClickMs_) >= static_cast<double>(p.cooldownMs);
            if (loud && sharp && ready) {
                prevClickMs_ = lastClickMs_;
                lastClickMs_ = timeMs_;  // пауза считается от начала щелчка
                if (p.voiceFilter == 0) {
                    fire = true;  // без фильтра голоса не ждём
                    fireLevel_ = level;
                } else {
                    pending_ = true;
                    pendFrames_ = 0;
                    pendPeak_ = level;
                    pendFloor_ = floor;
                }
            }
        }

        timeMs_ += frameMs_;
        return fire;
    }

    float fs_ = 48000.f;
    int frameLen_ = 48;
    double frameMs_ = 1.0;

    Biquad hp1_, hp2_;
    float curHz_ = -1.f;

    Biquad hum1_, hum2_, top1_, top2_, pitchLp_;
    std::array<Biquad, kBands> bandLow_{}, bandHigh_{};
    std::array<double, kBands> bandAccum_{};
    std::array<std::array<float, kHist>, kBands> bandHist_{};
    std::array<float, kPitchLen> pitch_{};
    int pitchHead_ = 0;
    int decim_ = 12;
    int decimCount_ = 0;

    std::array<float, kHist> hist_{};
    int head_ = 0;
    int inFrame_ = 0;
    double accum_ = 0.0;

    double timeMs_ = 0.0;
    double lastClickMs_ = -1e9;
    double prevClickMs_ = -1e9;
    int holdoff_ = 0;
    int warm_ = 0;

    bool pending_ = false;
    int pendFrames_ = 0;
    float pendPeak_ = 0.f;
    float pendFloor_ = 0.f;
    float fireLevel_ = 0.f;

    std::array<float, kFeatures> features_{};
    float lastScore_ = 0.f;
    std::uint32_t rejected_ = 0;

    float peak_ = 0.f;
    float floor_ = kMinFloor;
    float thr_ = 0.f;
};

}  // namespace micmod
