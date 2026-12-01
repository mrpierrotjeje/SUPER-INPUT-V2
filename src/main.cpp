#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <algorithm>
#include <string>

using namespace geode::prelude;

namespace {
    constexpr int MAX_BUFFER_TICKS = 80; // limite duro

    int g_resetEpoch = 0; // sube cada vez que se reinicia el nivel (muerte, practica...)

    // ---- Configuracion (se lee de los ajustes de Geode) ----
    struct Config {
        bool loaded = false;
        bool enabled = true;
        bool fixed = false;       // estrategia: retraso fijo
        int  window = 12;         // ventana efectiva (1..80)
        int  fixedDelay = 6;      // retraso fijo (1..80)
        int  holdTicks = 2;       // duracion del click virtual
        bool p1 = true, p2 = true;
        bool cube = true, ball = true, robot = true, spider = true;
        bool orbAssist = true;
        bool flightOrbs = false;
        bool practiceOnly = false;
        bool logStats = false;
        double tps = 240.0;
    };
    Config g_cfg;

    int windowForPreset(std::string const& preset, int custom) {
        if (preset == "Suave")    return 4;
        if (preset == "Normal")   return 12;
        if (preset == "Agresivo") return 30;
        return custom;
    }

    void refreshConfig() {
        auto m = Mod::get();
        g_cfg.enabled      = m->getSettingValue<bool>("enabled");
        auto strategy      = m->getSettingValue<std::string>("strategy");
        g_cfg.fixed        = (strategy == "Retraso fijo");
        auto preset        = m->getSettingValue<std::string>("preset");
        int custom         = static_cast<int>(m->getSettingValue<int64_t>("buffer-ticks"));
        g_cfg.window       = std::clamp(windowForPreset(preset, custom), 1, MAX_BUFFER_TICKS);
        g_cfg.fixedDelay   = std::clamp(static_cast<int>(m->getSettingValue<int64_t>("fixed-delay")), 1, MAX_BUFFER_TICKS);
        g_cfg.holdTicks    = std::clamp(static_cast<int>(m->getSettingValue<int64_t>("hold-ticks")), 1, 10);
        g_cfg.orbAssist    = m->getSettingValue<bool>("orb-assist");
        g_cfg.flightOrbs   = m->getSettingValue<bool>("flight-orbs");
        g_cfg.p1           = m->getSettingValue<bool>("buffer-p1");
        g_cfg.p2           = m->getSettingValue<bool>("buffer-p2");
        g_cfg.cube         = m->getSettingValue<bool>("mode-cube");
        g_cfg.ball         = m->getSettingValue<bool>("mode-ball");
        g_cfg.robot        = m->getSettingValue<bool>("mode-robot");
        g_cfg.spider       = m->getSettingValue<bool>("mode-spider");
        g_cfg.practiceOnly = m->getSettingValue<bool>("practice-only");
        g_cfg.logStats     = m->getSettingValue<bool>("log-stats");
        g_cfg.tps          = static_cast<double>(m->getSettingValue<int64_t>("tps"));
        g_cfg.loaded = true;
    }

    // ---- Estado por jugador ----
    struct Slot {
        bool pending = false;    // click temprano en espera
        bool swallowed = false;  // el click real NO llego al juego (se reproduce despues)
        bool held = false;       // el boton real sigue presionado
        int  clickTick = 0;      // tick en que se detecto el click
        int  fireTick = 0;       // tick de disparo (estrategia retraso fijo)
        int  releaseTick = 0;    // tick en que se suelta el click virtual (0 = ninguno)
    };

    // Modos de vuelo: su click es valido en cualquier momento (no hay "temprano")
    bool isFlight(PlayerObject* p) {
        return p->m_isShip || p->m_isBird || p->m_isDart || p->m_isSwing;
    }

    bool modeAllowed(PlayerObject* p) {
        if (isFlight(p))   return g_cfg.flightOrbs;
        if (p->m_isBall)   return g_cfg.ball;
        if (p->m_isRobot)  return g_cfg.robot;
        if (p->m_isSpider) return g_cfg.spider;
        return g_cfg.cube;
    }

    bool onRing(PlayerObject* p) {
        return p->m_touchingRings && p->m_touchingRings->count() > 0;
    }
}

// Avisa al mod cuando el nivel se reinicia, para descartar clicks pendientes
class $modify(IBPlayLayer, PlayLayer) {
    void resetLevel() {
        PlayLayer::resetLevel();
        g_resetEpoch++;
    }
};

class $modify(IBGameLayer, GJBaseGameLayer) {
    struct Fields {
        int  tick = 0;
        int  epoch = 0;
        bool injecting = false; // true mientras el mod envia su propio click
        Slot slots[2];
    };

