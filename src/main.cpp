#include <Geode/Geode.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/ui/Popup.hpp>
#include <gdr/gdr.hpp>
#include <cmath>
#include <vector>
#include <algorithm>

using namespace geode::prelude;

struct ShiftReplay : gdr::Replay<ShiftReplay, gdr::Input<>> {
    ShiftReplay() : Replay("LatestClicks", 1) {}
};

enum class SolverMode {
    None,
    ShiftMacro,
    FromScratch
};

enum class TestState {
    Idle,
    Calibrating,
    PushingForward,
    WalkingBackward,
    ScratchCoasting,
    ScratchSolveHold,
    ScratchSolveRelease
};

static SolverMode s_mode = SolverMode::None;
static TestState s_state = TestState::Idle;

static ShiftReplay s_bestReplay;
static ShiftReplay s_testReplay;

static size_t s_targetIdx = 0;
static size_t s_playIdx = 0;
static bool s_died = false;
static bool s_won = false;
static int s_simFrame = 0;
static int s_offset = 0;
static int s_shift = 0;
static int s_totalFrames = 0;
static int s_shiftedCount = 0;
static bool s_inStep = false;
static int s_framesSinceReset = 0;

// Checkpoint state
static int s_cpFrame = 0;
static size_t s_cpPlayIdx = 0;

// From-scratch 3-step solver state (1. Step -> 2. Practice -> 3. Hold -> Release)
static int s_deathFrame = 0;
static int s_tryHoldFrame = 0;
static int s_holdDuration = 12;
static int s_tryReleaseFrame = 0;
static int s_maxReleaseFrame = 0;

static PauseLayer* s_activePauseLayer = nullptr;
static CCLabelBMFont* s_hudLabel = nullptr;

static void updateHud(const std::string& text) {
    if (s_hudLabel) {
        s_hudLabel->setString(text.c_str());
        s_hudLabel->setVisible(s_state != TestState::Idle);
    }
}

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

static ShiftReplay makeScratchCandidate(const ShiftReplay& base, int pressFrame, int releaseFrame) {
    ShiftReplay c = base;
    uint64_t pF = static_cast<uint64_t>(std::max(0, pressFrame));
    uint64_t rF = static_cast<uint64_t>(std::max<int>(pF + 1, releaseFrame));
    c.inputs.push_back(gdr::Input<>(pF, 1, false, true));
    c.inputs.push_back(gdr::Input<>(rF, 1, false, false));
    std::sort(c.inputs.begin(), c.inputs.end(), [](const auto& a, const auto& b) {
        if (a.frame != b.frame) return a.frame < b.frame;
        return a.down && !b.down;
    });
    return c;
}

class LatestClicksPopup : public Popup {
protected:
    bool init() override {
        if (!Popup::init(380.f, 210.f)) return false;
        this->setTitle("Latest Clicks Generator v2.4");

        auto win = m_mainLayer->getContentSize();
        bool hasInput = (Mod::get()->getSaveDir() / "input.gdr2").exists();

        auto status = CCLabelBMFont::create(
            hasInput ? "input.gdr2 found! Pick a solver mode:" : "No input.gdr2 (use From Scratch or Open Folder)",
            "bigFont.fnt"
        );
        status->setScale(0.36f);
        status->setPosition({ win.width / 2.f, win.height - 58.f });
        m_mainLayer->addChild(status);

        auto desc = CCLabelBMFont::create(
            "Priority: 1. Step  2. Practice  3. Hold -> Release",
            "goldFont.fnt"
        );
        desc->setScale(0.42f);
        desc->setPosition({ win.width / 2.f, win.height - 82.f });
        m_mainLayer->addChild(desc);

        // Place all buttons inside m_buttonMenu so Popup's touch priority never blocks clicks
        auto scratchBtn = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("From Scratch", "goldFont.fnt", "GJ_button_01.png", 0.8f),
            this, menu_selector(LatestClicksPopup::onFromScratch)
        );
        scratchBtn->setPosition({ win.width / 2.f - 90.f, 80.f });
        m_buttonMenu->addChild(scratchBtn);

