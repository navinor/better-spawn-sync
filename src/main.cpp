// Song Sync: starts the level song at the same exact moment on every attempt.
//
// Why it's needed (GD 2.2081): the game mixes audio in blocks of 512 samples (11.6 ms) and an
// unpaused song can only start on a block boundary. Respawns land at a random point inside a
// block, so the song starts 0 to 11.6 ms after the level does, differently each attempt.
//
// The fix, in the order the game runs it on a respawn:
//   1. PlayLayer::resetLevel pauses the music and seeks the song (setMusicTimeMS).
//      -> we seek that much further into the song (songSkip).
//   2. Two frames later GJBaseGameLayer::update calls resumeAudio and the level starts moving.
//      -> just before that, we tell FMOD the exact sample at which the music group may start:
//         kLead after the level's time zero.
// The two shifts cancel out on average, so the sync you're used to stays the same and only the
// randomness goes away. Physics, inputs and frame times are never touched.

#include <Geode/Geode.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/FMODAudioEngine.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#if GEODE_COMP_GD_VERSION >= 22091
#include <asp/fs/std.hpp>
#endif

using namespace geode::prelude;

#ifdef SONGSYNC_AUTOTEST
#define TRACE(...) log::info(__VA_ARGS__)
#else
#define TRACE(...) (void)0
#endif

namespace {

// The normal mod fixes every attempt and measures nothing. Compare builds (-DSONGSYNC_COMPARE=ON) fix
// every other attempt and log the timing of both kinds. The self-test measures too.
#ifdef SONGSYNC_COMPARE
constexpr bool kCompare = true;
#else
constexpr bool kCompare = false;
#endif
#if defined(SONGSYNC_COMPARE) || defined(SONGSYNC_AUTOTEST)
constexpr bool kMeasure = true;
#else
constexpr bool kMeasure = false;
#endif

constexpr double kLead = 0.034;        // the song starts this long after the level's time zero
constexpr double kMinLead = 0.004;     // but never sooner than this from now
constexpr double kStall = 0.015;       // a clock this far outside its usual range means the audio stalled
constexpr double kMeasureFor = 0.30;   // seconds of an attempt used for the measurement
constexpr double kMeasureMin = 0.12;   // shortest attempt that still gives a usable one

double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

double median(std::vector<double>& v) {
    auto mid = v.begin() + v.size() / 2;
    std::nth_element(v.begin(), mid, v.end());
    return *mid;
}

double s_frameLength = 1.0 / 240;  // usual length of a frame: median of the recent ones
std::array<double, 240> s_frameLengths{};
size_t s_frameIndex = 0;

// Follows FMOD's output sample counter, so any moment can be turned into a sample number.
//
// Samples reach the speakers at a perfectly even rate (checked with a recording of what Windows
// plays: within 0.1 ms over 70 s). But the counter only shows when samples were mixed, and mixing
// is uneven: it jumps a block at a time, and it runs about 0.05% fast until it is some 10 ms ahead,
// then waits, in a cycle of about 20 s. So: the median of each second hides the jumps, and the
// middle of the range those medians cover over 70 s hides the cycle.
struct AudioClock {
    struct Reading { double t; double value; };
    std::deque<Reading> second;   // the last second of raw readings (value = counter)
    std::deque<Reading> levels;   // medians of (counter - rate * time), two per second, 70 s of them
    double nextLevel = 0;
    double rate = 44100;
    double block = 512;

    static FMOD::ChannelGroup* master() {
        auto engine = FMODAudioEngine::sharedEngine();
        FMOD::ChannelGroup* group = nullptr;
        if (engine && engine->m_system) engine->m_system->getMasterChannelGroup(&group);
        return group;
    }

    static double samplesNow() {
        unsigned long long c = 0;
        if (auto group = master()) group->getDSPClock(&c, nullptr);
        return static_cast<double>(c);
    }

    void refreshFormat() {
        auto engine = FMODAudioEngine::sharedEngine();
        if (!engine || !engine->m_system) return;
        int r = 0, count = 0;
        unsigned int b = 0;
        double const before = rate;
        if (engine->m_system->getSoftwareFormat(&r, nullptr, nullptr) == FMOD_OK && r > 0) rate = r;
        if (engine->m_system->getDSPBufferSize(&b, &count) == FMOD_OK && b > 0) block = b;
        if (rate != before) { second.clear(); levels.clear(); }
    }

