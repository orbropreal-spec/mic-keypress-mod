// Офлайн-проверка детектора щелчков на синтетических сигналах.
// Сборка и запуск (из корня репозитория):
//   g++ -O2 -std=c++17 tests/detector_test.cpp -o detector_test && ./detector_test
//
// Сравнивает новый ClickDetector со старым алгоритмом из v1.0.0
// (16 кГц, блоки 20 мс, фильтр 800 Гц первого порядка, фон только вниз).

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <random>
#include <vector>

#include "../src/ClickDetector.hpp"

using namespace micmod;

static constexpr float FS = 48000.f;
static constexpr double PI = 3.14159265358979323846;

static float dbToLin(float db) { return std::pow(10.f, db / 20.f); }

struct Signal {
    std::vector<float> x;
    std::vector<double> presses;  // моменты нажатий, мс
};

// Один щелчок клавиши: резкий «тик» + резонансы корпуса + низкий «стук».
static void addClick(std::vector<float>& x, double tMs, float amp, std::mt19937& rng) {
    std::normal_distribution<float> g(0.f, 1.f);
    int i0 = static_cast<int>(tMs * FS / 1000.0);
    int len = static_cast<int>(0.06 * FS);
    for (int i = 0; i < len && i0 + i < static_cast<int>(x.size()); ++i) {
        double t = i / static_cast<double>(FS);
        double v = 0.0;
        v += g(rng) * std::exp(-t / 0.0010);
        v += 0.50 * std::sin(2 * PI * 2300 * t) * std::exp(-t / 0.006);
        v += 0.35 * std::sin(2 * PI * 4100 * t) * std::exp(-t / 0.004);
        v += 0.80 * std::sin(2 * PI * 180 * t) * std::exp(-t / 0.012);
        x[i0 + i] += static_cast<float>(amp * v);
    }
}

struct Scenario {
    const char* name;
    float noiseDb;                 // фоновый шум, дБFS (RMS)
    float tapDb;                   // пик щелчка, дБFS; <= -200 = без нажатий
    float noiseStepDb = 0.f;       // на сколько дБ шум вырастает на 6-й секунде
    int speech = 0;                // 1 = рядом кто-то говорит
    float speechDb = -28.f;
};

