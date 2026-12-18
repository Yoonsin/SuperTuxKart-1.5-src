#include "utils/latency_tests.hpp"

#include "config/stk_config.hpp"
#include "input/input.hpp"
#include "io/file_manager.hpp"
#include "items/attachment.hpp"
#include "items/powerup.hpp"
#include "karts/abstract_kart.hpp"
#include "karts/controller/controller.hpp"
#include "karts/kart_properties.hpp"
#include "karts/rescue_animation.hpp"
#include "main_loop.hpp"
#include "modes/world.hpp"
#include "network/rewind_manager.hpp"
#include "race/race_manager.hpp"
#include "utils/command_line.hpp"
#include "utils/file_utils.hpp"
#include "utils/log.hpp"
#include "utils/profiler.hpp"
#include "utils/vec3.hpp"

#include <cmath>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <vector>

// Not StkTime::getTimeSinceEpoch(): on Windows it only changes every ~7 min
std::string testTimeStamp()
{
    const std::time_t now = std::time(NULL);
    const std::tm* local = std::localtime(&now);
    if (!local) return "unknown_time";
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", local);
    return stamp;
}

bool writeCsvFile(const std::string& path, const char* header,
                  const std::string& rows)
{
    std::ofstream out(FileUtils::getPortableWritingPath(path));
    if (!out.is_open())
    {
        Log::error("LatencyTest", "Cannot open '%s'", path.c_str());
        return false;
    }
    out << header << "\n" << rows;
    out.close();
    if (out.good())
        Log::info("LatencyTest", "saved '%s'", path.c_str());
    else
        Log::error("LatencyTest", "Cannot write '%s'", path.c_str());
    return out.good();
}

bool writeTestCsv(const char* prefix, const std::string& dir,
                  const char* header, const std::string& rows)
{
    if (rows.empty()) return false;
    const std::string name = std::string(prefix) + "_" +
        RaceManager::get()->getTrackName() + "_" + testTimeStamp() + ".csv";
    if (!dir.empty() && !file_manager->checkAndCreateDirectoryP(dir))
        Log::error("LatencyTest", "Cannot create '%s'", dir.c_str());
    return writeCsvFile(dir.empty() ? file_manager->getUserConfigFile(name)
                                    : dir + "/" + name, header, rows);
}

template <class Test>
static void enableIfRequested(const char* flag)
{
    std::string dir;
    if (CommandLine::has(flag, &dir) || CommandLine::has(flag))
        Test::enable(dir);
}

void readLatencyTestFlags()
{
    enableIfRequested<ItemLatencyLogger>("--item-test");
    enableIfRequested<WallCrashLogger>("--wall-test");
    enableIfRequested<FallTestLogger>("--fall-test");
    enableIfRequested<BananaTestLogger>("--banana-test");
}

namespace
{
    // Bullet caps the speed at max speed, but rarely bit-exact
    const float MAX_SPEED_TOLERANCE = 0.995f;

    const float ITEM_TIMEOUT_SEC = 1.0f;

    const float WALL_MAX_NORMAL_UP   = 0.7f;   // steeper is floor, not wall
    const float WALL_MIN_CRASH_SPEED = 1.0f;
    const float WALL_MOVING_SPEED    = 0.2f;
    const float WALL_TELEPORT_DIST   = 3.0f;   // moved more in a tick: rescued
    const float WALL_TIMEOUT_SEC     = 20.0f;
    // Reverse far enough to reach the target speed again before the wall
    const float WALL_BACK_FACTOR = 1.3f, WALL_BACK_MARGIN = 2.0f,
                WALL_BACK_DEFAULT = 30.0f;

    const float FALL_TIMEOUT_SEC    = 10.0f;
    const float FALL_DRIVE_DISTANCE = 10.0f;

    const float BANANA_TIMEOUT_SEC    = 15.0f;
    const float BANANA_REACT_DROP     = 0.001f;   // first visible slowdown
    const float BANANA_DISTURBED_DROP = 1.0f;     // too fast in a tick: a crash
    const float BANANA_SLOWED_RATIO   = 0.7f;     // parachute took effect

    int  currentTick()  { return World::getWorld()->getTicksSinceStart(); }

    // Tick shown by the next rendered frame
    int  tickOfFrame() { return World::getWorld() ? currentTick() : -1; }
    double nowMs()  { return getTimeMilliseconds(); }

