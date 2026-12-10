#include <Geode/Geode.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/ui/Popup.hpp>
#include <gdr/gdr.hpp>
#include <cmath>
#include <vector>
#include <array>

using namespace geode::prelude;

struct ShiftReplay : gdr::Replay<ShiftReplay, gdr::Input<>> {
    ShiftReplay() : Replay("LatestClicks", 2) {}
};

enum class SolverMode {
    None,
    ShiftMacro,
    FromScratch
};

enum class ShiftPhase {
    Calibrating,
    PushingForward,
    WalkingBackward
};

enum class ScratchPhase {
    CoastingToDeath,
    SearchingClick
};

static SolverMode s_mode = SolverMode::None;

// Shared simulation state
static ShiftReplay s_bestReplay;
static ShiftReplay s_testReplay;
static size_t s_playIdx = 0;
static bool s_died = false;
static bool s_won = false;
static int s_simFrame = 0;
static int s_deathFrame = 0;

// ShiftMacro state
static ShiftPhase s_shiftPhase = ShiftPhase::Calibrating;
static size_t s_targetIdx = 0;
static int s_offset = 0;
static int s_shift = 0;
static int s_totalFrames = 0;
static int s_shiftedCount = 0;

// FromScratch state
static ScratchPhase s_scratchPhase = ScratchPhase::CoastingToDeath;
static int s_lastDeathFrame = 0;
static int s_candidateClickFrame = 0;
static size_t s_holdIdx = 0;
static int s_lastSafeFrame = 0;
static constexpr std::array<int, 5> kHoldDurations = { 2, 12, 30, 70, 140 };

static ShiftReplay makeShiftCandidate(const ShiftReplay& base, size_t idx, int shift) {
    ShiftReplay c = base;
    if (idx >= c.inputs.size() || shift <= 0) return c;
    auto& t = c.inputs[idx];
    t.frame += static_cast<uint64_t>(shift);
    if (t.down) {
        for (size_t j = idx + 1; j < c.inputs.size(); ++j) {
            if (!c.inputs[j].down && c.inputs[j].button == t.button && c.inputs[j].player2 == t.player2) {
                c.inputs[j].frame += static_cast<uint64_t>(shift);
                break;
            }
        }
    }
    return c;
}

static int maxShiftFor(const ShiftReplay& base, size_t idx) {
    if (idx >= base.inputs.size()) return 0;
    const auto& t = base.inputs[idx];
    size_t checkFrom = idx;
    if (t.down) {
        for (size_t j = idx + 1; j < base.inputs.size(); ++j) {
            if (!base.inputs[j].down && base.inputs[j].button == t.button && base.inputs[j].player2 == t.player2) {
                checkFrom = j;
                break;
            }
        }
    }
    for (size_t k = checkFrom + 1; k < base.inputs.size(); ++k) {
        if (base.inputs[k].button == t.button && base.inputs[k].player2 == t.player2) {
            int gap = static_cast<int>(base.inputs[k].frame) - static_cast<int>(base.inputs[checkFrom].frame) - 1;
            return std::max(0, std::min(gap, 480));
        }
    }
    return 480;
}

static ShiftReplay makeScratchCandidate(const ShiftReplay& base, int pressFrame, int holdFrames) {
    ShiftReplay c = base;
    uint64_t pFrame = static_cast<uint64_t>(std::max(0, pressFrame));
    uint64_t rFrame = pFrame + static_cast<uint64_t>(holdFrames);
    c.inputs.push_back(gdr::Input<>(pFrame, 1, false, true));
    c.inputs.push_back(gdr::Input<>(rFrame, 1, false, false));
    return c;
}

static void exportAndNotify(const ShiftReplay& replay, const std::string& summary) {
    auto out = replay.exportData();
    if (out.isOk()) {
        (void)file::writeBinary(Mod::get()->getSaveDir() / "latest_clicks.gdr2", out.unwrap());
    }
    FLAlertLayer::create("Latest Clicks Complete!", summary, "OK")->show();
}

