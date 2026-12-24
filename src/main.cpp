#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>

#include <cmath>
#include <cstdio>
#include <string>

#include "Mic.hpp"

using namespace geode::prelude;

namespace {

// Главный поток: раз в кадр забирает щелчки от микрофона и зажимает кнопку прыжка на holdMs.
// Раз в 0.25 с перечитывает настройки и запускает/останавливает слушателя микрофона.
class MicTicker : public CCObject {
public:
    static MicTicker* instance() {
        static MicTicker* inst = new MicTicker();
        return inst;
    }

    void tick(float dt) {
        m_sinceSettings += dt;
        if (!m_loaded || m_sinceSettings >= 0.25f) {
            m_sinceSettings = 0.f;
            refreshSettings();
            m_loaded = true;
        }
        runButtons();
        updateHud(dt);
    }

    // Отпустить кнопку прямо сейчас (пауза, перезапуск уровня).
    void releaseNow(PlayLayer* pl) {
        if (m_holding && pl && pl == m_holdLayer) {
            if (m_heldP1) pl->handleButton(false, 1, true);
            if (m_heldP2) pl->handleButton(false, 1, false);
        }
        m_holding = false;
    }

    // Забыть состояние без отправки событий (выход из уровня).
    void forget() { m_holding = false; }

private:
    void refreshSettings() {
        auto* mod = Mod::get();
        auto& c = micmod::config();

        m_enabled = mod->getSettingValue<bool>("enabled");
        m_keyMode = mod->getSettingValue<std::string>("output-mode") == "Windows key";
        m_showMeter = mod->getSettingValue<bool>("show-meter");
        m_target = mod->getSettingValue<std::string>("target");

        c.ratio.store(static_cast<float>(mod->getSettingValue<double>("threshold")));
        // dB -> linear approx: 10^(dB/20)
        float minDb = static_cast<float>(mod->getSettingValue<int64_t>("quietest-db"));
        c.minLevel.store(std::pow(10.f, minDb / 20.f));
        c.sharpness.store(static_cast<float>(mod->getSettingValue<double>("attack")));
        c.filterHz.store(static_cast<int>(mod->getSettingValue<int64_t>("highpass-hz")));
        c.voiceFilter.store(static_cast<int>(mod->getSettingValue<int64_t>("voice-filter")));
        c.cooldownMs.store(static_cast<int>(mod->getSettingValue<int64_t>("cooldown-ms")));
        c.holdMs.store(static_cast<int>(mod->getSettingValue<int64_t>("hold-ms")));
        c.extendHold.store(mod->getSettingValue<bool>("extend-hold"));
        c.keyMode.store(m_keyMode);
        c.vk.store(micmod::vkFromName(mod->getSettingValue<std::string>("key-name")));

        std::string device = mod->getSettingValue<std::string>("device");
        if (m_enabled) {
            if (!micmod::isRunning() || micmod::activeDevicePattern() != device) {
                micmod::start(device);
            }
        } else {
            micmod::stop();
        }
    }

    void runButtons() {
        auto& st = micmod::state();
        auto& c = micmod::config();
        auto now = micmod::nowMs();

        std::uint32_t clicks = st.clickCount.load();
        if (clicks != m_seenClicks) {
            m_seenClicks = clicks;
            if (!m_keyMode) {
                // Game click mode
                auto* pl = PlayLayer::get();
                if (pl) {
                    if (m_holding && pl == m_holdLayer) {
                        // Кнопка уже зажата: второй раз не нажимаем, только продлеваем удержание.
                        if (c.extendHold.load()) m_releaseAt = now + c.holdMs.load();
                    } else {
                        bool p1 = (m_target == "Player 1" || m_target == "Both");
                        bool p2 = (m_target == "Player 2" || m_target == "Both");
                        if (p1) pl->handleButton(true, 1, true);
                        if (p2) pl->handleButton(true, 1, false);
                        m_heldP1 = p1;
                        m_heldP2 = p2;
                        m_holding = true;
                        m_holdLayer = pl;
                        m_releaseAt = now + c.holdMs.load();
                    }
                }
            }
            // keyMode already pressed in mic thread
        }

        if (m_holding && now >= m_releaseAt) {
            auto* pl = PlayLayer::get();
            if (pl && pl == m_holdLayer) {
                if (m_heldP1) pl->handleButton(false, 1, true);
                if (m_heldP2) pl->handleButton(false, 1, false);
            }
            m_holding = false;
        }
    }

