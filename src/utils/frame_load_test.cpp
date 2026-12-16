#include "utils/frame_load_test.hpp"

#include "config/stk_config.hpp"
#include "config/user_config.hpp"
#include "graphics/camera/camera.hpp"
#include <ICameraSceneNode.h>
#include <SViewFrustum.h>
#include "items/flyable.hpp"
#include "items/item.hpp"
#include "items/item_manager.hpp"
#include "items/projectile_manager.hpp"
#include "karts/abstract_kart.hpp"
#include "karts/controller/battle_ai.hpp"
#include "karts/controller/skidding_ai.hpp"
#include "karts/max_speed.hpp"
#include "main_loop.hpp"
#include "modes/linear_world.hpp"
#include "physics/triangle_mesh.hpp"
#include "race/race_manager.hpp"
#include "tracks/arena_graph.hpp"
#include "tracks/arena_node.hpp"
#include "tracks/drive_graph.hpp"
#include "tracks/drive_node.hpp"
#include "tracks/track.hpp"
#include "tracks/track_sector.hpp"
#include "utils/command_line.hpp"
#include "utils/latency_tests.hpp"
#include "utils/log.hpp"
#include "utils/profiler.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <memory>
#include <numeric>
#include <random>
#include <sstream>
#include <string>
#include <unordered_set>

// Run: warmup, then a base phase without load, then the load phase
static const float WARMUP_SEC = 3.0f, PHASE_SEC = 20.0f;

// Race: block of LANES x LAYERS cakes per row on the driveline
static const int   LANES = 7, LAYERS = 3, MAX_PATH_NODES = 500;
static const float LANE_WIDTH = 1.5f, LAYER_GAP = 1.0f, ROW_GAP = 1.5f,
                   CAKE_HEIGHT = 0.5f, FIRST_ROW_DISTANCE = 8.0f,
                   HIDDEN_FIRST_ROW_DISTANCE = 25.0f,   // --frame-load-hidden
                   // Battle: first row behind each kart
                   KART_FIRST_ROW = 2.0f;
// Cakes checked for visibility per frame (round robin, keeps the cost low)
static const int VISIBILITY_CHECKS_PER_FRAME = 10;

struct FrameLoadLogger::Data
{
    struct Row
    {
        int         id, ticks_in_frame, active_projectiles, visible_projectiles;
        const char* phase;
        double      frame_ms, section_ms[S_COUNT], overhead_ms;
    };
    struct LoadCake
    {
        std::weak_ptr<Flyable> cake;
        const Flyable*         raw;   // to tell load cakes from item projectiles
        int                    explode_tick, kart;
        bool                   visible;
    };
    // Options (see --help)
    std::string      m_log_dir;
    int              m_item_count = 0, m_total_cakes = 0, m_center_boxes = 0;
    float            m_load_sec = PHASE_SEC, m_distance = -1.0f, m_cake_fx = 1.0f,
                     m_cake_scale = 1.0f, m_kart_gap = -1.0f;
    bool             m_hidden = false;
    std::vector<int> m_kart_rows;
    // Battle: karts (random, chosen at the start) that get a leftover cake
    std::vector<bool> m_extra_cake;
    // State
    bool             m_done = false, m_row_pending = false;
    int              m_race_ticks = 0, m_ticks_in_frame = 0, m_cakes_spawned = 0,
                     m_visibility_next = 0;
    double           m_overhead_ms = 0.0, m_frame_start_ms = 0.0,
                     m_section_start_ms[S_COUNT], m_section_sum_ms[S_COUNT];
    Row              m_row;
    std::vector<Row> m_rows;
    std::vector<LoadCake> m_load_cakes;
    std::unordered_set<const Flyable*> m_load_cake_set;
};
FrameLoadLogger::Data FrameLoadLogger::m_data;
bool FrameLoadLogger::m_enabled = false, FrameLoadLogger::m_logging = false;

// The player kart is driven by an AI but still counts as the player (every AI
// calls World::getPlayerKart()); the rubber banding to itself is lifted.
class FrameLoadAI : public SkiddingAI
{
public:
    explicit FrameLoadAI(AbstractKart* kart) : SkiddingAI(kart) {}
    virtual bool isPlayerController() const OVERRIDE      { return true; }
    virtual bool isLocalPlayerController() const OVERRIDE { return true; }
    virtual void update(int ticks) OVERRIDE
    {
        SkiddingAI::update(ticks);
        m_kart->setSlowdown(MaxSpeed::MS_DECREASE_AI, 1.0f, 0);
    }
};