static Signal makeSignal(Scenario const& sc, unsigned seed) {
    std::mt19937 rng(seed);
    std::normal_distribution<float> g(0.f, 1.f);
    std::uniform_real_distribution<double> u(0.0, 1.0);

    const double durMs = 40000.0;
    int n = static_cast<int>(durMs * FS / 1000.0);
    Signal s;
    s.x.assign(n, 0.f);

    // шум + гул 50 Гц (фильтр должен его убрать)
    for (int i = 0; i < n; ++i) {
        double t = i / static_cast<double>(FS);
        float noise = dbToLin(sc.noiseDb);
        if (sc.noiseStepDb != 0.f && t >= 6.0) noise = dbToLin(sc.noiseDb + sc.noiseStepDb);
        s.x[i] = g(rng) * noise + 0.01f * static_cast<float>(std::sin(2 * PI * 50 * t));
    }

    // «речь»: гармоники 120 Гц (лёгкое вибрато) с формантами ~0.6/1.5/2.6/3.4 кГц и случайными фазами,
    // нарастание ~30 мс; слог 150-300 мс каждые ~450 мс; каждый пятый слог - шипящий (шум 2-8 кГц)
    if (sc.speech) {
        float amp = dbToLin(sc.speechDb);
        auto formant = [](double f) {
            const double c[4] = {600, 1500, 2600, 3400}, w[4] = {200, 300, 400, 400};
            double a = 0.05;
            for (int k = 0; k < 4; ++k) a += std::exp(-0.5 * std::pow((f - c[k]) / w[k], 2.0));
            return a;
        };
        int syl = 0;
        for (double start = 1000.0; start < durMs - 400.0; start += 350.0 + 200.0 * u(rng), ++syl) {
            double dur = 150.0 + 150.0 * u(rng);
            int i0 = static_cast<int>(start * FS / 1000.0);
            int len = static_cast<int>(dur * FS / 1000.0);
            std::vector<double> ph(41), gain(41);
            for (int h = 1; h <= 40; ++h) { ph[h] = 2 * PI * u(rng); gain[h] = formant(120.0 * h) / std::sqrt(static_cast<double>(h)); }
            bool fric = (syl % 5 == 4);
            float hpState = 0.f;
            for (int i = 0; i < len && i0 + i < n; ++i) {
                double t = i / static_cast<double>(FS);
                double env = std::min(1.0, t / 0.030) * std::min(1.0, (dur / 1000.0 - t) / 0.030);
                double v = 0.0;
                if (fric) {
                    float w = g(rng);
                    float y = w - hpState; hpState = w * 0.5f + hpState * 0.5f;   // грубый наклон к высоким
                    v = 2.0 * y;
                } else {
                    double f0 = 120.0 * (1.0 + 0.03 * std::sin(2 * PI * 5.0 * t));
                    for (int h = 1; h <= 40; ++h) v += gain[h] * std::sin(2 * PI * f0 * h * t + ph[h]);
                    v *= 0.5;
                }
                s.x[i0 + i] += static_cast<float>(amp * env * v);
            }
        }
    }

    // нажатия: примерно 1.3 раза в секунду, отпускание через 70-110 мс (тише)
    if (sc.tapDb > -200.f) {
        float a = dbToLin(sc.tapDb);
        for (double t = 2000.0; t < durMs - 1000.0; t += 500.0 + 700.0 * u(rng)) {
            double jitter = a * (0.7 + 0.6 * u(rng));
            addClick(s.x, t, static_cast<float>(jitter), rng);
            addClick(s.x, t + 70.0 + 40.0 * u(rng), static_cast<float>(jitter * 0.45), rng);
            s.presses.push_back(t);
        }
    }
    for (auto& v : s.x) v = std::max(-1.f, std::min(1.f, v));
    return s;
}

// ---- старый алгоритм из v1.0.0 (для сравнения) ----
static std::vector<double> runOld(std::vector<float> const& x48) {
    // WAVE_MAPPER отдавал 16 кГц; грубо имитируем усреднением по 3
    std::vector<float> x;
    for (size_t i = 0; i + 2 < x48.size(); i += 3) x.push_back((x48[i] + x48[i + 1] + x48[i + 2]) / 3.f);
    const float sr = 16000.f;
    float rc = 1.f / (2.f * 3.14159265f * 800.f), dt = 1.f / sr, a = rc / (rc + dt);
    float px = 0, py = 0, noiseFloor = 0.002f;
    double last = -1e9;
    std::vector<double> out;
    const int B = 320;
    for (size_t i = 0; i + B <= x.size(); i += B) {
        float sumSq = 0;
        for (int s = 0; s < B; ++s) {
            float y = a * (py + x[i + s] - px);
            px = x[i + s]; py = y;
            sumSq += y * y;
        }
        float rms = std::sqrt(sumSq / B);
        if (rms < noiseFloor * 1.5f) noiseFloor = 0.95f * noiseFloor + 0.05f * rms;
        float thr = std::max(noiseFloor * 6.f, 0.008f);
        double now = (i + B) * 1000.0 / sr;
        if (rms >= thr && now - last >= 130.0) { last = now; out.push_back(now); }
    }
    return out;
}

static std::vector<double> runNew(std::vector<float> const& x, DetectorParams const& p) {
    ClickDetector det(FS);
    std::vector<double> out;
    const int B = 240;  // блоки по 5 мс, как в Mic.cpp
    for (size_t i = 0; i + B <= x.size(); i += B) {
        double blockEnd = (i + B) * 1000.0 / FS;
        det.process(x.data() + i, B, p, [&](float, float) { out.push_back(blockEnd); });
    }
    return out;
}

