// Local latency experiments: --item-test, --wall-test, --fall-test, --banana-test.

#ifndef HEADER_LATENCY_TESTS_HPP
#define HEADER_LATENCY_TESTS_HPP

#include "items/powerup_manager.hpp"

#include <string>

class AbstractKart;
class Vec3;

/** Current local time as YYYYmmdd_HHMMSS, used in log file and folder names. */
std::string testTimeStamp();

/** Writes one CSV file and logs whether that succeeded. */
void writeCsvFile(const std::string& path, const char* header,
                  const std::string& rows);

/** Saves <prefix>_<track>_<time>.csv in dir (default: user config folder). */
void writeTestCsv(const char* prefix, const std::string& dir,
                  const char* header, const std::string& rows);

/** Enables each test given as --xxx-test or --xxx-test=DIR on the command line. */
void readLatencyTestFlags();

/** On/off switch and log folder, one set per test class. */
template <class Test>
class LatencyTest
{
protected:
    static bool        m_enabled;
    static std::string m_log_dir;
public:
    static void enable(const std::string& dir) { m_enabled = true; m_log_dir = dir; }
    static bool isActive() { return m_enabled; }
};
template <class Test> bool        LatencyTest<Test>::m_enabled = false;
template <class Test> std::string LatencyTest<Test>::m_log_dir;

/** Fire input -> bowling ball launch. */
class ItemLatencyLogger : public LatencyTest<ItemLatencyLogger>
{
    struct Data;
    static Data m_data;

    static bool isTarget(const AbstractKart* kart);
    static void closeEvent(const char* status, bool keep_current = false);
public:
    static bool shouldForceBowling(const AbstractKart* kart);
    static void onFireInput(AbstractKart* kart);
    static void onProjectileCreated(AbstractKart* kart,
                                    PowerupManager::PowerupType type);
    static void onUseStart(const AbstractKart* kart,
                           PowerupManager::PowerupType type);
    static void onUseEnd();
    static void onTick(bool race_active);
    static void onFrame(bool race_active);
};

/** Wall crash -> speed recovered, repeated by reversing away from the wall. */
class WallCrashLogger : public LatencyTest<WallCrashLogger>
{
    enum State { S_LEARN, S_IDLE, S_CRASHED, S_BACKING, S_RECOVERING };
    static constexpr float TARGET_FRACTION = 0.8f;

    struct Data;
    static Data m_data;

    static void setBrake(bool on);
    static bool isMeasuring();
    static void closeEvent(const char* status, int recover_tick = -1);
public:
    static void onCrash(AbstractKart* kart, const Vec3& normal,
                        float speed_before);
    static void onCrashEnd();
    static void onSpeedUpdate(AbstractKart* kart, float speed);
    static void onTick(bool race_active);
    static void onFrame(bool race_active);
};

/** First track exit -> respawn -> driving again; quits STK when done. */
class FallTestLogger : public LatencyTest<FallTestLogger>
{
    enum State { S_DRIVING, S_RESCUING, S_DRIVING_ON, S_DONE };

    struct Data;
    static Data m_data;

    static void saveResult(const char* status, bool quit);
public:
    static void onRescueStart(AbstractKart* kart);
    static void onRescueBegin(AbstractKart* kart);
    static void onRescueEnd();
    static void onKartUpdate(AbstractKart* kart, float speed);
    static void onFrame(bool race_active);
};

/** AI kart hits a banana -> gets a parachute -> slows down. */
class BananaTestLogger : public LatencyTest<BananaTestLogger>
{
    struct Data;
    static Data m_data;

    static void closeEvent(std::string status);
public:
    static bool onBananaHit(AbstractKart* kart, float speed);
    static void onKartUpdate(AbstractKart* kart, float speed);
    static void onTick(bool race_active);
    static void onFrame(bool race_active);
};

#endif