    bool isPlayerInRace(AbstractKart* kart)
    {
        return kart->getController() &&
               kart->getController()->isLocalPlayerController() &&
               !RewindManager::get()->isRewinding() &&
               World::getWorld()->isActiveRacePhase();
    }

    void clearRows(std::ostringstream& rows)
    {
        rows.str("");
        rows << std::fixed << std::setprecision(3);
    }

    // True once when the race starts or ends; remembers the new state.
    bool raceStateChanged(bool& known_state, bool race_active)
    {
        if (race_active == known_state) return false;
        known_state = race_active;
        return true;
    }
}

struct ItemLatencyLogger::Data
{
    struct Event
    {
        int id = 0, input_tick = -1, launch_tick = -1, shown_tick = -1;
        double use_duration_us = -1.0;
        std::string status;
    };
    std::vector<Event> m_events;
    Event              m_current_event;
    AbstractKart*      m_kart      = NULL;
    int                m_wait_ticks      = 0;
    double             m_use_start_ms = -1.0;
    bool               m_race_active      = false;
};
ItemLatencyLogger::Data ItemLatencyLogger::m_data;

bool ItemLatencyLogger::isTarget(const AbstractKart* kart)
{
    const Controller* c = kart ? kart->getController() : NULL;
    return c && (c->isLocalPlayerController() || !c->isPlayerController());
}

void ItemLatencyLogger::closeEvent(const char* status, bool keep_current)
{
    m_data.m_current_event.status = status;
    m_data.m_events.push_back(m_data.m_current_event);
    if (!keep_current) m_data.m_current_event = Data::Event();
    m_data.m_kart = NULL;
    m_data.m_wait_ticks = 0;
}

bool ItemLatencyLogger::shouldForceBowling(const AbstractKart* kart)
{
    return m_enabled && isTarget(kart);
}

void ItemLatencyLogger::onFireInput(AbstractKart* kart)
{
    if (m_data.m_kart || !isTarget(kart) ||
        kart->getPowerup()->getType() != PowerupManager::POWERUP_BOWLING)
        return;
    m_data.m_current_event            = Data::Event();
    m_data.m_current_event.id         = (int)m_data.m_events.size() + 1;
    m_data.m_current_event.input_tick = currentTick();
    m_data.m_kart           = kart;
}

void ItemLatencyLogger::onProjectileCreated(AbstractKart* kart,
                                            PowerupManager::PowerupType type)
{
    if (!m_data.m_kart || kart != m_data.m_kart || type != PowerupManager::POWERUP_BOWLING)
        return;
    m_data.m_current_event.launch_tick = currentTick();
    closeEvent("ok", true);
}

void ItemLatencyLogger::onUseStart(const AbstractKart* kart,
                                   PowerupManager::PowerupType type)
{
    m_data.m_use_start_ms = type == PowerupManager::POWERUP_BOWLING &&
                  isTarget(kart) ? nowMs() : -1.0;
}

void ItemLatencyLogger::onUseEnd()
{
    if (m_data.m_use_start_ms >= 0.0 && !m_data.m_events.empty() &&
        m_data.m_events.back().id == m_data.m_current_event.id && m_data.m_events.back().use_duration_us < 0.0)
        m_data.m_events.back().use_duration_us = (nowMs() - m_data.m_use_start_ms) * 1000.0;
    m_data.m_use_start_ms = -1.0;
}

void ItemLatencyLogger::onTick(bool race_active)
{
    if (!m_enabled) return;
    if (!race_active)
    {
        if (m_data.m_kart) closeEvent("race_end");
        m_data.m_current_event = Data::Event();
    }
    else if (m_data.m_kart && ++m_data.m_wait_ticks > stk_config->time2Ticks(ITEM_TIMEOUT_SEC))
        closeEvent("timeout");
}

void ItemLatencyLogger::onFrame(bool race_active)
{
    if (!m_enabled) return;
    for (Data::Event& event : m_data.m_events)
        if (event.launch_tick >= 0 && event.shown_tick < 0)
            event.shown_tick = tickOfFrame();
    if (!raceStateChanged(m_data.m_race_active, race_active)) return;
    std::ostringstream rows;
    clearRows(rows);
    for (const Data::Event& event : m_data.m_events)
    {
        const bool launched = event.launch_tick >= 0;
        rows << event.id << "," << event.status << ","
             << (launched ? event.launch_tick - event.input_tick : -1) << ","
             << (launched && event.shown_tick >= 0
                 ? event.shown_tick - event.input_tick : -1)
             << "," << event.use_duration_us << "\n";
    }
    if (!race_active)
        writeTestCsv("item_latency", m_log_dir,
                 "event_id,status,delta_ticks,local_ticks,use_duration_us",
                 rows.str());
    m_data.m_events.clear();
}