struct Score { int hit = 0, taps = 0, falsePos = 0; double latSum = 0; };

static Score score(Signal const& s, std::vector<double> const& trig) {
    Score r;
    r.taps = static_cast<int>(s.presses.size());
    std::vector<char> used(trig.size(), 0);
    for (double t : s.presses) {
        for (size_t k = 0; k < trig.size(); ++k) {
            if (!used[k] && trig[k] >= t - 2.0 && trig[k] <= t + 30.0) { used[k] = 1; ++r.hit; r.latSum += trig[k] - t; break; }
        }
    }
    for (size_t k = 0; k < trig.size(); ++k) if (!used[k]) ++r.falsePos;
    return r;
}

int main(int argc, char** argv) {
    DetectorParams p;  // значения по умолчанию из mod.json v1.1.0
    p.ratio = 2.5f;              // значения по умолчанию из mod.json v1.2.0
    p.minLevel = dbToLin(-62.f);
    p.sharpness = 1.6f;
    p.cooldownMs = 130;
    p.filterHz = 1200.f;
    p.voiceFilter = (argc > 1) ? std::atoi(argv[1]) : 60;   // ./detector_test 0  = без фильтра голоса

    std::vector<Scenario> scs = {
        {"тихая комната, громкие нажатия",     -66.f, -14.f},
        {"тихая комната, обычные нажатия",     -66.f, -30.f},
        {"тихая комната, мягкие нажатия",      -66.f, -42.f},
        {"шумно (вентилятор), громкие нажатия", -48.f, -28.f},
        {"шум вырос на 15 дБ на 6-й секунде",  -66.f, -28.f, 15.f},
        {"рядом говорят, нажатий нет",         -66.f, -300.f, 0.f, 1},
        {"рядом говорят + нажатия (тише речи)", -66.f, -24.f, 0.f, 1},
        {"рядом говорят + громкие нажатия",    -66.f, -14.f, 0.f, 1},
        {"почти цифровая тишина, нажатия",     -90.f, -30.f},
    };

    std::printf("фильтр голоса: %d (0 = выкл.)\n", p.voiceFilter);
    std::printf("%-40s | %-22s | %-22s\n", "сценарий (40 с, ~35 нажатий)", "СТАРЫЙ: пойм./ложн.", "НОВЫЙ: пойм./ложн.");
    std::printf("-----------------------------------------+------------------------+-----------------------\n");

    int totalNewHit = 0, totalNewTaps = 0, totalNewFalse = 0;
    double latSum = 0; int latN = 0;
    for (auto const& sc : scs) {
        int oh = 0, ot = 0, of = 0, nh = 0, nt = 0, nf = 0;
        for (unsigned seed = 1; seed <= 5; ++seed) {
            Signal s = makeSignal(sc, seed);
            Score so = score(s, runOld(s.x));
            Score sn = score(s, runNew(s.x, p));
            oh += so.hit; ot += so.taps; of += so.falsePos;
            nh += sn.hit; nt += sn.taps; nf += sn.falsePos;
            latSum += sn.latSum; latN += sn.hit;
        }
        auto pct = [](int h, int t) { return t ? 100.0 * h / t : 0.0; };
        std::printf("%-40s | %3d/%-3d (%5.1f%%) %4d | %3d/%-3d (%5.1f%%) %4d\n", sc.name,
                    oh, ot, pct(oh, ot), of, nh, nt, pct(nh, nt), nf);
        totalNewHit += nh; totalNewTaps += nt; totalNewFalse += nf;
    }
    std::printf("\n(5 прогонов на сценарий; «ложн.» = срабатывания вне нажатий за все прогоны)\n");
    std::printf("НОВЫЙ итого: поймано %d из %d, ложных %d\n", totalNewHit, totalNewTaps, totalNewFalse);
    std::printf("Средняя задержка НОВОГО от нажатия до срабатывания (с блоками 5 мс): %.1f мс\n", latN ? latSum / latN : 0.0);
    return 0;
}