class LatestClicksPopup : public Popup {
protected:
    bool init() override {
        if (!Popup::init(380.f, 200.f)) return false;
        this->setTitle("Latest Clicks Generator v2.0");

        auto win = m_mainLayer->getContentSize();
        bool hasInput = (Mod::get()->getSaveDir() / "input.gdr2").exists();
        auto status = CCLabelBMFont::create(
            hasInput ? "input.gdr2 detected (Shift Macro ready)" : "No input.gdr2 (From Scratch ready)",
            "bigFont.fnt"
        );
        status->setScale(0.38f);
        status->setPosition({ win.width / 2.f, win.height / 2.f + 30.f });
        m_mainLayer->addChild(status);

        auto hint = CCLabelBMFont::create(
            "From Scratch: finds swag routes with no macro\nShift Macro: delays input.gdr2 clicks & releases",
            "goldFont.fnt"
        );
        hint->setScale(0.40f);
        hint->setAlignment(kCCTextAlignmentCenter);
        hint->setPosition({ win.width / 2.f, win.height / 2.f - 2.f });
        m_mainLayer->addChild(hint);

        auto menu = CCMenu::create();
        menu->setPosition({ win.width / 2.f, 42.f });
        m_mainLayer->addChild(menu);

        auto fBtn = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Folder", "goldFont.fnt", "GJ_button_04.png", 0.75f),
            this, menu_selector(LatestClicksPopup::onOpenFolder)
        );
        fBtn->setPosition({ -115.f, 0.f });
        menu->addChild(fBtn);

        auto sBtn = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Shift Macro", "goldFont.fnt", "GJ_button_01.png", 0.75f),
            this, menu_selector(LatestClicksPopup::onStartShift)
        );
        sBtn->setPosition({ 0.f, 0.f });
        menu->addChild(sBtn);

        auto gBtn = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("From Scratch", "goldFont.fnt", "GJ_button_02.png", 0.75f),
            this, menu_selector(LatestClicksPopup::onStartScratch)
        );
        gBtn->setPosition({ 115.f, 0.f });
        menu->addChild(gBtn);

        return true;
    }

    void onOpenFolder(CCObject*) { file::openFolder(Mod::get()->getSaveDir()); }

    void resumeAndReset() {
        this->onClose(nullptr);
        if (auto pl = PlayLayer::get()) {
            if (auto pause = CCScene::get()->getChildByType<PauseLayer>(0)) pause->onResume(nullptr);
            pl->resetLevel();
        }
    }

    void onStartShift(CCObject*) {
        auto readRes = file::readBinary(Mod::get()->getSaveDir() / "input.gdr2");
        if (!readRes) {
            FLAlertLayer::create("Missing Replay", "Put <cy>input.gdr2</c> in the mod folder first!", "OK")->show();
            return;
        }
        auto res = ShiftReplay::importData(readRes.unwrap());
        if (res.isErr() || res.unwrap().inputs.empty()) {
            FLAlertLayer::create("Error", "Invalid or empty input.gdr2.", "OK")->show();
            return;
        }
        s_bestReplay = res.unwrap();
        s_targetIdx = 0;
        s_totalFrames = 0;
        s_shiftedCount = 0;
        s_shift = 0;
        s_offset = 0;
        s_testReplay = s_bestReplay;
        s_shiftPhase = ShiftPhase::Calibrating;
        s_mode = SolverMode::ShiftMacro;
        this->resumeAndReset();
    }

    void onStartScratch(CCObject*) {
        s_bestReplay = ShiftReplay();
        s_bestReplay.framerate = 240.f;
        s_testReplay = s_bestReplay;
        s_lastSafeFrame = 0;
        s_lastDeathFrame = 0;
        s_scratchPhase = ScratchPhase::CoastingToDeath;
        s_mode = SolverMode::FromScratch;
        this->resumeAndReset();
    }

