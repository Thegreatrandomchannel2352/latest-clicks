#include <Geode/Geode.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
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
    FromScratch,
    ShiftMacro
};

enum class TestState {
    Idle,
    Calibrating,
    CoastingToDeath,
    ScratchBacktracking,
    MacroPushingForward,
    MacroWalkingBackward
};

static SolverMode s_mode = SolverMode::None;
static TestState s_state = TestState::Idle;

static ShiftReplay s_bestReplay;
static ShiftReplay s_testReplay;

static size_t s_playIdx = 0;
static bool s_died = false;
static bool s_won = false;
static int s_simFrame = 0;
static int s_offset = 0;

// Checkpoint state
static int s_cpFrame = 0;
static size_t s_cpPlayIdx = 0;
static bool s_pendingCheckpoint = false;

// From-scratch solver state
static int s_deathFrame = 0;
static int s_tryFrame = 0;
static size_t s_holdIdx = 0;
static const std::vector<int> s_holdDurations = { 2, 12, 30, 70, 140 };

// Shift-macro solver state
static size_t s_targetIdx = 0;
static int s_shift = 0;
static int s_totalFrames = 0;
static int s_shiftedCount = 0;

static ShiftReplay makeMacroCandidate(const ShiftReplay& base, size_t idx, int shift) {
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

static int maxMacroShiftFor(const ShiftReplay& base, size_t idx) {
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

static ShiftReplay makeScratchCandidate(const ShiftReplay& base, int pressFrame, int holdLen) {
    ShiftReplay c = base;
    uint64_t pFrame = static_cast<uint64_t>(std::max(0, pressFrame));
    uint64_t rFrame = pFrame + static_cast<uint64_t>(std::max(1, holdLen));
    c.inputs.push_back(gdr::Input<>(pFrame, 1, false, true));
    c.inputs.push_back(gdr::Input<>(rFrame, 1, false, false));
    std::sort(c.inputs.begin(), c.inputs.end(), [](const auto& a, const auto& b) {
        if (a.frame != b.frame) return a.frame < b.frame;
        return a.down && !b.down;
    });
    return c;
}

class LatestClicksPopup : public Popup {
protected:
    bool init() override {
        if (!Popup::init(360.f, 195.f)) return false;
        this->setTitle("Latest Clicks Generator v2.1");

        auto win = m_mainLayer->getContentSize();
        bool hasInput = (Mod::get()->getSaveDir() / "input.gdr2").exists();
        auto status = CCLabelBMFont::create(
            hasInput ? "input.gdr2 detected (Practice Checkpoints ON)" : "No input.gdr2 (From Scratch ready!)",
            "bigFont.fnt"
        );
        status->setScale(0.38f);
        status->setPosition({ win.width / 2.f, win.height / 2.f + 30.f });
        m_mainLayer->addChild(status);

        auto hint = CCLabelBMFont::create(
            "Spams Practice checkpoints after each solved click/release", "goldFont.fnt"
        );
        hint->setScale(0.40f);
        hint->setPosition({ win.width / 2.f, win.height / 2.f + 8.f });
        m_mainLayer->addChild(hint);

        auto menu = CCMenu::create();
        menu->setPosition({ win.width / 2.f, 45.f });
        m_mainLayer->addChild(menu);

        auto fBtn = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Folder", "goldFont.fnt", "GJ_button_04.png", 0.72f),
            this, menu_selector(LatestClicksPopup::onOpenFolder)
        );
        fBtn->setPosition({ -112.f, 0.f });
        menu->addChild(fBtn);

        auto scratchBtn = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("From Scratch", "goldFont.fnt", "GJ_button_02.png", 0.72f),
            this, menu_selector(LatestClicksPopup::onStartScratch)
        );
        scratchBtn->setPosition({ 0.f, 0.f });
        menu->addChild(scratchBtn);

        auto shiftBtn = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Shift Macro", "goldFont.fnt", "GJ_button_01.png", 0.72f),
            this, menu_selector(LatestClicksPopup::onStartMacro)
        );
        shiftBtn->setPosition({ 112.f, 0.f });
        menu->addChild(shiftBtn);

        return true;
    }

    void onOpenFolder(CCObject*) { file::openFolder(Mod::get()->getSaveDir()); }

    void launchSolver(SolverMode mode) {
        s_mode = mode;
        s_cpFrame = 0;
        s_cpPlayIdx = 0;
        s_pendingCheckpoint = false;
        s_offset = 0;
        s_totalFrames = 0;
        s_shiftedCount = 0;

        if (mode == SolverMode::FromScratch) {
            s_bestReplay = ShiftReplay();
            s_bestReplay.framerate = 240.f;
            s_testReplay = s_bestReplay;
            s_state = TestState::CoastingToDeath;
        } else {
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
        }

        this->onClose(nullptr);

        if (auto pl = PlayLayer::get()) {
            if (auto pause = CCScene::get()->getChildByType<PauseLayer>(0)) pause->onResume(nullptr);
            pl->togglePracticeMode(true);
            pl->removeAllCheckpoints();
            pl->resetLevel();
        }
    }

    void onStartScratch(CCObject*) { this->launchSolver(SolverMode::FromScratch); }
    void onStartMacro(CCObject*) { this->launchSolver(SolverMode::ShiftMacro); }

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
        if (s_state != TestState::Idle && p == m_player1) s_died = true;
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        if (s_state != TestState::Idle) s_won = true;
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        if (s_state != TestState::Idle) {
            s_died = false;
            s_won = false;
            // If Practice Mode has an active checkpoint, restore frame & input index to that checkpoint!
            if (m_isPracticeMode && m_checkpointArray && m_checkpointArray->count() > 0 && s_cpFrame > 0) {
                s_simFrame = s_cpFrame;
                s_playIdx = s_cpPlayIdx;
            } else {
                s_simFrame = 0;
                s_playIdx = 0;
            }
        }
    }

    void finishAndSave(const std::string& msg) {
        s_state = TestState::Idle;
        s_mode = SolverMode::None;
        auto out = s_bestReplay.exportData();
        if (out.isOk()) {
            (void)file::writeBinary(Mod::get()->getSaveDir() / "latest_clicks.gdr2", out.unwrap());
        }
        FLAlertLayer::create("Latest Clicks Complete!", msg, "OK")->show();
    }

    void dropSolvedCheckpoint(int upToFrame) {
        // Re-sync checkpoint state to current frame after a solved press/release
        this->markCheckpoint();
        s_cpFrame = s_simFrame;
        s_cpPlayIdx = s_playIdx;
        s_pendingCheckpoint = false;
    }

    void nextMacroInput() {
        s_targetIdx++;
        while (s_targetIdx < s_bestReplay.inputs.size() && maxMacroShiftFor(s_bestReplay, s_targetIdx) <= 0) {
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
        s_state = TestState::MacroPushingForward;
        s_testReplay = makeMacroCandidate(s_bestReplay, s_targetIdx, s_shift);
        this->resetLevel();
    }

    void postUpdate(float dt) {
        if (s_state == TestState::Idle) { PlayLayer::postUpdate(dt); return; }

        float fps = s_bestReplay.framerate > 0.f ? s_bestReplay.framerate : 240.f;
        float fixedDt = 1.f / fps;

        for (int step = 0; step < 30; ++step) {
            int effFrame = s_simFrame + s_offset;
            while (s_playIdx < s_testReplay.inputs.size() &&
                   static_cast<int64_t>(s_testReplay.inputs[s_playIdx].frame) <= effFrame) {
                auto& inp = s_testReplay.inputs[s_playIdx++];
                handleButton(inp.down, inp.button, !inp.player2);
            }

            PlayLayer::postUpdate(fixedDt);
            s_simFrame++;

            // In FromScratch backtracking, if we survived 60 frames past the old death frame, lock it in & drop a checkpoint!
            if (s_state == TestState::ScratchBacktracking && s_simFrame > s_deathFrame + 60) {
                s_bestReplay = s_testReplay;
                this->dropSolvedCheckpoint(s_simFrame);
                s_state = TestState::CoastingToDeath;
                break;
            }

            if (s_died || s_won) break;
        }

        if (!s_died && !s_won) return;

        // --- MODE 1: FROM SCRATCH (NO PRESET MACRO) ---
        if (s_mode == SolverMode::FromScratch) {
            if (s_won) {
                this->finishAndSave(fmt::format(
                    "Generated <cy>{}</c> latest-possible inputs from scratch!\nSaved <cg>latest_clicks.gdr2</c>.",
                    s_bestReplay.inputs.size()
                ));
                return;
            }

            if (s_state == TestState::CoastingToDeath) {
                s_deathFrame = s_simFrame;
                s_tryFrame = s_deathFrame - 1;
                s_holdIdx = 0;
                if (s_tryFrame <= s_cpFrame) {
                    // Revert last checkpoint if trapped in a dead-end
                    if (m_checkpointArray && m_checkpointArray->count() > 0) {
                        this->removeLastCheckpoint();
                    }
                    s_cpFrame = 0;
                    s_cpPlayIdx = 0;
                    if (s_bestReplay.inputs.size() >= 2) {
                        s_bestReplay.inputs.pop_back();
                        s_bestReplay.inputs.pop_back();
                    }
                    s_testReplay = s_bestReplay;
                    this->resetLevel();
                    return;
                }
                s_state = TestState::ScratchBacktracking;
                s_testReplay = makeScratchCandidate(s_bestReplay, s_tryFrame, s_holdDurations[s_holdIdx]);
                this->resetLevel();
                return;
            }

            if (s_state == TestState::ScratchBacktracking) {
                // Died before reaching s_deathFrame + 60: try next hold duration, then step -1 frame earlier
                s_holdIdx++;
                if (s_holdIdx >= s_holdDurations.size()) {
                    s_holdIdx = 0;
                    s_tryFrame--;
                }
                if (s_tryFrame <= s_cpFrame) {
                    if (m_checkpointArray && m_checkpointArray->count() > 0) {
                        this->removeLastCheckpoint();
                    }
                    s_cpFrame = 0;
                    s_cpPlayIdx = 0;
                    if (s_bestReplay.inputs.size() >= 2) {
                        s_bestReplay.inputs.pop_back();
                        s_bestReplay.inputs.pop_back();
                    }
                    s_testReplay = s_bestReplay;
                    s_state = TestState::CoastingToDeath;
                    this->resetLevel();
                    return;
                }
                s_testReplay = makeScratchCandidate(s_bestReplay, s_tryFrame, s_holdDurations[s_holdIdx]);
                this->resetLevel();
                return;
            }
        }

        // --- MODE 2: SHIFT MACRO WITH CHECKPOINTS ---
        if (s_state == TestState::Calibrating) {
            if (s_won) {
                s_targetIdx = static_cast<size_t>(-1);
                this->nextMacroInput();
            } else {
                s_offset = (s_offset == 0) ? 1 : (s_offset > 0 ? -s_offset : -s_offset + 1);
                if (std::abs(s_offset) > 10) {
                    s_state = TestState::Idle;
                    FLAlertLayer::create("Sync Error", "Baseline input.gdr2 failed! Turn OFF Mega Hack Replay playback.", "OK")->show();
                    return;
                }
                this->resetLevel();
            }
            return;
        }

        if (s_state == TestState::MacroPushingForward) {
            int maxS = maxMacroShiftFor(s_bestReplay, s_targetIdx);
            if (s_won && s_shift < maxS) {
                s_shift = std::min(maxS, s_shift + 2);
                s_testReplay = makeMacroCandidate(s_bestReplay, s_targetIdx, s_shift);
                this->resetLevel();
                return;
            }
            if (s_won) {
                s_bestReplay = s_testReplay;
                s_totalFrames += s_shift;
                s_shiftedCount++;
                this->nextMacroInput();
            } else {
                s_state = TestState::MacroWalkingBackward;
                if (--s_shift <= 0) { this->nextMacroInput(); return; }
                s_testReplay = makeMacroCandidate(s_bestReplay, s_targetIdx, s_shift);
                this->resetLevel();
            }
            return;
        }

        if (s_state == TestState::MacroWalkingBackward) {
            if (s_won) {
                s_bestReplay = s_testReplay;
                s_totalFrames += s_shift;
                s_shiftedCount++;
                this->nextMacroInput();
            } else {
                if (--s_shift <= 0) { this->nextMacroInput(); return; }
                s_testReplay = makeMacroCandidate(s_bestReplay, s_targetIdx, s_shift);
                this->resetLevel();
            }
        }
    }
};

class $modify(MyPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        if (s_state != TestState::Idle) {
            s_state = TestState::Idle;
            s_mode = SolverMode::None;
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

    void onOpen(CCObject*) { LatestClicksPopup::create()->show(); }
};
