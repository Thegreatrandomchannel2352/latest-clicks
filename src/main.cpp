#include <Geode/Geode.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <gdr/gdr.hpp>

using namespace geode::prelude;

struct ShiftReplay : gdr::Replay<ShiftReplay, gdr::Input<>> {
    ShiftReplay() : Replay("LatestClicks", "1.0") {}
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

        // Run multiple physics steps per render frame to speed up testing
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
                // Shift succeeded across the whole level; keep it and push +1 tick further
                s_bestReplay = s_testReplay;
            } else {
                // Crashed: revert target input to last surviving frame and move to next input
                s_testReplay = s_bestReplay;
                s_targetInputIdx++;
            }

            // Advance past any inputs that cannot shift further without overlapping the next input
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
                // All inputs optimized! Export final replay
                s_state = TestState::Idle;
                auto outputPath = Mod::get()->getSaveDir() / "latest_clicks.gdr2";
                auto outData = s_bestReplay.exportData();
                if (outData) {
                    (void)file::writeBinary(outputPath, outData.unwrap());
                }
                FLAlertLayer::create(
                    "Latest Clicks Complete!",
                    "Saved optimized macro to <cg>latest_clicks.gdr2</c>. Load it in Silicate!",
                    "OK"
                )->show();
                return;
            }

            // Prepare next +1 tick shift test
            s_testReplay = s_bestReplay;
            s_testReplay.inputs[s_targetInputIdx].frame += 1;
            this->resetLevel();
        }
    }
};

class $modify(MyPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto menu = this->getChildByID("left-button-menu");
        if (!menu) return;

        auto spr = CircleButtonSprite::createWithSpriteFrameName(
            "GJ_playBtn2_001.png", 1.f, CircleBaseColor::Green, CircleBaseSize::Small
        );
        auto btn = CCMenuItemSpriteExtra::create(
            spr, this, menu_selector(MyPauseLayer::onShiftClicks)
        );
        menu->addChild(btn);
        menu->updateLayout();
    }

    void onShiftClicks(CCObject*) {
        auto saveDir = Mod::get()->getSaveDir();
        auto inputPath = saveDir / "input.gdr2";

        auto readRes = file::readBinary(inputPath);
        if (!readRes) {
            FLAlertLayer::create(
                "Missing Replay",
                "Put a working macro named <cy>input.gdr2</c> inside:\n" + inputPath.string(),
                "OK"
            )->show();
            return;
        }

        auto res = ShiftReplay::importData(readRes.unwrap());
        if (!res) {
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

        if (auto pl = PlayLayer::get()) {
            this->onResume(nullptr);
            pl->resetLevel();
        }
    }
};