public:
    static LatestClicksPopup* create() {
        auto ret = new LatestClicksPopup();
        if (ret && ret->init()) { ret->autorelease(); return ret; }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

class $modify(MyPlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* p, GameObject* o) {
        PlayLayer::destroyPlayer(p, o);
        if (s_mode != SolverMode::None && p == m_player1 && !s_died) {
            s_died = true;
            s_deathFrame = s_simFrame;
        }
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        if (s_mode != SolverMode::None) s_won = true;
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        if (s_mode != SolverMode::None) {
            s_playIdx = 0;
            s_died = false;
            s_won = false;
            s_simFrame = 0;
            s_deathFrame = 0;
        }
    }

    void nextShiftInput() {
        s_targetIdx++;
        while (s_targetIdx < s_bestReplay.inputs.size() && maxShiftFor(s_bestReplay, s_targetIdx) <= 0) {
            s_targetIdx++;
        }
        if (s_targetIdx >= s_bestReplay.inputs.size()) {
            s_mode = SolverMode::None;
            exportAndNotify(
                s_bestReplay,
                fmt::format("Shifted <cy>{}</c> actions by <cg>+{}</c> frames!\nSaved <cg>latest_clicks.gdr2</c>.", s_shiftedCount, s_totalFrames)
            );
            return;
        }
        s_shift = 1;
        s_shiftPhase = ShiftPhase::PushingForward;
        s_testReplay = makeShiftCandidate(s_bestReplay, s_targetIdx, s_shift);
        this->resetLevel();
    }

    void handleShiftMacroStep() {
        if (s_shiftPhase == ShiftPhase::Calibrating) {
            if (s_won) {
                s_targetIdx = static_cast<size_t>(-1);
                this->nextShiftInput();
            } else {
                s_offset = (s_offset == 0) ? 1 : (s_offset > 0 ? -s_offset : -s_offset + 1);
                if (std::abs(s_offset) > 10) {
                    s_mode = SolverMode::None;
                    FLAlertLayer::create("Sync Error", "Baseline input.gdr2 failed! Turn OFF Replay playback.", "OK")->show();
                    return;
                }
                this->resetLevel();
            }
            return;
        }

        if (s_shiftPhase == ShiftPhase::PushingForward) {
            int maxS = maxShiftFor(s_bestReplay, s_targetIdx);
            if (s_won && s_shift < maxS) {
                s_shift = std::min(maxS, s_shift + 2);
                s_testReplay = makeShiftCandidate(s_bestReplay, s_targetIdx, s_shift);
                this->resetLevel();
                return;
            }
            if (s_won) {
                s_bestReplay = s_testReplay;
                s_totalFrames += s_shift;
                s_shiftedCount++;
                this->nextShiftInput();
            } else {
                s_shiftPhase = ShiftPhase::WalkingBackward;
                if (--s_shift <= 0) { this->nextShiftInput(); return; }
                s_testReplay = makeShiftCandidate(s_bestReplay, s_targetIdx, s_shift);
                this->resetLevel();
            }
            return;
        }

        if (s_shiftPhase == ShiftPhase::WalkingBackward) {
            if (s_won) {
                s_bestReplay = s_testReplay;
                s_totalFrames += s_shift;
                s_shiftedCount++;
                this->nextShiftInput();
            } else {
                if (--s_shift <= 0) { this->nextShiftInput(); return; }
                s_testReplay = makeShiftCandidate(s_bestReplay, s_targetIdx, s_shift);
                this->resetLevel();
            }
        }
    }

    void handleFromScratchStep() {
        if (s_won) {
            s_bestReplay = s_testReplay;
            s_mode = SolverMode::None;
            exportAndNotify(
                s_bestReplay,
                fmt::format("Beat level from scratch with <cg>{}</c> clicks!\nSaved <cg>latest_clicks.gdr2</c>.", s_bestReplay.inputs.size() / 2)
            );
            return;
        }

        if (s_scratchPhase == ScratchPhase::CoastingToDeath) {
            // Died at s_deathFrame with zero new inputs; start searching backward from s_deathFrame - 1
            s_lastDeathFrame = s_deathFrame;
            s_candidateClickFrame = s_lastDeathFrame - 1;
            s_holdIdx = 0;

            if (s_candidateClickFrame <= s_lastSafeFrame) {
                s_mode = SolverMode::None;
                exportAndNotify(
                    s_bestReplay,
                    fmt::format("Stopped at frame <cy>{}</c> (unsolvable obstacle).\nPartial route saved to <cg>latest_clicks.gdr2</c>.", s_lastDeathFrame)
                );
                return;
            }

            s_scratchPhase = ScratchPhase::SearchingClick;
            s_testReplay = makeScratchCandidate(s_bestReplay, s_candidateClickFrame, kHoldDurations[s_holdIdx]);
            this->resetLevel();
            return;
        }

        if (s_scratchPhase == ScratchPhase::SearchingClick) {
            // Did this candidate click survive meaningfully past the old death frame (+25 frames)?
            if (s_deathFrame > s_lastDeathFrame + 25) {
                // Found the latest surviving click for this obstacle! Lock it in and coast to the next obstacle
                s_bestReplay = s_testReplay;
                s_lastSafeFrame = static_cast<int>(s_bestReplay.inputs.back().frame);
                s_scratchPhase = ScratchPhase::CoastingToDeath;
                this->resetLevel();
                return;
            }

            // Try next hold duration at the same frame, or step 1 frame earlier
            s_holdIdx++;
            if (s_holdIdx >= kHoldDurations.size()) {
                s_holdIdx = 0;
                s_candidateClickFrame -= 1;
            }

            if (s_candidateClickFrame <= s_lastSafeFrame || (s_lastDeathFrame - s_candidateClickFrame) > 360) {
                s_mode = SolverMode::None;
                exportAndNotify(
                    s_bestReplay,
                    fmt::format("Stopped near frame <cy>{}</c> after <cy>{}</c> clicks.\nPartial route saved to <cg>latest_clicks.gdr2</c>.", s_lastDeathFrame, s_bestReplay.inputs.size() / 2)
                );
                return;
            }

            s_testReplay = makeScratchCandidate(s_bestReplay, s_candidateClickFrame, kHoldDurations[s_holdIdx]);
            this->resetLevel();
        }
    }

    void postUpdate(float dt) {
        if (s_mode == SolverMode::None) { PlayLayer::postUpdate(dt); return; }

        float fps = s_bestReplay.framerate > 0.f ? s_bestReplay.framerate : 240.f;
        float fixedDt = 1.f / fps;
        int effOffset = (s_mode == SolverMode::ShiftMacro) ? s_offset : 0;

        for (int step = 0; step < 30; ++step) {
            int effFrame = s_simFrame + effOffset;
            while (s_playIdx < s_testReplay.inputs.size() &&
                   static_cast<int64_t>(s_testReplay.inputs[s_playIdx].frame) <= effFrame) {
                auto& inp = s_testReplay.inputs[s_playIdx++];
                handleButton(inp.down, inp.button, !inp.player2);
            }
            PlayLayer::postUpdate(fixedDt);
            s_simFrame++;
            if (s_died || s_won) break;
        }

        if (!s_died && !s_won) return;

        if (s_mode == SolverMode::ShiftMacro) {
            this->handleShiftMacroStep();
        } else if (s_mode == SolverMode::FromScratch) {
            this->handleFromScratchStep();
        }
    }
};

class $modify(MyPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        if (s_mode != SolverMode::None) s_mode = SolverMode::None;

        auto win = CCDirector::sharedDirector()->getWinSize();
        auto menu = CCMenu::create();
        menu->setPosition({ 0.f, 0.f });
        menu->setID("latest-clicks-menu"_spr);
        this->addChild(menu, 100);

        auto btn = CCMenuItemSpriteExtra::create(
            CircleButtonSprite::createWithSpriteFrameName("GJ_timeIcon_001.png", 1.f, CircleBaseColor::Pink, CircleBaseSize::Small),
            this, menu_selector(MyPauseLayer::onOpen)
        );
        btn->setPosition({ win.width - 36.f, win.height - 185.f });
        menu->addChild(btn);
    }

    void onOpen(CCObject*) { LatestClicksPopup::create()->show(); }
};