    std::pair<double, double> range() const {
        auto [lo, hi] = std::ranges::minmax_element(levels, {}, &Reading::value);
        return {lo->value, hi->value};
    }

    void poll(double t) {
        double const c = samplesNow();
        if (c <= 0) return;
        if (!second.empty()) {
            if (c == second.back().value) return;
            if (c < second.back().value) { second.clear(); levels.clear(); }   // audio engine restarted
        }
        second.push_back({t, c});
        while (t - second.front().t > 1.0) second.pop_front();
        if (nextLevel == 0) { refreshFormat(); nextLevel = t + 1.0; }
        if (t < nextLevel || second.size() < 20) return;
        nextLevel = t + 0.5;

        std::vector<double> v;
        for (auto const& r : second) v.push_back(r.value - rate * r.t);
        double const level = median(v);
        if (!levels.empty()) {
            auto const [lo, hi] = range();
            if (level < lo - kStall * rate || level > hi + kStall * rate) levels.clear();
        }
        levels.push_back({t, level});
        while (t - levels.front().t > 70) levels.pop_front();
    }

    // Sample number that corresponds to time zero of now(); add rate * t for any other moment.
    std::optional<double> origin() const {
        if (levels.empty()) return std::nullopt;
        auto const [lo, hi] = range();
        // A change of the counter is noticed half a frame late on average, so take that back out.
        return (lo + hi) / 2 + rate * std::min(s_frameLength, block / rate) / 2;
    }