class FrameLoadBattleAI : public BattleAI
{
public:
    explicit FrameLoadBattleAI(AbstractKart* kart) : BattleAI(kart) {}
    virtual bool isPlayerController() const OVERRIDE      { return true; }
    virtual bool isLocalPlayerController() const OVERRIDE { return true; }
};

void FrameLoadLogger::readCommandLine()
{
    if (!CommandLine::has("--frame-load-log")) return;
    m_enabled = true;
    Data& d = m_data;
    CommandLine::has("--frame-load-log-dir", &d.m_log_dir);
    CommandLine::has("--frame-load-sec", &d.m_load_sec);
    if (d.m_load_sec <= 0.0f) d.m_load_sec = PHASE_SEC;
    // Race
    CommandLine::has("--frame-load-items", &d.m_item_count);
    CommandLine::has("--frame-load-distance", &d.m_distance);
    d.m_hidden = CommandLine::has("--frame-load-hidden");
    // Battle
    CommandLine::has("--frame-load-total-cakes", &d.m_total_cakes);
    CommandLine::has("--frame-load-per-kart-gap", &d.m_kart_gap);
    CommandLine::has("--frame-load-center-boxes", &d.m_center_boxes);
    std::string rows;
    if (CommandLine::has("--frame-load-per-kart-rows", &rows))
    {
        std::stringstream list(rows);
        std::string count;
        while (std::getline(list, count, ','))
            d.m_kart_rows.push_back(std::max(1, atoi(count.c_str())));
    }
    // Both
    CommandLine::has("--frame-load-cake-fx", &d.m_cake_fx);
    d.m_cake_fx = std::min(1.0f, std::max(0.0f, d.m_cake_fx));
    CommandLine::has("--frame-load-cake-scale", &d.m_cake_scale);
    if (d.m_cake_scale <= 0.0f) d.m_cake_scale = 1.0f;

    d.m_item_count   = std::max(0, d.m_item_count);
    d.m_total_cakes  = std::max(0, d.m_total_cakes);
    d.m_center_boxes = std::max(0, d.m_center_boxes);
    if (d.m_total_cakes > 0) d.m_item_count = d.m_total_cakes;
    // Without center boxes nobody collects items (the load is only the cakes)
    if (d.m_center_boxes == 0) ItemManager::disableItemCollection();
}

// --frame-load-arena=T: Free-For-All on arena T. Called after main.cpp has read
// --track / --numkarts, which would switch an arena to 3 strikes.
void FrameLoadLogger::setupArena()
{
    std::string arena;
    if (!CommandLine::has("--frame-load-arena", &arena)) return;
    RaceManager* race_manager = RaceManager::get();
    race_manager->setTrack(arena);
    race_manager->setMinorMode(RaceManager::MINOR_MODE_FREE_FOR_ALL);
    race_manager->setHitCaptureTime(0, 0.0f);   // no limit: the test ends the race
    UserConfigParams::m_random_arena_item = false;
}

bool FrameLoadLogger::isLoadPhase()
{
    return m_data.m_item_count > 0 &&
           m_data.m_race_ticks >= stk_config->time2Ticks(WARMUP_SEC + PHASE_SEC);
}

// A row is only complete at the next frame start, when its frame time is known.
void FrameLoadLogger::onFrameStart()
{
    const double now_ms = getTimeMilliseconds();
    if (m_data.m_row_pending)
    {
        m_data.m_row.frame_ms = now_ms - m_data.m_frame_start_ms;
        m_data.m_rows.push_back(m_data.m_row);
        m_data.m_row_pending = false;
    }
    m_data.m_frame_start_ms = now_ms;
    m_data.m_ticks_in_frame = 0;
    m_data.m_overhead_ms = 0.0;
    std::fill(m_data.m_section_sum_ms, m_data.m_section_sum_ms + S_COUNT, 0.0);
}

void FrameLoadLogger::begin(Section section)
{
    m_data.m_section_start_ms[section] = getTimeMilliseconds();
}