struct WallCrashLogger::Data
{
    State              m_state = S_LEARN;
    AbstractKart*      m_kart  = NULL;
    std::ostringstream m_rows;
    int                m_event_count = 0, m_crash_tick = -1, m_release_tick = -1;
    bool               m_race_active = false, m_reset_pending = false, m_accel_started = false, m_was_fast = false;
    float              m_accel_distance = -1.0f, m_max_speed = 0.0f, m_back_distance = 0.0f;
    Vec3               m_accel_start_xyz, m_crash_xyz, m_last_xyz;
    std::string        m_pending_row;
    double             m_crash_start_ms = -1.0, m_crash_us = -1.0;
};
WallCrashLogger::Data WallCrashLogger::m_data;

void WallCrashLogger::setBrake(bool on)
{
    m_data.m_kart->getController()->action(PA_BRAKE, on ? Input::MAX_VALUE : 0);
}

bool WallCrashLogger::isMeasuring()
{
    return m_data.m_state == S_CRASHED || m_data.m_state == S_BACKING ||
           m_data.m_state == S_RECOVERING;
}

// A finished recovery waits in m_pending_row for the next frame, which adds local_ticks.
void WallCrashLogger::closeEvent(const char* status, int recover_tick)
{
    if (m_data.m_state == S_BACKING) setBrake(false);
    const bool ok = recover_tick >= 0;
    std::ostringstream row;
    row << ++m_data.m_event_count << "," << status << ","
        << (ok ? recover_tick - m_data.m_release_tick : -1);
    if (ok)
        m_data.m_pending_row = row.str();
    else
        m_data.m_rows << row.str() << ",-1," << m_data.m_crash_us << "\n";
    m_data.m_state = S_IDLE;
    m_data.m_reset_pending = std::string(status) != "race_end";
}

void WallCrashLogger::onCrash(AbstractKart* kart, const Vec3& normal,
                              float speed_before)
{
    m_data.m_crash_start_ms = -1.0;
    const btVector3 kart_up = kart->getTrans().getBasis().getColumn(1);
    if (!m_data.m_race_active || isMeasuring() || m_data.m_reset_pending || !isPlayerInRace(kart) ||
        std::fabs(normal.dot(kart_up)) > WALL_MAX_NORMAL_UP ||
        speed_before < WALL_MIN_CRASH_SPEED)
        return;
    m_data.m_max_speed      = kart->getCurrentMaxSpeed();
    m_data.m_crash_tick     = currentTick();
    m_data.m_crash_start_ms = nowMs();
    m_data.m_release_tick   = -1;
    m_data.m_was_fast           = speed_before >= m_data.m_max_speed * TARGET_FRACTION;
    m_data.m_back_distance      = m_data.m_accel_distance > 0.0f
                     ? m_data.m_accel_distance * WALL_BACK_FACTOR + WALL_BACK_MARGIN
                     : WALL_BACK_DEFAULT;
    m_data.m_kart           = kart;
    m_data.m_crash_xyz      = m_data.m_last_xyz = kart->getXYZ();
    m_data.m_state          = S_CRASHED;
}

void WallCrashLogger::onCrashEnd()
{
    if (m_data.m_crash_start_ms >= 0.0)
        m_data.m_crash_us = (nowMs() - m_data.m_crash_start_ms) * 1000.0;
    m_data.m_crash_start_ms = -1.0;
}