    // How much of the cycle has been seen, in ms. Around 10 once the clock has settled.
    double rangeMs() const {
        if (levels.empty()) return 0;
        auto const [lo, hi] = range();
        return (hi - lo) / rate * 1000;
    }
};

struct Attempt {
    bool active = false;
    bool fixed = false;
    double advance = 0;       // seconds the song was seeked ahead
    double target = 0;        // scheduled start sample (fixed attempts)
    double levelStart = 0;    // level time before the first moving frame
    double resumedAt = 0;
    double firstDelta = 0;
    double startSample = 0;   // earliest estimate of the output sample the song began on
    unsigned int position = 0;  // song position in samples while still paused
    double songRate = 44100;
    FMOD::Channel* channel = nullptr;
    std::vector<double> levelZero;
};

AudioClock s_clock;
Attempt s_attempt;
double s_frameStart = 0;
double s_delta = 0;             // dt of the running GJBaseGameLayer::update
int s_insideReset = 0;
bool s_seeked = false;          // the song was seeked for the coming attempt
bool s_fixNext = false;
double s_advance = 0;
double s_seekWait = 0;          // seconds the game was frozen while the song seeked
int s_musicID = 0;
unsigned int s_count = 0;
std::string s_rows;             // log lines waiting to be written

std::filesystem::path logPath() {
#if GEODE_COMP_GD_VERSION >= 22091   // Geode 6 has its own path type
    auto dir = Mod::get()->getConfigDir().toStdPath();
    if (dir.isErr()) return {};   // no log then: writeLog can't open an empty path
    return dir.unwrap() / "song-sync-log.csv";
#else
    return Mod::get()->getConfigDir() / "song-sync-log.csv";
#endif
}

// Only called when leaving or pausing a level, so the disk is never touched during an attempt.
void writeLog() {
    if (s_rows.empty()) return;
    std::error_code ec;
    bool const isNew = !std::filesystem::exists(logPath(), ec);
    std::ofstream f(logPath(), std::ios::app | std::ios::binary);
    if (!f) return;
    if (isNew) f << "time,level_id,attempt,level_start_s,fixed,song_late_ms,start_minus_target_samples,rewind_wait_ms,first_frame_ms,block,clock_range_ms\n";
    f << s_rows;
    s_rows.clear();
}

void finishAttempt(PlayLayer* layer) {
    auto& a = s_attempt;
    if (!a.active) return;
    a.active = false;
    TRACE("finish: {} frames, start {:.0f}, after {:.3f} s", a.levelZero.size(), a.startSample, now() - a.resumedAt);
    if (!layer || a.startSample <= 0 || a.levelZero.size() < 10) return;
    if (now() - a.resumedAt < kMeasureMin) return;
    auto origin = s_clock.origin();
    if (!origin) return;
    double const songZero = (a.startSample - *origin) / s_clock.rate;
    double const late = songZero - a.advance - median(a.levelZero);
    TRACE("truth,{},{:.3f},{:.7f},{:.7f},{:.0f},{:.3f},{:.4f}", a.fixed ? 1 : 0, a.levelStart, median(a.levelZero),
        a.resumedAt, a.startSample, a.advance, late * 1000);
    s_rows += fmt::format("{},{},{},{:.3f},{},{:.2f},{},{:.1f},{:.2f},{},{:.1f}\n",
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(),
        layer->m_level ? layer->m_level->m_levelID.value() : 0, layer->m_attempts, a.levelStart,
        a.fixed ? 1 : 0, late * 1000, a.fixed ? fmt::format("{:.0f}", a.startSample - a.target) : "",
        s_seekWait * 1000, a.firstDelta * 1000, static_cast<int>(s_clock.block), s_clock.rangeMs());
}

// How far to skip into the song so a start kLead after time zero keeps the sync you're used to.
// Normal GD unpauses the song one frame after the level's time zero, and FMOD's counter is by then
// half a block ahead on average, so the song normally counts as starting at frame - block/2.
// A fixed 240 fps frame is used here on purpose: the result must not change with the frame rate.
// Whole milliseconds, because that is what the seek takes.
double songSkip() {
    double const seconds = kLead + s_clock.block / s_clock.rate / 2 - 1.0 / 240;
    return std::max(0.0, std::round(seconds * 1000) / 1000);
}

// Seeks made while an attempt is being set up are the only ones that get shifted.
struct ResetScope {
    ResetScope() {
        if (s_insideReset++ == 0) {
            finishAttempt(PlayLayer::get());
            s_seeked = false;
            s_seekWait = 0;
            s_clock.refreshFormat();
            if (s_frameIndex >= s_frameLengths.size()) {
                std::vector<double> lengths(s_frameLengths.begin(), s_frameLengths.end());
                s_frameLength = std::min(median(lengths), 0.05);
            }
            s_fixNext = !kCompare || (s_count % 2) == 1;
            s_advance = s_fixNext ? songSkip() : 0;
        }
    }
    ~ResetScope() { --s_insideReset; }
};

}  // namespace

class $modify(CCScheduler) {
    static void onModify(auto& self) {
        (void)self.setHookPriorityPre("cocos2d::CCScheduler::update", Priority::VeryEarly);
    }
    void update(float dt) {
        double const t = now();
        double const length = t - s_frameStart;
        s_frameLengths[s_frameIndex++ % s_frameLengths.size()] = length;
        s_frameStart = t;
        s_clock.poll(s_frameStart);
        CCScheduler::update(dt);
    }
};

class $modify(FMODAudioEngine) {
    void setMusicTimeMS(unsigned int time, bool dontWait, int musicID) {
        if (s_insideReset == 0) return FMODAudioEngine::setMusicTimeMS(time, dontWait, musicID);
        double const t = now();
        FMODAudioEngine::setMusicTimeMS(
            time + static_cast<unsigned int>(std::lround(s_advance * 1000)), dontWait, musicID);
        s_seekWait += now() - t;
        s_seeked = true;
        s_musicID = musicID;
        TRACE("seek to {} ms + {:.0f}, song {}, waited {:.1f} ms", time, s_advance * 1000, musicID, s_seekWait * 1000);
    }
};

