#include <Geode/Geode.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/ui/Popup.hpp>
#include <gdr/gdr.hpp>
#include <cmath>

using namespace geode::prelude;

struct ShiftReplay : gdr::Replay<ShiftReplay, gdr::Input<>> {
    ShiftReplay() : Replay("LatestClicks", 1) {}
};

enum class TestState {
    Idle,
    Calibrating,
    PushingForward,
    WalkingBackward
};

static TestState s_state = TestState::Idle;
static ShiftReplay s_bestReplay;
static ShiftReplay s_testReplay;
static size_t s_targetInputIdx = 0;
static size_t s_playbackIdx = 0;
static bool s_attemptFailed = false;
static bool s_attemptCompleted = false;
static int s_simFrame = 0;
static int s_frameOffset = 0;
static int s_currentShiftAmount = 0;
static int s_totalShiftedFrames = 0;
static int s_shiftedInputsCount = 0;

static ShiftReplay buildShiftedCandidate(const ShiftReplay& base, size_t idx, int shift) {
    ShiftReplay candidate = base;
    if (idx >= candidate.inputs.size() || shift <= 0) return candidate;

    auto& target = candidate.inputs[idx];
    target.frame += static_cast<uint64_t>(shift);

    if (target.down) {
        for (size_t j = idx + 1; j < candidate.inputs.size(); ++j) {
            if (!candidate.inputs[j].down &&
                candidate.inputs[j].button == target.button &&
                candidate.inputs[j].player2 == target.player2) {
                candidate.inputs[j].frame += static_cast<uint64_t>(shift);
                break;
            }
        }
    }
    return candidate;
}

static int getMaxAllowedShift(const ShiftReplay& base, size_t idx) {
    if (idx >= base.inputs.size()) return 0;
    const auto& target = base.inputs[idx];

    if (target.down) {
        size_t relIdx = SIZE_MAX;
        for (size_t j = idx + 1; j < base.inputs.size(); ++j) {
            if (!base.inputs[j].down &&
                base.inputs[j].button == target.button &&
                base.inputs[j].player2 == target.player2) {
                relIdx = j;
                break;
            }
        }
        if (relIdx != SIZE_MAX) {
            for (size_t k = relIdx + 1; k < base.inputs.size(); ++k) {
                if (base.inputs[k].button == target.button &&
                    base.inputs[k].player2 == target.player2) {
                    int gap = static_cast<int>(base.inputs[k].frame) - static_cast<int>(base.inputs[relIdx].frame) - 1;
                    return std::max(0, std::min(gap, 480));
                }
            }
        }
        return 480;
    } else {
        for (size_t j = idx + 1; j < base.inputs.size(); ++j) {
            if (base.inputs[j].button == target.button &&
                base.inputs[j].player2 == target.player2) {
                int gap = static_cast<int>(base.inputs[j].frame) - static_cast<int>(target.frame) - 1;
                return std::max(0, std::min(gap, 480));
            }
        }
        return 480;
    }
}

class LatestClicksPopup : public Popup {
protected:
    CCLabelBMFont* m_statusLabel = nullptr;

    bool init() override {
        if (!Popup::init(340.f, 180.f)) return false;

        this->setTitle("Latest Clicks Generator");

        auto winSize = m_mainLayer->getContentSize();
        auto saveDir = Mod::get()->getSaveDir();
        auto inputPath = saveDir / "input.gdr2";

        bool hasInput = inputPath.exists();
        std::string statusText = hasInput
            ? "Found input.gdr2! Ready to generate."
            : "Place input.gdr2 in the mod folder first.";

        m_statusLabel = CCLabelBMFont::create(statusText.c_str(), "bigFont.fnt");
        m_statusLabel->setScale(0.42f);
        m_statusLabel->setPosition({ winSize.width / 2.f, winSize.height / 2.f + 22.f });
        m_mainLayer->addChild(m_statusLabel);

        auto hintLabel = CCLabelBMFont::create(
            "Outputs latest_clicks.gdr2 for Mega Hack", "goldFont.fnt"
        );
        hintLabel->setScale(0.45f);
        hintLabel->setPosition({ winSize.width / 2.f, winSize.height / 2.f - 2.f });
        m_mainLayer->addChild(hintLabel);

        auto btnMenu = CCMenu::create();
        btnMenu->setPosition({ winSize.width / 2.f, 45.f });
        m_mainLayer->addChild(btnMenu);

        auto folderSpr = ButtonSprite::create("Open Folder", "goldFont.fnt", "GJ_button_04.png", 0.8f);
        auto folderBtn = CCMenuItemSpriteExtra::create(
            folderSpr, this, menu_selector(LatestClicksPopup::onOpenFolder)
        );
        folderBtn->setPosition({ -85.f, 0.f });
        btnMenu->addChild(folderBtn);

        auto runSpr = ButtonSprite::create("Start Shift", "goldFont.fnt", "GJ_button_01.png", 0.8f);
        auto runBtn = CCMenuItemSpriteExtra::create(
            runSpr, this, menu_selector(LatestClicksPopup::onStartShift)
        );
        runBtn->setPosition({ 85.f, 0.f });
        btnMenu->addChild(runBtn);

        return true;
    }