// Each tick. S_LEARN measures the distance to reach the target speed once; every
// crash then goes S_CRASHED -> S_BACKING (reverse) -> S_RECOVERING (speed up).
void WallCrashLogger::onSpeedUpdate(AbstractKart* kart, float speed)
{
    if (!m_data.m_race_active || !isPlayerInRace(kart)) return;
    m_data.m_kart = kart;
    if (m_data.m_reset_pending) return;

    // --auto-accel presses once per race and a kart reset releases all keys
    if (m_data.m_state != S_CRASHED && m_data.m_state != S_BACKING)
        kart->getController()->action(PA_ACCEL, Input::MAX_VALUE);

    if (m_data.m_state == S_LEARN)
    {
        if (!m_data.m_accel_started && speed > WALL_MOVING_SPEED)
        {
            m_data.m_accel_start_xyz = kart->getXYZ();
            m_data.m_accel_started = true;
        }
        if (m_data.m_accel_started &&
            speed >= kart->getCurrentMaxSpeed() * TARGET_FRACTION)
        {
            m_data.m_accel_distance = (kart->getXYZ() - m_data.m_accel_start_xyz).length();
            m_data.m_state = S_IDLE;
            m_data.m_reset_pending = true;
        }
        return;
    }
    if (m_data.m_state == S_IDLE) return;

    // A rescue teleports the kart
    if ((kart->getXYZ() - m_data.m_last_xyz).length() > WALL_TELEPORT_DIST)
        return closeEvent("reset");
    m_data.m_last_xyz = kart->getXYZ();

    if (m_data.m_state == S_CRASHED)
    {
        setBrake(true);
        m_data.m_state = S_BACKING;
    }
    else if (m_data.m_state == S_BACKING)
    {
        const bool far_enough =
            (kart->getXYZ() - m_data.m_crash_xyz).length() >= m_data.m_back_distance;
        // Pressed every tick, a key repeat of accel would cancel it
        setBrake(!far_enough);
        if (far_enough)
        {
            m_data.m_release_tick = currentTick();
            m_data.m_state        = S_RECOVERING;
        }
    }
    else if (speed >= m_data.m_max_speed * TARGET_FRACTION)
        return closeEvent(m_data.m_was_fast ? "ok" : "slow", currentTick());
    if (currentTick() - m_data.m_crash_tick > stk_config->time2Ticks(WALL_TIMEOUT_SEC))
        closeEvent("timeout");
}

void WallCrashLogger::onTick(bool race_active)
{
    if (!m_enabled || !race_active || !m_data.m_reset_pending || !m_data.m_kart ||
        !World::getWorld()->isActiveRacePhase())
        return;
    m_data.m_kart->reset();
    m_data.m_kart->getController()->action(PA_ACCEL, Input::MAX_VALUE);
    m_data.m_reset_pending = false;
}

void WallCrashLogger::onFrame(bool race_active)
{
    if (!m_enabled) return;
    if (!m_data.m_pending_row.empty())
    {
        const int shown = tickOfFrame();
        m_data.m_rows << m_data.m_pending_row << ","
               << (shown >= 0 ? shown - m_data.m_release_tick : -1) << ","
               << m_data.m_crash_us << "\n";
        m_data.m_pending_row.clear();
    }
    if (!raceStateChanged(m_data.m_race_active, race_active)) return;
    if (!race_active)
    {
        if (isMeasuring()) closeEvent("race_end");
        writeTestCsv("wall_recovery", m_log_dir,
                 "event_id,status,recovery_ticks,local_ticks,crash_us",
                 m_data.m_rows.str());
    }
    clearRows(m_data.m_rows);
    m_data.m_event_count      = 0;
    m_data.m_state      = S_LEARN;
    m_data.m_kart       = NULL;
    m_data.m_accel_started  = m_data.m_reset_pending = false;
    m_data.m_accel_distance = -1.0f;
    m_data.m_crash_start_ms = m_data.m_crash_us = -1.0;
}

struct FallTestLogger::Data
{
    State  m_state = S_DRIVING;
    bool   m_race_active  = false;
    Vec3   m_respawn_xyz;
    int    m_start_tick = -1, m_respawn_ticks = -1, m_shown_tick = -1;
    double m_rescue_start_ms = -1.0, m_rescue_us = -1.0;
};
FallTestLogger::Data FallTestLogger::m_data;

void FallTestLogger::saveResult(const char* status, bool quit)
{
    std::ostringstream row;
    clearRows(row);
    row << status << "," << m_data.m_respawn_ticks << ","
        << (m_data.m_shown_tick >= 0 ? m_data.m_shown_tick - m_data.m_start_tick : -1) << ","
        << m_data.m_rescue_us << "\n";
    writeTestCsv("fall_respawn", m_log_dir, "status,respawn_ticks,local_ticks,rescue_us",
             row.str());
    m_data.m_state = S_DONE;
    if (quit) main_loop->requestAbort();
}