        auto shiftBtn = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Shift Macro", "goldFont.fnt", "GJ_button_02.png", 0.8f),
            this, menu_selector(LatestClicksPopup::onShiftMacro)
        );
        shiftBtn->setPosition({ win.width / 2.f + 90.f, 80.f });
        m_buttonMenu->addChild(shiftBtn);

        auto folderBtn = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Open Folder", "goldFont.fnt", "GJ_button_04.png", 0.75f),
            this, menu_selector(LatestClicksPopup::onOpenFolder)
        );
        folderBtn->setPosition({ win.width / 2.f, 32.f });
        m_buttonMenu->addChild(folderBtn);

        return true;
    }

    void onOpenFolder(CCObject*) {
        file::openFolder(Mod::get()->getSaveDir());
    }

    void launchSolver(SolverMode mode) {
        if (mode == SolverMode::ShiftMacro) {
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
            s_testReplay = s_bestReplay;
            s_targetIdx = 0;
            s_shift = 0;
            s_state = TestState::Calibrating;
        } else {
            s_bestReplay = ShiftReplay();
            s_bestReplay.framerate = 240.f;
            s_testReplay = s_bestReplay;
            s_state = TestState::ScratchCoasting;
        }

        s_mode = mode;
        s_totalFrames = 0;
        s_shiftedCount = 0;
        s_offset = 0;
        s_cpFrame = 0;
        s_cpPlayIdx = 0;
        s_simFrame = 0;
        s_playIdx = 0;
        s_died = false;
        s_won = false;
        s_framesSinceReset = 0;

        auto pausePtr = s_activePauseLayer;
        s_activePauseLayer = nullptr;
        this->onClose(nullptr);

        if (pausePtr) {
            pausePtr->onResume(nullptr);
        }

        Loader::get()->queueInMainThread([]() {
            if (auto pl = PlayLayer::get()) {
                if (!pl->m_isPracticeMode) {
                    pl->togglePracticeMode(true);
                }
                pl->removeAllCheckpoints();
                pl->resetLevel();
                updateHud("Latest Clicks: Starting...");
            }
        });
    }

    void onFromScratch(CCObject*) { this->launchSolver(SolverMode::FromScratch); }
    void onShiftMacro(CCObject*) { this->launchSolver(SolverMode::ShiftMacro); }

public:
    static LatestClicksPopup* create() {
        auto ret = new LatestClicksPopup();
        if (ret && ret->init()) { ret->autorelease(); return ret; }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

class $modify(MyPlayLayer, PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;

        auto win = CCDirector::sharedDirector()->getWinSize();
        s_hudLabel = CCLabelBMFont::create("", "goldFont.fnt");
        s_hudLabel->setScale(0.45f);
        s_hudLabel->setPosition({ win.width / 2.f, win.height - 18.f });
        s_hudLabel->setID("latest-clicks-hud"_spr);
        s_hudLabel->setVisible(false);
        this->addChild(s_hudLabel, 500);

        return true;
    }

    void destroyPlayer(PlayerObject* p, GameObject* o) {
        PlayLayer::destroyPlayer(p, o);
        if (s_state != TestState::Idle && p == m_player1 && s_framesSinceReset >= 12) {
            s_died = true;
        }
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        if (s_state != TestState::Idle) {
            s_won = true;
        }
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        if (s_state != TestState::Idle) {
            s_died = false;
            s_won = false;
            s_framesSinceReset = 0;
            s_simFrame = s_cpFrame;
            s_playIdx = s_cpPlayIdx;
        }
    }
};

class $modify(MyBaseGameLayer, GJBaseGameLayer) {
    void dropPracticeCheckpoint() {
        if (auto pl = PlayLayer::get()) {
            if (!pl->m_player1->m_isDead && pl->m_isPracticeMode && s_simFrame > 20) {
                pl->markCheckpoint();
                s_cpFrame = s_simFrame;
                s_cpPlayIdx = s_playIdx;
            }
        }
    }

    void finishAndSave(const std::string& summary) {
        s_state = TestState::Idle;
        s_mode = SolverMode::None;
        updateHud("");
        auto out = s_bestReplay.exportData();
        if (out.isOk()) {
            (void)file::writeBinary(Mod::get()->getSaveDir() / "latest_clicks.gdr2", out.unwrap());
        }
        FLAlertLayer::create("Latest Clicks Complete!", summary, "OK")->show();
    }

    void advanceShiftInput() {
        auto pl = PlayLayer::get();
        if (!pl) return;

        s_targetIdx++;
        while (s_targetIdx < s_bestReplay.inputs.size() && maxShiftFor(s_bestReplay, s_targetIdx) <= 0) {
            s_targetIdx++;
        }
        if (s_targetIdx >= s_bestReplay.inputs.size()) {
            this->finishAndSave(fmt::format(
                "Shifted <cy>{}</c> actions by <cg>+{}</c> frames!\nSaved <cg>latest_clicks.gdr2</c>.",
                s_shiftedCount, s_totalFrames
            ));
            return;
        }
        s_shift = 1;
        s_state = TestState::PushingForward;
        s_testReplay = makeShiftCandidate(s_bestReplay, s_targetIdx, s_shift);
        pl->resetLevel();
    }

