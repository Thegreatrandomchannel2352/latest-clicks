#include <Geode/Geode.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/ui/Popup.hpp>
#include <gdr/gdr.hpp>

using namespace geode::prelude;

struct ShiftReplay : gdr::Replay<ShiftReplay, gdr::Input<>> {
    ShiftReplay() : Replay("LatestClicks", 1) {}
};

enum class TestState {
    Idle,
    RunningAttempt
};

static TestState s_state = TestState::Idle;
static ShiftReplay s_bestReplay;
static ShiftReplay s_testReplay;
static size_t s_targetInputIdx = 0;
static size_t s_playbackIdx = 0;
static bool s_attemptFailed = false;
static bool s_attemptCompleted = false;
static int s_lastFrame = 0;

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
            "Outputs latest_clicks.gdr2 for Silicate", "goldFont.fnt"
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
                "Put a working Silicate replay named <cy>input.gdr2</c> in the mod folder first!",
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
        s_testReplay = s_bestReplay;
        s_testReplay.inputs[0].frame += 1;
        s_state = TestState::RunningAttempt;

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
        if (s_state == TestState::RunningAttempt && player == m_player1) {
            s_attemptFailed = true;
        }
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        if (s_state == TestState::RunningAttempt) {
            s_attemptCompleted = true;
        }
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        if (s_state == TestState::RunningAttempt) {
            s_playbackIdx = 0;
            s_attemptFailed = false;
            s_attemptCompleted = false;
            s_lastFrame = -1;
        }
    }

    void postUpdate(float dt) {
        if (s_state != TestState::RunningAttempt) {
            PlayLayer::postUpdate(dt);
            return;
        }

        for (int step = 0; step < 30; ++step) {
            PlayLayer::postUpdate(dt);

            int currentFrame = static_cast<int>(m_gameState.m_currentProgress);
            if (currentFrame != s_lastFrame) {
                s_lastFrame = currentFrame;
                while (s_playbackIdx < s_testReplay.inputs.size() &&
                       s_testReplay.inputs[s_playbackIdx].frame <= currentFrame) {
                    auto& inp = s_testReplay.inputs[s_playbackIdx];
                    handleButton(inp.down, inp.button, !inp.player2);
                    s_playbackIdx++;
                }
            }

            if (s_attemptFailed || s_attemptCompleted) {
                break;
            }
        }

        if (s_attemptFailed || s_attemptCompleted) {
            if (s_attemptCompleted) {
                s_bestReplay = s_testReplay;
            } else {
                s_testReplay = s_bestReplay;
                s_targetInputIdx++;
            }

            while (s_targetInputIdx < s_bestReplay.inputs.size()) {
                uint64_t nextLimit = UINT64_MAX;
                for (size_t j = s_targetInputIdx + 1; j < s_bestReplay.inputs.size(); ++j) {
                    if (s_bestReplay.inputs[j].button == s_bestReplay.inputs[s_targetInputIdx].button &&
                        s_bestReplay.inputs[j].player2 == s_bestReplay.inputs[s_targetInputIdx].player2) {
                        nextLimit = s_bestReplay.inputs[j].frame;
                        break;
                    }
                }

                if (s_bestReplay.inputs[s_targetInputIdx].frame + 1 < nextLimit) {
                    break;
                }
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
                    "Saved optimized macro to <cg>latest_clicks.gdr2</c>. Load it in Silicate!",
                    "OK"
                )->show();
                return;
            }

            s_testReplay = s_bestReplay;
            s_testReplay.inputs[s_targetInputIdx].frame += 1;
            this->resetLevel();
        }
    }
};

class $modify(MyPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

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