    void onOpenFolder(CCObject*) {
        file::openFolder(Mod::get()->getSaveDir());
    }

    void onStartShift(CCObject*) {
        auto inputPath = Mod::get()->getSaveDir() / "input.gdr2";
        auto readRes = file::readBinary(inputPath);
        if (!readRes) {
            FLAlertLayer::create(
                "Missing Replay",
                "Put a working Mega Hack replay named <cy>input.gdr2</c> in the mod folder first!",
                "OK"
            )->show();
            return;
        }

        auto res = ShiftReplay::importData(readRes.unwrap());
        if (res.isErr()) {
            FLAlertLayer::create("Error", "Failed to parse input.gdr2.", "OK")->show();
            return;
        }

        s_bestReplay = res.unwrap();
        if (s_bestReplay.inputs.empty()) {
            FLAlertLayer::create("Error", "input.gdr2 has no inputs.", "OK")->show();
            return;
        }

        s_targetInputIdx = 0;
        s_totalShiftedFrames = 0;
        s_shiftedInputsCount = 0;
        s_currentShiftAmount = 0;
        s_frameOffset = 0;
        s_testReplay = s_bestReplay;
        s_state = TestState::Calibrating;

        this->onClose(nullptr);

        if (auto pl = PlayLayer::get()) {
            if (auto pause = CCScene::get()->getChildByType<PauseLayer>(0)) {
                pause->onResume(nullptr);
            }
            pl->resetLevel();
        }
    }

public:
    static LatestClicksPopup* create() {
        auto ret = new LatestClicksPopup();
        if (ret && ret->init()) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

class $modify(MyPlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        PlayLayer::destroyPlayer(player, object);
        if (s_state != TestState::Idle && player == m_player1) {
            s_attemptFailed = true;
        }
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        if (s_state != TestState::Idle) {
            s_attemptCompleted = true;
        }
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        if (s_state != TestState::Idle) {
            s_playbackIdx = 0;
            s_attemptFailed = false;
            s_attemptCompleted = false;
            s_simFrame = 0;
        }
    }

    void advanceToNextInput() {
        s_targetInputIdx++;
        while (s_targetInputIdx < s_bestReplay.inputs.size() &&
               getMaxAllowedShift(s_bestReplay, s_targetInputIdx) <= 0) {
            s_targetInputIdx++;
        }

        if (s_targetInputIdx >= s_bestReplay.inputs.size()) {
            s_state = TestState::Idle;
            auto outputPath = Mod::get()->getSaveDir() / "latest_clicks.gdr2";
            auto outData = s_bestReplay.exportData();
            if (outData.isOk()) {
                (void)file::writeBinary(outputPath, outData.unwrap());
            }
            FLAlertLayer::create(
                "Latest Clicks Complete!",
                fmt::format(
                    "Shifted <cy>{}</c> actions by <cg>+{}</c> total frames!\nSaved to <cg>latest_clicks.gdr2</c>.",
                    s_shiftedInputsCount,
                    s_totalShiftedFrames
                ),
                "OK"
            )->show();
            return;
        }

        s_currentShiftAmount = 1;
        s_state = TestState::PushingForward;
        s_testReplay = buildShiftedCandidate(s_bestReplay, s_targetInputIdx, s_currentShiftAmount);
        this->resetLevel();
    }

    void postUpdate(float dt) {
        if (s_state == TestState::Idle) {
            PlayLayer::postUpdate(dt);
            return;
        }

        float fps = s_bestReplay.framerate > 0.f ? s_bestReplay.framerate : 240.f;
        float fixedDt = 1.f / fps;

        for (int step = 0; step < 30; ++step) {
            int effectiveFrame = s_simFrame + s_frameOffset;
            while (s_playbackIdx < s_testReplay.inputs.size() &&
                   static_cast<int64_t>(s_testReplay.inputs[s_playbackIdx].frame) <= effectiveFrame) {
                auto& inp = s_testReplay.inputs[s_playbackIdx];
                handleButton(inp.down, inp.button, !inp.player2);
                s_playbackIdx++;
            }

            PlayLayer::postUpdate(fixedDt);
            s_simFrame++;

            if (s_attemptFailed || s_attemptCompleted) {
                break;
            }
        }

        if (!s_attemptFailed && !s_attemptCompleted) {
            return;
        }

        if (s_state == TestState::Calibrating) {
            if (s_attemptCompleted) {
                s_targetInputIdx = static_cast<size_t>(-1);
                this->advanceToNextInput();
                return;
            } else {
                if (s_frameOffset == 0) s_frameOffset = 1;
                else if (s_frameOffset > 0) s_frameOffset = -s_frameOffset;
                else s_frameOffset = -s_frameOffset + 1;

                if (std::abs(s_frameOffset) > 10) {
                    s_state = TestState::Idle;
                    FLAlertLayer::create(
                        "Sync Error",
                        "Baseline input.gdr2 did not beat the level! Turn OFF Mega Hack Replay playback and match TPS.",
                        "OK"
                    )->show();
                    return;
                }
                this->resetLevel();
                return;
            }
        }

        if (s_state == TestState::PushingForward) {
            int maxShift = getMaxAllowedShift(s_bestReplay, s_targetInputIdx);
            if (s_attemptCompleted && s_currentShiftAmount < maxShift) {
                s_currentShiftAmount = std::min(maxShift, s_currentShiftAmount + 2);
                s_testReplay = buildShiftedCandidate(s_bestReplay, s_targetInputIdx, s_currentShiftAmount);
                this->resetLevel();
                return;
            }

            if (s_attemptCompleted) {
                s_bestReplay = s_testReplay;
                s_totalShiftedFrames += s_currentShiftAmount;
                s_shiftedInputsCount += 1;
                this->advanceToNextInput();
                return;
            } else {
                s_state = TestState::WalkingBackward;
                s_currentShiftAmount -= 1;
                if (s_currentShiftAmount <= 0) {
                    this->advanceToNextInput();
                    return;
                }
                s_testReplay = buildShiftedCandidate(s_bestReplay, s_targetInputIdx, s_currentShiftAmount);
                this->resetLevel();
                return;
            }
        }

        if (s_state == TestState::WalkingBackward) {
            if (s_attemptCompleted) {
                s_bestReplay = s_testReplay;
                s_totalShiftedFrames += s_currentShiftAmount;
                s_shiftedInputsCount += 1;
                this->advanceToNextInput();
                return;
            } else {
                s_currentShiftAmount -= 1;
                if (s_currentShiftAmount <= 0) {
                    this->advanceToNextInput();
                    return;
                }
                s_testReplay = buildShiftedCandidate(s_bestReplay, s_targetInputIdx, s_currentShiftAmount);
                this->resetLevel();
                return;
            }
        }
    }
};

class $modify(MyPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        if (s_state != TestState::Idle) {
            s_state = TestState::Idle;
        }

        auto winSize = CCDirector::sharedDirector()->getWinSize();

        auto menu = CCMenu::create();
        menu->setPosition({ 0.f, 0.f });
        menu->setID("latest-clicks-menu"_spr);
        this->addChild(menu, 100);

        auto spr = CircleButtonSprite::createWithSpriteFrameName(
            "GJ_timeIcon_001.png", 1.f, CircleBaseColor::Pink, CircleBaseSize::Small
        );
        auto btn = CCMenuItemSpriteExtra::create(
            spr, this, menu_selector(MyPauseLayer::onOpenLatestClicks)
        );
        btn->setPosition({ winSize.width - 36.f, winSize.height - 185.f });
        menu->addChild(btn);
    }

    void onOpenLatestClicks(CCObject*) {
        LatestClicksPopup::create()->show();
    }
};