    void update(float dt) {
        auto pl = PlayLayer::get();
        if (s_state == TestState::Idle || s_inStep || !pl) {
            GJBaseGameLayer::update(dt);
            return;
        }

        s_inStep = true;
        float fps = s_bestReplay.framerate > 0.f ? s_bestReplay.framerate : 240.f;
        float fixedDt = 1.f / fps;

        // 1. STEP: Advance up to 24 physics ticks per render frame
        for (int step = 0; step < 24; ++step) {
            if (s_died || s_won || pl->m_player1->m_isDead) {
                if (s_framesSinceReset >= 12) s_died = true;
                break;
            }

            int effFrame = s_simFrame + s_offset;
            while (s_playIdx < s_testReplay.inputs.size() &&
                   static_cast<int64_t>(s_testReplay.inputs[s_playIdx].frame) <= effFrame) {
                auto& inp = s_testReplay.inputs[s_playIdx++];
                handleButton(inp.down, inp.button, !inp.player2);
            }

            GJBaseGameLayer::update(fixedDt);
            s_simFrame++;
            s_framesSinceReset++;

            // 2. PRACTICE: Drop checkpoints as safe progress is made
            if (s_state == TestState::ScratchCoasting && !s_died && !s_won) {
                if (s_simFrame - s_cpFrame >= 180) {
                    this->dropPracticeCheckpoint();
                }
            }

            if ((s_state == TestState::PushingForward || s_state == TestState::WalkingBackward) &&
                !s_died && !s_won && s_targetIdx < s_testReplay.inputs.size()) {
                int targetFrame = static_cast<int>(s_testReplay.inputs[s_targetIdx].frame) - s_offset;
                if (s_simFrame < targetFrame - 30 && s_simFrame - s_cpFrame >= 120) {
                    this->dropPracticeCheckpoint();
                }
            }

            // 3. HOLD -> RELEASE check in FromScratch mode
            if (s_state == TestState::ScratchSolveHold && !s_died && !s_won) {
                int relFrame = s_tryHoldFrame + s_holdDuration;
                if (s_simFrame > std::max(s_deathFrame + 40, relFrame + 10)) {
                    s_maxReleaseFrame = std::max(s_tryHoldFrame + 1, s_simFrame - 12);
                    s_tryReleaseFrame = s_maxReleaseFrame;
                    s_state = TestState::ScratchSolveRelease;
                    s_testReplay = makeScratchCandidate(s_bestReplay, s_tryHoldFrame, s_tryReleaseFrame);
                    pl->resetLevel();
                    break;
                }
            }

            if (s_state == TestState::ScratchSolveRelease && !s_died && !s_won) {
                if (s_simFrame > std::max(s_deathFrame + 50, s_tryReleaseFrame + 15)) {
                    s_bestReplay = s_testReplay;
                    s_shiftedCount++;
                    this->dropPracticeCheckpoint();
                    s_state = TestState::ScratchCoasting;
                    break;
                }
            }

            if (s_died || s_won) break;
        }

        // Update live HUD
        if (s_mode == SolverMode::FromScratch) {
            const char* phase = (s_state == TestState::ScratchCoasting) ? "Coasting" :
                                (s_state == TestState::ScratchSolveHold) ? "Solving Hold" : "Solving Release";
            updateHud(fmt::format("Latest Clicks [{}] | Frame: {} | Clicks: {}", phase, s_simFrame, s_shiftedCount));
        } else {
            updateHud(fmt::format("Latest Clicks [Shift] | Input {}/{} | +{}f", s_targetIdx + 1, s_bestReplay.inputs.size(), s_totalFrames));
        }

        if (!s_died && !s_won) {
            s_inStep = false;
            return;
        }

        // --- MODE A: FROM SCRATCH (1. STEP -> 2. PRACTICE -> 3. HOLD -> RELEASE) ---
        if (s_mode == SolverMode::FromScratch) {
            if (s_won) {
                this->finishAndSave(fmt::format(
                    "Generated <cg>From-Scratch</c> route with <cy>{}</c> latest clicks!\nSaved <cg>latest_clicks.gdr2</c>.",
                    s_shiftedCount
                ));
                s_inStep = false;
                return;
            }

            if (s_state == TestState::ScratchCoasting) {
                s_deathFrame = s_simFrame;
                s_tryHoldFrame = std::max(s_cpFrame, s_deathFrame - 1);
                s_holdDuration = 12;
                s_state = TestState::ScratchSolveHold;
                s_testReplay = makeScratchCandidate(s_bestReplay, s_tryHoldFrame, s_tryHoldFrame + s_holdDuration);
                pl->resetLevel();
                s_inStep = false;
                return;
            }

            if (s_state == TestState::ScratchSolveHold) {
                if (s_holdDuration == 12) {
                    s_holdDuration = 45;
                } else if (s_holdDuration == 45) {
                    s_holdDuration = 2;
                } else {
                    s_holdDuration = 12;
                    s_tryHoldFrame--;
                }

                if (s_tryHoldFrame < s_cpFrame) {
                    if (s_cpFrame > 0 && pl->m_checkpointArray && pl->m_checkpointArray->count() > 0) {
                        pl->removeCheckpoint(true);
                        s_cpFrame = 0;
                        s_cpPlayIdx = 0;
                        s_testReplay = s_bestReplay;
                        s_state = TestState::ScratchCoasting;
                        pl->resetLevel();
                        s_inStep = false;
                        return;
                    }
                    this->finishAndSave(fmt::format(
                        "Stopped at frame {} with <cy>{}</c> clicks saved to <cg>latest_clicks.gdr2</c>.",
                        s_deathFrame, s_shiftedCount
                    ));
                    s_inStep = false;
                    return;
                }

                s_testReplay = makeScratchCandidate(s_bestReplay, s_tryHoldFrame, s_tryHoldFrame + s_holdDuration);
                pl->resetLevel();
                s_inStep = false;
                return;
            }

            if (s_state == TestState::ScratchSolveRelease) {
                s_tryReleaseFrame--;
                if (s_tryReleaseFrame <= s_tryHoldFrame) {
                    s_bestReplay = makeScratchCandidate(s_bestReplay, s_tryHoldFrame, s_tryHoldFrame + 1);
                    s_shiftedCount++;
                    this->dropPracticeCheckpoint();
                    s_state = TestState::ScratchCoasting;
                    pl->resetLevel();
                    s_inStep = false;
                    return;
                }
                s_testReplay = makeScratchCandidate(s_bestReplay, s_tryHoldFrame, s_tryReleaseFrame);
                pl->resetLevel();
                s_inStep = false;
                return;
            }
        }

        // --- MODE B: SHIFT MACRO ---
        if (s_state == TestState::Calibrating) {
            if (s_won) {
                s_targetIdx = static_cast<size_t>(-1);
                this->advanceShiftInput();
            } else {
                s_offset = (s_offset == 0) ? 1 : (s_offset > 0 ? -s_offset : -s_offset + 1);
                if (std::abs(s_offset) > 10) {
                    s_state = TestState::Idle;
                    updateHud("");
                    FLAlertLayer::create("Sync Error", "Baseline input.gdr2 failed! Turn OFF Mega Hack Replay playback.", "OK")->show();
                    s_inStep = false;
                    return;
                }
                pl->resetLevel();
            }
            s_inStep = false;
            return;
        }

        if (s_state == TestState::PushingForward) {
            int maxS = maxShiftFor(s_bestReplay, s_targetIdx);
            if (s_won && s_shift < maxS) {
                s_shift = std::min(maxS, s_shift + 2);
                s_testReplay = makeShiftCandidate(s_bestReplay, s_targetIdx, s_shift);
                pl->resetLevel();
                s_inStep = false;
                return;
            }
            if (s_won) {
                s_bestReplay = s_testReplay;
                s_totalFrames += s_shift;
                s_shiftedCount++;
                this->advanceShiftInput();
            } else {
                s_state = TestState::WalkingBackward;
                if (--s_shift <= 0) { this->advanceShiftInput(); s_inStep = false; return; }
                s_testReplay = makeShiftCandidate(s_bestReplay, s_targetIdx, s_shift);
                pl->resetLevel();
            }
            s_inStep = false;
            return;
        }

        if (s_state == TestState::WalkingBackward) {
            if (s_won) {
                s_bestReplay = s_testReplay;
                s_totalFrames += s_shift;
                s_shiftedCount++;
                this->advanceShiftInput();
            } else {
                if (--s_shift <= 0) { this->advanceShiftInput(); s_inStep = false; return; }
                s_testReplay = makeShiftCandidate(s_bestReplay, s_targetIdx, s_shift);
                pl->resetLevel();
            }
        }

        s_inStep = false;
    }
};

class $modify(MyPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        if (s_state != TestState::Idle) {
            s_state = TestState::Idle;
            s_mode = SolverMode::None;
            updateHud("");
        }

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

    void onOpen(CCObject*) {
        s_activePauseLayer = this;
        LatestClicksPopup::create()->show();
    }
};
