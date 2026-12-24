// Unattended self-test, only built with -DSONGSYNC_AUTOTEST=ON and only for the test copy of the
// game. Plays config/autotest-level.txt (a level string) with the song named in
// config/autotest-song.txt: respawns many times from the start and from three start positions,
// switching between them the way startpos switcher mods do, then closes the game.
// Nearly silent (-54 dB, so a recorder can time the real output), and the player can't die. Results are in the mod's normal log.
#include <Geode/Geode.hpp>
#include <Geode/modify/GJGameLevel.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/utils/file.hpp>

#include <thread>

using namespace geode::prelude;

void AutoPlay_songCheckMenu();

namespace {
constexpr int kRespawns = 40;   // per position
constexpr float kEvery = 0.5f;
std::string s_song;
std::vector<StartPosObject*> s_positions;
int s_step = 0;
bool s_opened = false;
}

class $modify(AutoMenu, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        FMOD::ChannelGroup* group = nullptr;
        auto engine = FMODAudioEngine::sharedEngine();
        if (engine->m_system->getMasterChannelGroup(&group) == FMOD_OK && group) group->setVolume(0.002f);   // -54 dB
        engine->setBackgroundMusicVolume(1.f);
        engine->setEffectsVolume(0.f);
        this->runAction(CCSequence::create(CCDelayTime::create(s_opened ? 1.5f : 32.f),
            CCCallFunc::create(this, callfunc_selector(AutoMenu::next)), nullptr));
        return true;
    }
    void next() {
        if (s_opened) return AutoPlay_songCheckMenu();
        s_opened = true;
        auto const dir = Mod::get()->getConfigDir();
        s_song = file::readString(dir / "autotest-song.txt").unwrapOrDefault();
        auto level = GJGameLevel::create();
        level->m_levelName = "Song Sync self-test";
        level->m_levelString = file::readString(dir / "autotest-level.txt").unwrapOrDefault();
        level->m_levelType = GJLevelType::Editor;
        level->m_songID = 167229;
        CCDirector::get()->replaceScene(PlayLayer::scene(level, false, false));
    }
};

class $modify(GJGameLevel) {
    gd::string getAudioFileName() { return s_song; }
};

class $modify(AutoPlay, PlayLayer) {
    void startGame() {
        PlayLayer::startGame();
        std::vector<StartPosObject*> all;
        for (auto object : CCArrayExt<GameObject*>(m_objects))
            if (object->m_objectID == 31) all.push_back(static_cast<StartPosObject*>(object));
        std::ranges::sort(all, {}, [](auto o) { return o->getPositionX(); });
        s_positions = {nullptr};
        if (all.size() >= 3) for (size_t i : {all.size() / 4, all.size() / 2, all.size() - 2}) s_positions.push_back(all[i]);
        log::info("autotest: {} start positions, using {}", all.size(), s_positions.size() - 1);
        this->schedule(schedule_selector(AutoPlay::respawn), kEvery);
    }
    void respawn(float) {
        int const step = s_step++;
        if (step >= kRespawns * static_cast<int>(s_positions.size())) {
            this->unschedule(schedule_selector(AutoPlay::respawn));
            s_step = 0;
            return extras();
        }
        if (step % kRespawns) return this->resetLevel();
        if (m_currentCheckpoint) { m_currentCheckpoint->release(); m_currentCheckpoint = nullptr; }
        this->setStartPosObject(s_positions[step / kRespawns]);
        this->resetLevel();
        this->startMusic();
    }
    // The other ways a song starts or stops. Each check compares how far the song moved with how
    // much real time passed.
    void extras() {
        auto then = [this](float wait, auto what) {
            auto call = CallFuncExt::create(what);
            CCDirector::get()->getRunningScene()->runAction(CCSequence::create(CCDelayTime::create(wait), call, nullptr));
        };
        switch (s_step++) {
            case 0:
                if (m_currentCheckpoint) { m_currentCheckpoint->release(); m_currentCheckpoint = nullptr; }
                this->setStartPosObject(nullptr); this->resetLevel();
                then(0.6f, [this] { songCheck("after a normal respawn", [this] { extras(); }); }); break;
            case 1:
                this->pauseGame(false);
                then(0.4f, [this] { songCheck("while paused (should be 0)", [this] { extras(); }); }); break;
            case 2:
                if (auto menu = CCDirector::get()->getRunningScene()->getChildByType<PauseLayer>(0)) menu->onResume(nullptr);
                else log::error("no pause menu");
                then(0.4f, [this] { songCheck("after unpausing", [this] { extras(); }); }); break;
            case 3:
                m_practiceMusicSync = true; this->togglePracticeMode(true); this->markCheckpoint();
                then(0.4f, [this] { this->resetLevel(); extras(); }); break;
            case 4: case 5: case 6: case 7: case 8: case 9: case 10: case 11: case 12: case 13:
                then(0.5f, [this] { this->resetLevel(); extras(); }); break;
            case 14:
                then(0.4f, [this] { songCheck("practice mode, music synced", [this] { extras(); }); }); break;
            case 15:
                m_practiceMusicSync = false; this->togglePracticeMode(false); this->resetLevel();
                then(0.6f, [this] { songCheck("back to normal mode", [this] { extras(); }); }); break;
            default: this->onQuit();
        }
    }
    static void songCheck(std::string name, std::function<void()> next) {
        auto position = [] {
            unsigned int p = 0;
            if (auto c = FMODAudioEngine::sharedEngine()->getActiveMusicChannel(0)) c->getPosition(&p, FMOD_TIMEUNIT_MS);
            return p;
        };
        auto const p = position(); auto const t = std::chrono::steady_clock::now();
        CCDirector::get()->getRunningScene()->runAction(CCSequence::create(CCDelayTime::create(0.4f), CallFuncExt::create([=] {
            auto const ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
            log::info("check {}: song moved {} ms in {:.0f} ms", name, static_cast<int>(position() - p), ms);
            if (next) next();
        }), nullptr));
    }
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (object == m_anticheatSpike) PlayLayer::destroyPlayer(player, object);
    }
};

void AutoPlay_songCheckMenu() {
    FMODAudioEngine::sharedEngine()->setBackgroundMusicVolume(0.f);   // the menu music was muted before the test
    AutoPlay::songCheck("menu music after leaving", [] { utils::game::exit(false); });
}