void FrameLoadLogger::end(Section section)
{
    m_data.m_section_sum_ms[section] +=
        getTimeMilliseconds() - m_data.m_section_start_ms[section];
}

void FrameLoadLogger::onTick()
{
    m_data.m_ticks_in_frame++;
    if (!m_logging || !World::getWorld() ||
        !World::getWorld()->isActiveRacePhase())
        return;
    if (m_data.m_race_ticks >=
        stk_config->time2Ticks(WARMUP_SEC + PHASE_SEC + m_data.m_load_sec))
    {
        stopLogging();
        main_loop->requestAbort();
        return;
    }
    if (isLoadPhase()) updateLoadCakes();
    m_data.m_race_ticks++;
}

void FrameLoadLogger::updateLog(bool race_active)
{
    if (!m_logging)
    {
        if (race_active && !m_data.m_done) startLogging();
        return;
    }
    if (!race_active) return stopLogging();
    if (!World::getWorld()->isActiveRacePhase()) return;

    updateVisibility();
    Data::Row& row = m_data.m_row;
    row.id    = (int)m_data.m_rows.size() + 1;
    row.phase = m_data.m_race_ticks < stk_config->time2Ticks(WARMUP_SEC) ? "warmup" :
                isLoadPhase() ? "load" : "base";
    row.ticks_in_frame = m_data.m_ticks_in_frame;
    row.active_projectiles = row.visible_projectiles = 0;
    for (const Data::LoadCake& load : m_data.m_load_cakes)
    {
        if (load.cake.expired()) continue;
        row.active_projectiles++;
        if (load.visible) row.visible_projectiles++;
    }
    row.overhead_ms = m_data.m_overhead_ms;
    std::copy(m_data.m_section_sum_ms, m_data.m_section_sum_ms + S_COUNT,
              row.section_ms);
    m_data.m_row_pending = true;
}

void FrameLoadLogger::startLogging()
{
    m_logging = true;
    m_data.m_rows.reserve(16384);   // no realloc while measuring
    const int karts = (int)World::getWorld()->getNumKarts();
    if (m_data.m_total_cakes > 0 && karts > 0)
    {
        // The leftover (total % karts) cakes go to random karts, one each
        std::vector<int> ids(karts);
        std::iota(ids.begin(), ids.end(), 0);
        std::shuffle(ids.begin(), ids.end(), std::mt19937(std::random_device()()));
        m_data.m_extra_cake.assign(karts, false);
        std::string list;
        for (int i = 0; i < m_data.m_total_cakes % karts; i++)
        {
            m_data.m_extra_cake[ids[i]] = true;
            list += " " + std::to_string(ids[i]);
        }
        Log::info("FrameLoad", "%d cakes: %d per kart, +1 for karts:%s",
                  m_data.m_total_cakes, m_data.m_total_cakes / karts, list.c_str());
    }
    if (m_data.m_center_boxes > 0) placeCenterBoxes();
    AbstractKart* kart = World::getWorld()->getLocalPlayerKart(0);
    if (RaceManager::get()->isBattleMode())
        kart->setController(new FrameLoadBattleAI(kart));
    else
        kart->setController(new FrameLoadAI(kart));
}

void FrameLoadLogger::stopLogging()
{
    m_logging = m_data.m_row_pending = false;
    m_data.m_done = true;
    const int karts = RaceManager::get()->getNumberOfKarts();
    std::ostringstream rows;
    rows << std::fixed << std::setprecision(3);
    for (const Data::Row& r : m_data.m_rows)
        rows << r.id << "," << r.phase << "," << karts << ","
             << m_data.m_item_count << "," << r.active_projectiles << ","
             << r.frame_ms << "," << r.section_ms[S_UPDATE] << ","
             << r.section_ms[S_GRAPHICS] << "," << r.section_ms[S_RENDER] << ","
             << r.ticks_in_frame << "," << r.section_ms[S_PHYSICS] << ","
             << r.section_ms[S_KARTS] << "," << r.section_ms[S_PROJECTILES] << ","
             << r.visible_projectiles << "," << r.overhead_ms << "\n";
    writeTestCsv("frame_load", m_data.m_log_dir,
                 "frame_id,phase,kart_count,item_count,active_projectiles,"
                 "frame_ms,update_ms,graphics_ms,render_ms,ticks_in_frame,"
                 "physics_ms,karts_ms,projectiles_ms,visible_projectiles,"
                 "test_overhead_ms", rows.str());
}

