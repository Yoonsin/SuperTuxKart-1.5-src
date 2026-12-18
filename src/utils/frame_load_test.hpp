// --frame-load-log: frame time without / with cake load, see --help.
//   Race:   --frame-load-items=N cakes in front of (or behind) the player kart.
//   Battle: --frame-load-arena=T --frame-load-total-cakes=N cakes behind every kart.

#ifndef HEADER_FRAME_LOAD_TEST_HPP
#define HEADER_FRAME_LOAD_TEST_HPP

#include "utils/vec3.hpp"

#include <vector>

class AbstractKart;
class Flyable;

class FrameLoadLogger
{
private:
    struct Data;
    static Data m_data;
    static bool m_enabled, m_logging;

    static bool isLoadPhase();
    static void startLogging();
    static bool stopLogging();
    static void setupFixedPath();
    static void updateLoadCakes();
    static void spawnCake(int kart, int now);
    static void placeCakes();
    static std::vector<Vec3> raceCakeSlots(AbstractKart* kart);
    static std::vector<Vec3> kartCakeSlots(AbstractKart* kart);
    static int  kartCakeCount(int kart);
    static void updateVisibility();
    static void placeCenterBoxes();
public:
    static bool readCommandLine();
    static void setupArena();
    static bool isActive() { return m_enabled; }
    static bool skipArenaItems();
    static bool ignoreProjectileHits(const Flyable* flyable);
    static float cakeExplosionIntensity();
    static void onFrameStart();
    static void onFrameEnd();
    static void onTick();
    static void updateLog(bool race_active);
    static bool finishRun();
};

#endif