class $modify(GJBaseGameLayer) {
    // Careful: GD's own code never uses `this` in here, so its callers leave garbage in it.
    void resumeAudio() {
        auto engine = FMODAudioEngine::sharedEngine();
        auto music = engine ? engine->m_backgroundMusicChannel : nullptr;
        auto layer = PlayLayer::get();
        if (!music) return GJBaseGameLayer::resumeAudio();
        if (!s_seeked || !layer) {
            music->setDelay(0, 0, false);   // not a respawn (unpausing, editor): plain start
            return GJBaseGameLayer::resumeAudio();
        }

        s_seeked = false;
        ++s_count;
        auto& a = s_attempt;
        a = Attempt{};
        a.fixed = s_fixNext;
        a.advance = s_advance;
        a.levelStart = layer->m_gameState.m_levelTime + layer->m_extraDelta;
        a.firstDelta = s_delta;
        a.channel = engine->getActiveMusicChannel(s_musicID);
        if (a.channel) {
            a.channel->getPosition(&a.position, FMOD_TIMEUNIT_PCM);
            float f = 0;
            if (a.channel->getFrequency(&f) == FMOD_OK && f > 0) a.songRate = f;
        }

        if (a.fixed) {
            // The level's time zero is one frame delta before this frame, however long that was.
            double const t = now();
            double const start = std::max(s_frameStart - s_delta + kLead, t + kMinLead);
            double const counter = AudioClock::samplesNow();
            auto origin = s_clock.origin();
            double target = origin ? *origin + s_clock.rate * start
                                   : counter + s_clock.rate * (start - t);
            target = std::max(target, counter + s_clock.block);
            a.target = std::floor(target);
            music->setDelay(static_cast<unsigned long long>(a.target), 0, false);
        }
        else {
            music->setDelay(0, 0, false);
        }

        GJBaseGameLayer::resumeAudio();
        a.resumedAt = now();
        a.active = kMeasure && a.channel != nullptr;
        TRACE("resume: fixed {}, channel {}, position {}, song rate {}", a.fixed, a.channel != nullptr, a.position, a.songRate);
    }

    void update(float dt) {
        s_delta = dt;
        GJBaseGameLayer::update(dt);

        auto& a = s_attempt;
        if (!a.active) return;
        auto layer = PlayLayer::get();
        if (!layer || static_cast<GJBaseGameLayer*>(layer) != this) { a.active = false; return; }
        if (m_gameState.m_timeWarp != 1.f) { a.active = false; return; }
        if (m_playerDied) return finishAttempt(layer);

        double const level = m_gameState.m_levelTime + m_extraDelta - a.levelStart;
        a.levelZero.push_back(s_frameStart - level);

        // Output sample the song began on = counter now minus samples played so far. The position
        // can lag the counter by a block, never lead it, so the smallest value is the real one.
        auto engine = FMODAudioEngine::sharedEngine();
        unsigned int p = 0;
        engine->m_system->lockDSP();
        double const counter = AudioClock::samplesNow();
        auto const ok = a.channel->getPosition(&p, FMOD_TIMEUNIT_PCM);
        engine->m_system->unlockDSP();
        if (ok != FMOD_OK) { a.active = false; return; }
        if (p > a.position + 2 * s_clock.block) {
            double const start = counter - (p - a.position) * s_clock.rate / a.songRate;
            if (a.startSample <= 0 || start < a.startSample) a.startSample = start;
        }
        if (now() - a.resumedAt > kMeasureFor) finishAttempt(layer);
    }
};

class $modify(PlayLayer) {
    void setupHasCompleted() { ResetScope scope; PlayLayer::setupHasCompleted(); }
    void resetLevel() { ResetScope scope; PlayLayer::resetLevel(); }

    // Also runs on its own, after the reset: on the first attempt (startGame) and when a startpos
    // switcher changes position. It belongs to the attempt that was just set up, so it keeps that
    // attempt's shift instead of picking a new one.
    void startMusic() {
        ++s_insideReset;
        PlayLayer::startMusic();
        --s_insideReset;
    }

    void pauseGame(bool unfocused) {
        s_attempt.active = false;
        PlayLayer::pauseGame(unfocused);
        writeLog();
    }

    void onQuit() {
        finishAttempt(this);
        s_seeked = false;
        if (auto engine = FMODAudioEngine::sharedEngine(); engine && engine->m_backgroundMusicChannel)
            engine->m_backgroundMusicChannel->setDelay(0, 0, false);   // leave the menu music alone
        PlayLayer::onQuit();
        writeLog();
    }
};