// Keeps the load cakes alive, put back on their slots each tick so they don't
// home. Each explodes 0.5..1.5 s after its start, with Flyable::hit(), not
// Cake::hit(): its explode() throws the karts in range.
void FrameLoadLogger::updateLoadCakes()
{
    const int now = World::getWorld()->getTicksSinceStart();
    std::vector<Data::LoadCake>& cakes = m_data.m_load_cakes;
    cakes.erase(std::remove_if(cakes.begin(), cakes.end(),
        [now](const Data::LoadCake& load)
        {
            std::shared_ptr<Flyable> cake = load.cake.lock();
            if (cake && now < load.explode_tick) return false;
            m_data.m_load_cake_set.erase(load.raw);
            if (cake) cake->Flyable::hit(NULL);
            return true;
        }), cakes.end());

    // Projectile id = type + kart + tick: at most one new cake per kart per tick
    const int karts = (int)World::getWorld()->getNumKarts();
    if (m_data.m_total_cakes > 0)
    {
        std::vector<int> count(karts, 0);
        for (const Data::LoadCake& load : cakes) count[load.kart]++;
        for (int i = 0; i < karts; i++)
            if (count[i] < kartCakeCount(i)) spawnCake(i, now);
    }
    else
    {
        for (int i = 0; i < karts && (int)cakes.size() < m_data.m_item_count; i++)
            spawnCake(i, now);
    }
    placeCakes();
}

// A load cake owned by kart: hits nothing, --frame-load-cake-scale sized.
void FrameLoadLogger::spawnCake(int kart, int now)
{
    std::shared_ptr<Flyable> cake = ProjectileManager::get()->newProjectile(
        World::getWorld()->getKart(kart), PowerupManager::POWERUP_CAKE);
    if (!cake || !cake->getBody()) return;
    btRigidBody* body = cake->getBody();
    body->setCollisionFlags(body->getCollisionFlags() |
                            btCollisionObject::CF_NO_CONTACT_RESPONSE);
    const float s = m_data.m_cake_scale;
    if (s != 1.0f)
    {
        if (cake->getNode()) cake->getNode()->setScale(core::vector3df(s, s, s));
        if (body->getCollisionShape())
            body->getCollisionShape()->setLocalScaling(btVector3(s, s, s));
    }
    // Golden ratio steps: explosions spread evenly over 0.5..1.5 s
    const float lifetime_sec =
        0.5f + std::fmod(m_data.m_cakes_spawned++ * 0.618034f, 1.0f);
    m_data.m_load_cakes.push_back({ cake, cake.get(),
        now + stk_config->time2Ticks(lifetime_sec), kart, false });
    m_data.m_load_cake_set.insert(cake.get());
}

// Race: all cakes on raceCakeSlots() of the player kart, moving with it.
// Battle: each kart's cakes on its kartCakeSlots().
void FrameLoadLogger::placeCakes()
{
    World* world = World::getWorld();
    const bool battle = m_data.m_total_cakes > 0;
    AbstractKart* player = world->getLocalPlayerKart(0);
    std::vector<std::vector<Vec3> > slots(world->getNumKarts());
    if (battle)
        for (unsigned int i = 0; i < slots.size(); i++)
            slots[i] = kartCakeSlots(world->getKart(i));
    else
        slots[0] = raceCakeSlots(player);
    std::vector<size_t> next(slots.size(), 0);
    for (Data::LoadCake& load : m_data.m_load_cakes)
    {
        const int k = battle ? load.kart : 0;
        std::shared_ptr<Flyable> cake = load.cake.lock();
        if (!cake || next[k] >= slots[k].size()) continue;
        btTransform transform = cake->getBody()->getWorldTransform();
        transform.setOrigin(slots[k][next[k]++]);
        cake->getBody()->setWorldTransform(transform);
        cake->getBody()->setInterpolationWorldTransform(transform);
        cake->getBody()->setLinearVelocity(
            battle ? world->getKart(k)->getVelocity() : player->getVelocity());
        cake->setTrans(transform);
    }
}

