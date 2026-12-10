#include <Geode/Geode.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <gdr/gdr.hpp>
#include <fstream>

using namespace geode::prelude;

struct ShiftReplay : gdr::Replay<ShiftReplay, gdr::Input<>> {
    ShiftReplay() : Replay("LatestClicks", "1.0") {}
};

static bool s_testing = false;
static bool s_died = false;
static ShiftReplay s_replay;
static size_t s_inputIndex = 0;

class $modify(MyPlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        PlayLayer::destroyPlayer(player, object);
        if (s_testing && player == m_player1) {
            s_died = true;
        }
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (!s_testing || s_replay.inputs.empty()) return;

        int currentFrame = static_cast<int>(m_gameState.m_currentProgress);
        while (s_inputIndex < s_replay.inputs.size() &&
               s_replay.inputs[s_inputIndex].frame <= currentFrame) {
            auto& inp = s_replay.inputs[s_inputIndex];
            handleButton(inp.down, inp.button, !inp.player2);
            s_inputIndex++;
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
        auto outputPath = saveDir / "latest_clicks.gdr2";

        if (!std::filesystem::exists(inputPath)) {
            FLAlertLayer::create(
                "Missing Replay",
                "Put a working macro named <cy>input.gdr2</c> inside:\n" + inputPath.string(),
                "OK"
            )->show();
            return;
        }

        std::ifstream inFile(inputPath, std::ios::binary);
        std::vector<uint8_t> data(
            (std::istreambuf_iterator<char>(inFile)),
            std::istreambuf_iterator<char>()
        );

        auto res = ShiftReplay::importData(data);
        if (!res) {
            FLAlertLayer::create("Error", "Failed to parse input.gdr2.", "OK")->show();
            return;
        }

        s_replay = res.unwrap();
        for (auto& inp : s_replay.inputs) {
            inp.frame += 1;
        }

        auto outData = s_replay.exportData();
        if (outData) {
            std::ofstream outFile(outputPath, std::ios::binary);
            auto bytes = outData.unwrap();
            outFile.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        }

        FLAlertLayer::create(
            "Done!",
            "Saved shifted macro to <cg>latest_clicks.gdr2</c>. Load it in XDbot or Eclipse to test!",
            "OK"
        )->show();
    }
};