void FallTestLogger::onRescueStart(AbstractKart* kart)
{
    if (!m_data.m_race_active || m_data.m_state != S_DRIVING || !isPlayerInRace(kart)) return;
    m_data.m_start_tick = currentTick();
    m_data.m_state      = S_RESCUING;
}

void FallTestLogger::onRescueBegin(AbstractKart* kart)
{
    m_data.m_rescue_start_ms = (m_data.m_race_active && m_data.m_state == S_DRIVING && isPlayerInRace(kart))
                       ? nowMs() : -1.0;
}

void FallTestLogger::onRescueEnd()
{
    if (m_data.m_rescue_start_ms >= 0.0)
        m_data.m_rescue_us = (nowMs() - m_data.m_rescue_start_ms) * 1000.0;
    m_data.m_rescue_start_ms = -1.0;
}

// Each tick: rescue over -> respawn_ticks known -> drive on to prove control is back.
void FallTestLogger::onKartUpdate(AbstractKart* kart, float speed)
{
    if (!m_data.m_race_active || m_data.m_state == S_DONE || !isPlayerInRace(kart)) return;

    const bool rescuing =
        dynamic_cast<RescueAnimation*>(kart->getKartAnimation()) != NULL;
    if (!rescuing)
        kart->getController()->action(PA_ACCEL, Input::MAX_VALUE);

    if (m_data.m_state == S_DRIVING) return;

    if (m_data.m_state == S_RESCUING && !rescuing)
    {
        m_data.m_respawn_ticks = currentTick() - m_data.m_start_tick;
        m_data.m_respawn_xyz   = kart->getXYZ();
        m_data.m_state         = S_DRIVING_ON;
    }
    else if (m_data.m_state == S_RESCUING)
    {
        if (currentTick() - m_data.m_start_tick > stk_config->time2Ticks(FALL_TIMEOUT_SEC))
            saveResult("timeout", true);
    }
    else if ((kart->getXYZ() - m_data.m_respawn_xyz).length() >= FALL_DRIVE_DISTANCE)
        saveResult("ok", true);
    else if (currentTick() - (m_data.m_start_tick + m_data.m_respawn_ticks) >
             stk_config->time2Ticks(FALL_TIMEOUT_SEC))
        saveResult("no_drive", true);
}

void FallTestLogger::onFrame(bool race_active)
{
    if (!m_enabled) return;
    if (m_data.m_state == S_DRIVING_ON && m_data.m_shown_tick < 0)
        m_data.m_shown_tick = tickOfFrame();
    if (!raceStateChanged(m_data.m_race_active, race_active)) return;
    if (!race_active)
    {
        if (m_data.m_state == S_RESCUING)   saveResult("race_end", false);
        if (m_data.m_state == S_DRIVING_ON) saveResult("no_drive", false);
        m_data.m_state = S_DONE;
        return;
    }
    m_data.m_state      = S_DRIVING;
    m_data.m_start_tick = m_data.m_respawn_ticks = -1;
    m_data.m_shown_tick = -1;
    m_data.m_rescue_start_ms = m_data.m_rescue_us = -1.0;
}

struct BananaTestLogger::Data
{
    struct Sample { int tick; float speed; };
    std::vector<Sample> m_samples;
    std::ostringstream  m_rows;
    int                 m_event_count = 0, m_recover_start_tick = -1, m_hit_tick = -1;
    bool                m_race_active  = false;
    AbstractKart*       m_kart = NULL, *m_reset_kart = NULL, *m_recover_kart = NULL;
    double              m_apply_us = -1.0;
    float               m_speed_before = 0.0f;
    std::vector<int>    m_frame_ticks;
};
BananaTestLogger::Data BananaTestLogger::m_data;