// Race: on the driveline in front of the kart (--frame-load-hidden: behind it,
// out of view), first row --frame-load-distance m away, a row every ROW_GAP m.
std::vector<Vec3> FrameLoadLogger::raceCakeSlots(AbstractKart* kart)
{
    std::vector<Vec3> slots;
    LinearWorld* world = dynamic_cast<LinearWorld*>(World::getWorld());
    if (!world) return slots;
    int node = world->getTrackSector(kart->getWorldKartId())->getCurrentGraphNode();
    if (node < 0) return slots;
    const int rows = (m_data.m_item_count + LANES * LAYERS - 1) / (LANES * LAYERS);
    const float first_row = m_data.m_distance >= 0.0f ? m_data.m_distance
                          : m_data.m_hidden ? HIDDEN_FIRST_ROW_DISTANCE
                                            : FIRST_ROW_DISTANCE;
    const float length = first_row + rows * ROW_GAP;

    // Driveline points from the kart on, long enough for all rows
    std::vector<btVector3> path(1, kart->getXYZ());
    float path_length = 0.0f;
    for (int i = 0; i < MAX_PATH_NODES && path_length < length; i++)
    {
        const DriveNode* drive_node = DriveGraph::get()->getNode(node);
        if (m_data.m_hidden ? drive_node->getNumberOfPredecessors() == 0
                            : drive_node->getNumberOfSuccessors() == 0)
            break;
        node = m_data.m_hidden ? drive_node->getPredecessor(0)
                               : drive_node->getSuccessor(0);
        if (node < 0) break;
        const btVector3 center = DriveGraph::get()->getNode(node)->getCenter();
        path_length += (center - path.back()).length();
        path.push_back(center);
    }

    const btVector3 up(0.0f, 1.0f, 0.0f);
    size_t segment = 0;
    float  segment_start = 0.0f;
    for (int row = 0; row < rows; row++)
    {
        const float distance = first_row + row * ROW_GAP;
        while (segment + 1 < path.size() &&
               segment_start + (path[segment + 1] - path[segment]).length() < distance)
        {
            segment_start += (path[segment + 1] - path[segment]).length();
            segment++;
        }
        if (segment + 1 >= path.size()) break;
        const btVector3 forward = (path[segment + 1] - path[segment]).normalized();
        const btVector3 right = forward.cross(up).normalized();
        const btVector3 row_center = path[segment] +
            forward * (distance - segment_start) + up * CAKE_HEIGHT;
        for (int layer = 0; layer < LAYERS; layer++)
            for (int lane = 0; lane < LANES &&
                               (int)slots.size() < m_data.m_item_count; lane++)
                slots.push_back(row_center + right * ((lane - LANES / 2) * LANE_WIDTH) +
                                up * (layer * LAYER_GAP));
    }
    return slots;
}

// Battle: kartCakeCount() cakes in rows behind the kart, KART_FIRST_ROW m away;
// --frame-load-per-kart-rows gives the cakes per row (later rows: LANES).
// Walls are not checked: the cakes touch nothing.
std::vector<Vec3> FrameLoadLogger::kartCakeSlots(AbstractKart* kart)
{
    std::vector<Vec3> slots;
    btVector3 back = -kart->getTrans().getBasis().getColumn(2);
    back.setY(0.0f);
    if (back.length2() < 1e-6f) return slots;
    back.normalize();
    const btVector3 up(0.0f, 1.0f, 0.0f);
    const btVector3 right = back.cross(up).normalized();
    const float lane_width = m_data.m_kart_gap > 0.0f ? m_data.m_kart_gap : LANE_WIDTH;
    const float row_gap    = m_data.m_kart_gap > 0.0f ? m_data.m_kart_gap : ROW_GAP;
    const int count = kartCakeCount(kart->getWorldKartId());
    for (int row = 0; (int)slots.size() < count; row++)
    {
        const btVector3 row_center = kart->getXYZ() +
            back * (KART_FIRST_ROW + row * row_gap) + up * CAKE_HEIGHT;
        const int lanes = row < (int)m_data.m_kart_rows.size()
                        ? m_data.m_kart_rows[row] : LANES;
        for (int lane = 0; lane < lanes && (int)slots.size() < count; lane++)
            slots.push_back(row_center + right * ((lane - (lanes - 1) * 0.5f) * lane_width));
    }
    return slots;
}