    void updateHud(float dt) {
        m_hudTimer += dt;
        if (m_hudTimer < 0.05f) return;
        m_hudTimer = 0.f;

        auto* pl = PlayLayer::get();
        if (!pl) return;
        auto* lbl = typeinfo_cast<CCLabelBMFont*>(pl->getChildByID("mic-hud"_spr));
        if (!lbl) return;

        if (!m_showMeter) {
            lbl->setVisible(false);
            return;
        }
        lbl->setVisible(true);

        auto& st = micmod::state();
        char buf[128];
        bool flash = (micmod::nowMs() - st.lastClickMs.load()) < 180;

        if (!st.micOpen.load()) {
            std::snprintf(buf, sizeof(buf), "MIC: no microphone");
        } else {
            bool voice = !flash && (micmod::nowMs() - st.lastRejectMs.load()) < 180;
            std::snprintf(buf, sizeof(buf), "MIC %.0f dB | noise %.0f | thr %.0f%s",
                st.levelDb.load(), st.floorDb.load(), st.thresholdDb.load(),
                flash ? "  CLICK!" : voice ? "  voice (skipped)" : "");
        }
        lbl->setString(buf);
        lbl->setColor(flash ? ccColor3B{80, 255, 120} : ccColor3B{255, 255, 255});
    }

    bool m_loaded = false;
    float m_sinceSettings = 0.f;
    float m_hudTimer = 0.f;

    bool m_enabled = true;
    bool m_keyMode = false;
    bool m_showMeter = true;
    std::string m_target = "Player 1";

    std::uint32_t m_seenClicks = 0;
    bool m_holding = false;
    bool m_heldP1 = false;
    bool m_heldP2 = false;
    int64_t m_releaseAt = 0;
    PlayLayer* m_holdLayer = nullptr;
};

void startTicker() {
    micmod::setLogger([](int level, char const* msg) {
        if (level == 0) log::info("{}", msg);
        else if (level == 1) log::warn("{}", msg);
        else log::error("{}", msg);
    });

    auto devices = micmod::listDevices();
    if (devices.empty()) {
        log::warn("No audio input devices found");
    }
    for (auto const& d : devices) {
        log::info("Audio input device: {}", d);
    }

    CCDirector::get()->getScheduler()->scheduleSelector(
        schedule_selector(MicTicker::tick), MicTicker::instance(), 0.f, false
    );
}

}  // namespace

class $modify(MicMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        static bool started = false;
        if (!started) {
            started = true;
            startTicker();
        }
        return true;
    }
};

class $modify(MicPlayLayer, PlayLayer) {
    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();

        auto* lbl = CCLabelBMFont::create("MIC", "chatFont.fnt");
        lbl->setID("mic-hud"_spr);
        lbl->setAnchorPoint({0.f, 1.f});
        lbl->setScale(0.45f);
        lbl->setOpacity(190);
        auto win = CCDirector::get()->getWinSize();
        lbl->setPosition({6.f, win.height - 6.f});
        this->addChild(lbl, 9999);
    }

    void pauseGame(bool unfocused) {
        MicTicker::instance()->releaseNow(this);
        PlayLayer::pauseGame(unfocused);
    }

    void resetLevel() {
        MicTicker::instance()->releaseNow(this);
        PlayLayer::resetLevel();
    }

    void onQuit() {
        MicTicker::instance()->forget();
        PlayLayer::onQuit();
    }
};