    bool active() {
        if (!g_cfg.loaded) refreshConfig();
        if (m_isEditor || !g_cfg.enabled) return false;
        if (g_cfg.practiceOnly && !m_isPracticeMode) return false;
        return true;
    }

    // Envia un click propio al juego sin que el hook lo trate como click real
    void inject(bool down, bool isPlayer1) {
        auto f = m_fields.self();
        f->injecting = true;
        GJBaseGameLayer::handleButton(down, 1, isPlayer1);
        f->injecting = false;
    }

    // 1) Detecta TUS clicks.
    //    - Click valido (suelo u orbe): pasa tal cual.
    //    - Click temprano en cubo/bola/robot/arana: se retiene y se ejecuta despues.
    //    - Modos de vuelo: nunca se retienen (su click siempre es valido).
    void handleButton(bool down, int button, bool isPlayer1) {
        auto f = m_fields.self();
        if (f->injecting || button != 1 || !active()) {
            return GJBaseGameLayer::handleButton(down, button, isPlayer1);
        }
        if (!isPlayer1 && !m_gameState.m_isDualMode) {
            return GJBaseGameLayer::handleButton(down, button, isPlayer1);
        }

        auto& s = f->slots[isPlayer1 ? 0 : 1];
        auto* player = isPlayer1 ? m_player1 : m_player2;
        const bool playerOn = isPlayer1 ? g_cfg.p1 : g_cfg.p2;

        if (!player || !playerOn || !modeAllowed(player)) {
            s.held = down;
            s.pending = false;
            s.swallowed = false;
            return GJBaseGameLayer::handleButton(down, button, isPlayer1);
        }

        if (down) {
            // un click real cancela el click virtual que estaba por soltarse
            if (s.releaseTick != 0) {
                inject(false, isPlayer1);
                s.releaseTick = 0;
            }
            s.held = true;
            const bool valid = player->m_isOnGround || onRing(player);

            if (isFlight(player)) {
                // opcional: reproducir un tap al tocar un orbe si hiciste click antes
                s.pending = !valid && g_cfg.orbAssist;
                s.swallowed = false;
                s.clickTick = f->tick;
                return GJBaseGameLayer::handleButton(down, button, isPlayer1);
            }

            if (valid) {
                s.pending = false;
                s.swallowed = false;
                return GJBaseGameLayer::handleButton(down, button, isPlayer1);
            }

            // click temprano: se retiene
            s.pending = true;
            s.swallowed = true;
            s.clickTick = f->tick;
            s.fireTick = f->tick + g_cfg.fixedDelay;
            return;
        }

        // soltar
        s.held = false;
        if (s.swallowed) return; // el juego nunca vio el click, tampoco ve el soltar
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    // 2) Cada tick completo: decide si ya es el momento perfecto para ejecutar el click.
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);

        if (isHalfTick || !active()) return;

        auto f = m_fields.self();

        if (f->epoch != g_resetEpoch) { // el nivel se reinicio: olvidar todo
            f->epoch = g_resetEpoch;
            for (auto& s : f->slots) s = Slot{};
        }

        f->tick++;
        if (f->tick % 30 == 0) refreshConfig();

        const int slotCount = m_gameState.m_isDualMode ? 2 : 1;
        for (int i = 0; i < slotCount; i++) {
            auto& s = f->slots[i];
            auto* player = (i == 0) ? m_player1 : m_player2;
            if (!player) continue;
            const bool isP1 = (i == 0);

            // soltar el click virtual cuando se cumple su duracion
            if (s.releaseTick != 0 && f->tick >= s.releaseTick) {
                inject(false, isP1);
                s.releaseTick = 0;
            }

            if (!s.pending) continue;

            const int waited = f->tick - s.clickTick;
            const int lifetime = g_cfg.fixed ? g_cfg.fixedDelay : g_cfg.window;
            const bool flight = isFlight(player);

            bool ready;
            if (g_cfg.fixed && s.swallowed) {
                ready = f->tick >= s.fireTick;                       // retraso fijo
            } else {
                ready = (!flight && player->m_isOnGround)            // aterrizaje
                     || (g_cfg.orbAssist && onRing(player));         // orbe
            }

            if (ready) {
                // si el click fue retenido hay que presionarlo; si no, solo si ya lo soltaste
                if (s.swallowed || !s.held) {
                    inject(true, isP1);
                    if (!s.held) s.releaseTick = f->tick + g_cfg.holdTicks;
                }
                if (g_cfg.logStats) {
                    log::debug("[InputBuffer] P{} click retenido {} ticks ({:.1f} ms)",
                        i + 1, waited, waited * 1000.0 / g_cfg.tps);
                }
                s.pending = false;
                s.swallowed = false;
            } else if (waited > lifetime) {
                s.pending = false;   // expiro: se descarta
                s.swallowed = false;
            }
        }
    }
};