// Works out the result from the speed samples taken since the banana hit.
void BananaTestLogger::closeEvent(std::string status)
{
    int         react_tick = -1;
    const char* outcome = NULL;
    float previous_speed = m_data.m_speed_before;
    for (const Data::Sample& sample : m_data.m_samples)
    {
        if (react_tick < 0 && sample.speed < m_data.m_speed_before - BANANA_REACT_DROP)
            react_tick = sample.tick;
        if (!outcome && previous_speed - sample.speed > BANANA_DISTURBED_DROP)
            outcome = "disturbed";
        else if (!outcome && sample.speed <= m_data.m_speed_before * BANANA_SLOWED_RATIO)
            outcome = "ok";
        previous_speed = sample.speed;
    }
    if (status == "ok" && !m_data.m_samples.empty())
        status = outcome ? outcome : "not_reached";
    const bool ok = status == "ok" && react_tick >= 0;
    const int react_ticks = ok ? react_tick - m_data.m_hit_tick : -1;
    int shown_tick = -1;
    for (int frame_tick : m_data.m_frame_ticks)
        if (frame_tick > react_tick) { shown_tick = frame_tick; break; }
    m_data.m_rows << ++m_data.m_event_count << "," << status << ","
           << react_ticks << ","
           << (ok && shown_tick >= 0 ? shown_tick - m_data.m_hit_tick : -1) << ","
           << m_data.m_apply_us << "\n";
    m_data.m_samples.clear();
    m_data.m_frame_ticks.clear();
    if (status != "race_end")
    {
        m_data.m_recover_kart  = m_data.m_kart;
        m_data.m_recover_start_tick = currentTick();
    }
    m_data.m_kart = NULL;
}

// Replaces the random banana effect. Returns true if STK must skip its own handling.
bool BananaTestLogger::onBananaHit(AbstractKart* kart, float speed)
{
    if (!kart->getController() || kart->getController()->isPlayerController() ||
        RewindManager::get()->isRewinding())
        return false;
    if (m_data.m_reset_kart || m_data.m_recover_kart || m_data.m_kart ||
        kart->getAttachment()->getType() != Attachment::ATTACH_NOTHING)
        return true;

    const double hit_ms = nowMs();
    kart->getAttachment()->set(Attachment::ATTACH_PARACHUTE,
        stk_config->time2Ticks(kart->getKartProperties()->getParachuteDuration()));
    const double apply_us = (nowMs() - hit_ms) * 1000.0;
    if (!m_data.m_race_active) return true;
    m_data.m_apply_us     = apply_us;
    m_data.m_hit_tick     = currentTick();
    m_data.m_speed_before = speed;
    m_data.m_kart         = kart;
    m_data.m_samples.clear();
    m_data.m_frame_ticks.clear();
    return true;
}

void BananaTestLogger::onKartUpdate(AbstractKart* kart, float speed)
{
    if (RewindManager::get()->isRewinding()) return;
    if (kart == m_data.m_recover_kart)
    {
        if ((kart->getAttachment()->getType() == Attachment::ATTACH_NOTHING &&
             speed >= kart->getCurrentMaxSpeed() * MAX_SPEED_TOLERANCE) ||
            currentTick() - m_data.m_recover_start_tick > stk_config->time2Ticks(BANANA_TIMEOUT_SEC))
        {
            m_data.m_reset_kart   = kart;
            m_data.m_recover_kart = NULL;
        }
        return;
    }
    if (kart != m_data.m_kart) return;
    if (kart->getAttachment()->getType() != Attachment::ATTACH_PARACHUTE)
        return closeEvent("ok");
    m_data.m_samples.push_back({currentTick(), speed});
    if (currentTick() - m_data.m_hit_tick > stk_config->time2Ticks(BANANA_TIMEOUT_SEC))
        closeEvent("timeout");
}

void BananaTestLogger::onTick(bool race_active)
{
    if (!m_enabled || !race_active || !m_data.m_reset_kart ||
        !World::getWorld()->isActiveRacePhase())
        return;
    m_data.m_reset_kart->reset();
    m_data.m_reset_kart = NULL;
}

void BananaTestLogger::onFrame(bool race_active)
{
    if (!m_enabled) return;
    if (m_data.m_kart && tickOfFrame() >= 0) m_data.m_frame_ticks.push_back(tickOfFrame());
    if (!raceStateChanged(m_data.m_race_active, race_active)) return;
    if (!race_active)
    {
        if (m_data.m_kart) closeEvent("race_end");
        writeTestCsv("banana_debuff", m_log_dir,
                 "event_id,status,react_ticks,local_ticks,apply_us",
                 m_data.m_rows.str());
    }
    clearRows(m_data.m_rows);
    m_data.m_event_count = 0;
    m_data.m_samples.clear();
    m_data.m_frame_ticks.clear();
    m_data.m_kart = m_data.m_reset_kart = m_data.m_recover_kart = NULL;
}