// Battle: --frame-load-total-cakes spread evenly, +1 for the m_extra_cake karts
int FrameLoadLogger::kartCakeCount(int kart)
{
    const int karts = (int)World::getWorld()->getNumKarts();
    const bool extra = kart < (int)m_data.m_extra_cake.size() && m_data.m_extra_cake[kart];
    return m_data.m_total_cakes / karts + (extra ? 1 : 0);
}

// A cake counts as visible when it is in the camera view frustum and no part
// of the track lies between the camera and the cake. Checks
// VISIBILITY_CHECKS_PER_FRAME cakes per frame; the others keep their last result.
void FrameLoadLogger::updateVisibility()
{
    std::vector<Data::LoadCake>& cakes = m_data.m_load_cakes;
    if (cakes.empty() || Camera::getNumCameras() == 0) return;
    const double start_ms = getTimeMilliseconds();
    scene::ICameraSceneNode* camera = Camera::getCamera(0)->getCameraSceneNode();
    const scene::SViewFrustum& frustum = *camera->getViewFrustum();
    const Vec3 eye(camera->getAbsolutePosition());
    const TriangleMesh& mesh = Track::getCurrentTrack()->getTriangleMesh();
    for (int n = 0; n < VISIBILITY_CHECKS_PER_FRAME && n < (int)cakes.size(); n++)
    {
        Data::LoadCake& load = cakes[m_data.m_visibility_next++ % cakes.size()];
        std::shared_ptr<Flyable> cake = load.cake.lock();
        if (!cake) continue;
        const Vec3 position = cake->getXYZ();
        load.visible = true;
        for (int i = 0; i < scene::SViewFrustum::VF_PLANE_COUNT; i++)
            if (frustum.planes[i].classifyPointRelation(position.toIrrVector()) ==
                core::ISREL3D_FRONT)
                load.visible = false;
        btVector3 hit_point;
        const Material* material;
        if (load.visible && mesh.castRay(eye, position, &hit_point, &material))
            load.visible = false;
    }
    m_data.m_overhead_ms += getTimeMilliseconds() - start_ms;
}

// Explosion: brightness for the cake explosion particles (1 = as in STK)
float FrameLoadLogger::cakeExplosionIntensity()
{
    return m_enabled ? m_data.m_cake_fx : 1.0f;
}

// Physics: true for a load cake, which hits nothing (item projectiles hit).
bool FrameLoadLogger::ignoreProjectileHits(const Flyable* flyable)
{
    return m_logging && m_data.m_load_cake_set.count(flyable) > 0;
}

// --frame-load-center-boxes: every item of the arena is taken away, then N
// bonus boxes go on the N arena nodes nearest to the center of all nodes.
void FrameLoadLogger::placeCenterBoxes()
{
    ArenaGraph* graph = ArenaGraph::get();
    ItemManager* items = Track::getCurrentTrack()->getItemManager();
    if (!graph || !items || graph->getNumNodes() == 0)
    {
        Log::warn("FrameLoad", "--frame-load-center-boxes: needs an arena.");
        return;
    }
    for (unsigned int i = 0; i < items->getNumberOfItems(); i++)
        if (ItemState* item = items->getItem(i))
            item->setTicksTillReturn(stk_config->time2Ticks(99999.0f));
    Vec3 center(0.0f, 0.0f, 0.0f);
    for (unsigned int i = 0; i < graph->getNumNodes(); i++)
        center += graph->getNode(i)->getCenter();
    center /= (float)graph->getNumNodes();
    std::vector<std::pair<float, unsigned int> > nodes;
    for (unsigned int i = 0; i < graph->getNumNodes(); i++)
    {
        Vec3 d = graph->getNode(i)->getCenter() - center;
        d.setY(0.0f);
        nodes.push_back(std::make_pair(d.length2(), i));
    }
    std::sort(nodes.begin(), nodes.end());
    const Vec3 up(0.0f, 1.0f, 0.0f);
    for (int n = 0; n < m_data.m_center_boxes && n < (int)nodes.size(); n++)
        items->placeItem(ItemState::ITEM_BONUS_BOX,
                         graph->getNode(nodes[n].second)->getCenter(), up);
}
