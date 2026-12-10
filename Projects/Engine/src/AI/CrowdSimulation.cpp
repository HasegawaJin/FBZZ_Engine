/// @file    CrowdSimulation.cpp
/// @brief   処理量を制限した空間検索と判断、および安全制約付きの 3D 操舵。
/// @author  Hasegawa Jin
/// @date    2026-10-11
#include <Engine/AI/CrowdSimulation.hpp>
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <functional>
#include <limits>

namespace fbzz::ai {
namespace {
using V = math::Vector3;
constexpr float EPS = 0.00001f;
constexpr std::size_t SPHERE_LINEAR_LIMIT = 8;
constexpr std::size_t SPHERE_NODE_BUDGET = 64;
constexpr std::size_t PROJECTION_REQUERY_LIMIT = 4;
constexpr std::size_t MAX_AGENTS = 4096;
constexpr std::size_t MAX_PROFILES = 64;
constexpr std::size_t MAX_THREATS = 64;
constexpr std::size_t MAX_OBSTACLES = 256;
constexpr std::size_t MAX_NEIGHBOR_CANDIDATES = 256;
constexpr std::uint32_t VALID_AGENT_FLAGS = CrowdFlags::ACTIVE | CrowdFlags::REQUEST_DECISION | CrowdFlags::OVERRIDE_STEERING;

float Axis(V value, int axis) {
    if (axis == 0) {
        return value.x;
    }
    return axis == 1 ? value.y : value.z;
}
bool Scalar(float v)
{
    return std::isfinite(v) && std::abs(v) <= 1000000;
}
bool Vector(V v)
{
    return Scalar(v.x) && Scalar(v.y) && Scalar(v.z);
}
bool Nonnegative(float v)
{
    return Scalar(v) && v >= 0;
}
V Unit(V v, V fallback = {0, 0, 1})
{
    const float l = v.Length();
    return l > EPS ? v / l : fallback;
}
V Limit(V v, float maximum)
{
    const float l = v.Length();
    return l > maximum && l > EPS ? v * (maximum / l) : v;
}
V Clamp(V v, V lo, V hi) { return {std::clamp(v.x, lo.x, hi.x), std::clamp(v.y, lo.y, hi.y), std::clamp(v.z, lo.z, hi.z)}; }
std::uint32_t Random(std::uint32_t& seed)
{
    std::uint32_t x = seed ? seed : 0x9E3779B9U;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return seed = x;
}
float UnitRandom(std::uint32_t& seed)
{
    return static_cast<float>(Random(seed) >> 8) / 16777216.0f;
}
V RandomPoint(std::uint32_t& seed, V lo, V hi) {
    const float x = UnitRandom(seed), y = UnitRandom(seed), z = UnitRandom(seed);
    return {lo.x + (hi.x - lo.x) * x, lo.y + (hi.y - lo.y) * y, lo.z + (hi.z - lo.z) * z};
}
std::uint32_t Hash(int x, int y, int z) {
    return (static_cast<std::uint32_t>(x) * 73856093U) ^ (static_cast<std::uint32_t>(y) * 19349663U) ^ (static_cast<std::uint32_t>(z) * 83492791U);
}
float Interval(const CrowdSettings& settings, V position) {
    const float observerDistanceSq = (position - settings.observer).LengthSq();
    if (observerDistanceSq <= settings.nearDistance * settings.nearDistance) {
        return settings.nearInterval;
    }
    if (observerDistanceSq <= settings.midDistance * settings.midDistance) {
        return settings.midInterval;
    }
    return settings.farInterval;
}
CrowdMode Mode(const CrowdAgent& a) {
    if (a.threatIn > 0 || a.intent == CrowdIntent::FLEE) {
        return CrowdMode::FLEE;
    }
    if (a.intent == CrowdIntent::PURSUE) {
        return CrowdMode::PURSUE;
    }
    if (a.intent == CrowdIntent::ARRIVE) {
        return CrowdMode::ARRIVE;
    }
    if (a.intent == CrowdIntent::HOLD) {
        return CrowdMode::HOLD;
    }
    return CrowdMode::CRUISE;
}
/// @brief 生息域と観測者の座標が有限で、生息域の各軸の最小値が最大値より小さいか調べる。
bool ValidHabitat(const CrowdSettings& settings) {
    return Vector(settings.minimum) && Vector(settings.maximum) && Vector(settings.observer)
        && settings.minimum.x < settings.maximum.x && settings.minimum.y < settings.maximum.y
        && settings.minimum.z < settings.maximum.z;
}

/// @brief 観測距離の区分と、その区分で使う判断間隔が使える値か調べる。
bool ValidDecisionSchedule(const CrowdSettings& settings) {
    return Nonnegative(settings.nearDistance) && Nonnegative(settings.midDistance)
        && settings.nearDistance <= settings.midDistance && Nonnegative(settings.nearInterval)
        && Nonnegative(settings.midInterval) && Nonnegative(settings.farInterval);
}

/// @brief 実経過時間と、移動の積分に使える刻みの上限が使える値か調べる。
bool ValidTimeStep(const CrowdSettings& settings) {
    return Nonnegative(settings.maximumDelta) && settings.maximumDelta > 0.0f
        && settings.maximumDelta <= 1.0f && Nonnegative(settings.deltaSeconds);
}

/// @brief 探索で採用する近傍数は候補数以内とし、更新全体での判断数も制限されているか調べる。
bool ValidDecisionBudget(const CrowdSettings& settings) {
    return settings.candidateLimit != 0 && settings.candidateLimit <= MAX_NEIGHBOR_CANDIDATES
        && settings.neighborLimit != 0 && settings.neighborLimit <= settings.candidateLimit
        && settings.maximumDecisions <= MAX_AGENTS;
}

/// @brief 生息域と判断・移動の設定がシミュレーションの入力範囲に収まるか調べる。
/// @param[in] settings 生息域と観測者のワールド座標、判断の頻度と上限、移動の時間設定。
bool ValidSettings(const CrowdSettings& settings) {
    return ValidHabitat(settings) && ValidDecisionSchedule(settings) && ValidTimeStep(settings)
        && ValidDecisionBudget(settings) && Nonnegative(settings.fearDecay) && Nonnegative(settings.threatMemory)
        && Nonnegative(settings.avoidanceLookahead) && settings.reserved == 0;
}

/// @brief 近傍の探索、操舵、床追従に使うプロファイルを検証する。
/// @param[in] profile 個体の操舵設定。半径はワールド空間の [m]。
/// @param[in] settings 検証済みの生息域。個体の直径が全軸に収まるか確認する。
bool ValidProfile(const CrowdProfile& profile, const CrowdSettings& settings) {
    // 分離に使う近傍は、グリッドで調べる近傍半径に含まれる必要がある。
    if (!Nonnegative(profile.neighborRadius) || profile.neighborRadius < 0.001f) {
        return false;
    }
    if (!Nonnegative(profile.separationRadius) || profile.separationRadius > profile.neighborRadius) {
        return false;
    }
    const bool invalidSteeringWeights = !Nonnegative(profile.cohesion) || !Nonnegative(profile.alignment)
        || !Nonnegative(profile.separation) || !Nonnegative(profile.goalWeight);
    if (invalidSteeringWeights) {
        return false;
    }

    // 巡航と逃走の速度、および一度の積分で使う加速・旋回の上限を確認する。
    if (!Nonnegative(profile.cruiseSpeed) || profile.cruiseSpeed > 1000
        || !Nonnegative(profile.fleeSpeed) || profile.fleeSpeed > 1000) {
        return false;
    }
    if (!Nonnegative(profile.maximumAcceleration) || profile.maximumAcceleration > 10000
        || !Nonnegative(profile.maximumTurnRate) || profile.maximumTurnRate > 1000) {
        return false;
    }

    // 生息域の全軸で、個体の半径を引いた後にも移動範囲が残る必要がある。
    if (!Nonnegative(profile.arrivalRadius) || !Nonnegative(profile.slowingRadius) || !Nonnegative(profile.bodyRadius)) {
        return false;
    }
    const float shortestHabitatExtent = std::min({
        settings.maximum.x - settings.minimum.x,
        settings.maximum.y - settings.minimum.y,
        settings.maximum.z - settings.minimum.z,
    });
    if (profile.bodyRadius * 2 >= shortestHabitatExtent) {
        return false;
    }
    return Nonnegative(profile.floorOffset) && Nonnegative(profile.floorAttraction) && profile.followFloor <= 1;
}

/// @brief 個体のスナップショットと、同じバッチ内の参照先を検証する。
/// @param[in] agent 位置・速度と前回の更新結果を持つ個体。
/// @param[in] profileCount バッチに含まれるプロファイル数。
/// @param[in] agentCount バッチに含まれる個体数。
bool ValidAgent(const CrowdAgent& agent, std::size_t profileCount, std::size_t agentCount) {
    // 操舵の入力と前回の脅威位置を検証してから、個体の上下限を確認する。
    if (!Vector(agent.position) || !Vector(agent.velocity) || !Vector(agent.desiredVelocity)) {
        return false;
    }
    if (!Vector(agent.goal) || !Vector(agent.target) || !Vector(agent.targetVelocity)
        || !Vector(agent.externalVelocity) || !Vector(agent.dangerPosition)) {
        return false;
    }
    if (!Scalar(agent.floor) || !Scalar(agent.ceiling) || agent.floor > agent.ceiling) {
        return false;
    }

    // 判断の残り時間は期限切れを表す負値も受け入れる。経過時間と記憶時間は非負。
    if (!Nonnegative(agent.fear) || agent.fear > 1) {
        return false;
    }
    if (!Scalar(agent.decisionIn) || !Nonnegative(agent.decisionAge)
        || !Nonnegative(agent.threatIn) || !Nonnegative(agent.stuckSeconds)) {
        return false;
    }

    // 列挙値と添字を確認し、走査中に範囲外のプロファイルや個体を参照しないようにする。
    if (agent.profile >= profileCount) {
        return false;
    }
    if (static_cast<std::uint32_t>(agent.intent) > static_cast<std::uint32_t>(CrowdIntent::EXTERNAL)
        || static_cast<std::uint32_t>(agent.mode) > static_cast<std::uint32_t>(CrowdMode::HOLD)
        || (agent.flags & ~VALID_AGENT_FLAGS)) {
        return false;
    }
    return Nonnegative(agent.sensedDistance) && agent.sensedIndex >= -1
        && agent.sensedIndex < static_cast<std::int32_t>(agentCount);
}

/// @brief スナップショット全体を、作業領域の確保や出力の書き込みより先に検証する。
/// @param[in] batch 生息域と更新の設定、プロファイル、更新前の個体、ワールド空間の脅威球と障害物球。
bool Valid(const CrowdBatch& batch) {
    const auto& settings = batch.settings;
    const auto profiles = batch.profiles;
    const auto agents = batch.agents;
    const auto threats = batch.threats;
    const auto obstacles = batch.obstacles;
    // 配列の上限を確認し、後続の検証と空間索引の処理量を抑える。
    if (agents.size() > MAX_AGENTS || profiles.empty() || profiles.size() > MAX_PROFILES
        || threats.size() > MAX_THREATS || obstacles.size() > MAX_OBSTACLES) {
        return false;
    }
    if (!ValidSettings(settings)) {
        return false;
    }

    // 設定を基準にプロファイルを調べ、その後で個体からの参照を照合する。
    for (const auto& profile : profiles) {
        if (!ValidProfile(profile, settings)) {
            return false;
        }
    }
    for (const auto& agent : agents) {
        if (!ValidAgent(agent, profiles.size(), agents.size())) {
            return false;
        }
    }

    // 空間索引に渡す球と、脅威への反応に使う強度・記憶時間を確認する。
    const bool validThreats = std::all_of(threats.begin(), threats.end(), [](const CrowdThreat& threat) {
        return Vector(threat.position) && Nonnegative(threat.radius)
            && Nonnegative(threat.strength) && threat.strength <= 1.0f && Nonnegative(threat.memory);
    });
    if (!validThreats) {
        return false;
    }
    return std::all_of(obstacles.begin(), obstacles.end(), [](const CrowdObstacle& obstacle) {
        return Vector(obstacle.position) && Nonnegative(obstacle.radius);
    });
}
V Turn(V velocity, V desired, float maximumAngle) {
    const float speed = desired.Length();
    if (velocity.LengthSq() < EPS * EPS || speed < EPS) {
        return desired;
    }
    const V from = Unit(velocity), to = desired / speed;
    const float angle = std::acos(std::clamp(V::Dot(from, to), -1.0f, 1.0f));
    if (angle <= maximumAngle || angle < EPS) {
        return desired;
    }
    V tangent = to - from * V::Dot(from, to);
    if (tangent.LengthSq() < EPS * EPS) {
        tangent = V::Cross(from, std::abs(from.y) < 0.9f ? V{0, 1, 0} : V{1, 0, 0});
    }
    tangent = Unit(tangent);
    return (from * std::cos(maximumAngle) + tangent * std::sin(maximumAngle)) * speed;
}
}

void CrowdWorkspace::SpatialIndex::Reserve(std::size_t capacity) {
    if (m_bounds.size() < capacity) {
        m_bounds.resize(capacity);
    }
    if (m_order.size() < capacity) {
        m_order.resize(capacity);
    }
    if (m_nodes.size() < capacity * 2 - 1) {
        m_nodes.resize(capacity * 2 - 1);
    }
}

CrowdWorkspace::SpatialIndex::Bounds CrowdWorkspace::SpatialIndex::MakeBounds(V position, float radius) {
    Bounds result;
    constexpr double SLACK = 16.0 * std::numeric_limits<float>::epsilon();
    for (int axis = 0; axis < 3; ++axis) {
        const double center = Axis(position, axis);
        // 最終端点だけを広げても、丸めた球境界の近傍で 1000000 - 999990 のように桁落ちする場合を拾えない。
        const double margin = SLACK * (std::abs(center) + radius + 1.0);
        result.minimum[axis] = center - radius - margin;
        result.maximum[axis] = center + radius + margin;
    }
    return result;
}

bool CrowdWorkspace::SpatialIndex::Overlaps(const Bounds& left, const Bounds& right) {
    for (int axis = 0; axis < 3; ++axis)
        if (left.maximum[axis] < right.minimum[axis] || right.maximum[axis] < left.minimum[axis]) {
            return false;
        }
    return true;
}

/// @see https://pbr-book.org/4ed/Primitives_and_Intersection_Acceleration/Bounding_Volume_Hierarchies 木の探索順序によって、同じ強さの脅威の扱い、記憶時間、障害物への逐次投影が変わらないようにする。
template<class Sphere> void CrowdWorkspace::SpatialIndex::Build(std::span<const Sphere> spheres) {
    m_count = spheres.size();
    m_nodeCount = 0;
    if (m_count <= SPHERE_LINEAR_LIMIT) {
        return;
    }
    for (std::size_t index = 0; index < m_count; ++index) {
        m_bounds[index] = MakeBounds(spheres[index].position, spheres[index].radius);
        m_order[index] = static_cast<std::uint16_t>(index);
    }
    const auto build = [&](auto&& self, std::uint16_t begin, std::uint16_t end) -> std::uint16_t {
        const auto index = static_cast<std::uint16_t>(m_nodeCount++);
        auto& node = m_nodes[index];
        node.begin = begin;
        node.end = end;
        node.left = node.right = 0;
        node.bounds = m_bounds[m_order[begin]];
        for (std::size_t item = begin + 1; item < end; ++item)
            for (int axis = 0; axis < 3; ++axis) {
                node.bounds.minimum[axis] = std::min(node.bounds.minimum[axis], m_bounds[m_order[item]].minimum[axis]);
                node.bounds.maximum[axis] = std::max(node.bounds.maximum[axis], m_bounds[m_order[item]].maximum[axis]);
            }
        if (end - begin <= 4) {
            return index;
        }
        int splitAxis = 0;
        for (int axis = 1; axis < 3; ++axis)
            if (node.bounds.maximum[axis] - node.bounds.minimum[axis] > node.bounds.maximum[splitAxis] - node.bounds.minimum[splitAxis]) {
                splitAxis = axis;
            }
        const auto middle = static_cast<std::uint16_t>(begin + (end - begin) / 2);
        std::nth_element(m_order.begin() + begin, m_order.begin() + middle, m_order.begin() + end,
            [&](std::uint16_t left, std::uint16_t right) {
                const float a = Axis(spheres[left].position, splitAxis), b = Axis(spheres[right].position, splitAxis);
                return a == b ? left < right : a < b;
            });
        node.left = self(self, begin, middle);
        node.right = self(self, middle, end);
        return index;
    };
    build(build, 0, static_cast<std::uint16_t>(m_count));
}

std::size_t CrowdWorkspace::SpatialIndex::All(std::span<std::uint16_t> candidates) const {
    assert(candidates.size() >= m_count);
    for (std::size_t index = 0; index < m_count; ++index) {
        candidates[index] = static_cast<std::uint16_t>(index);
    }
    return m_count;
}

std::size_t CrowdWorkspace::SpatialIndex::Query(V position, float radius, std::span<std::uint16_t> candidates) const {
    assert(candidates.size() >= m_count);
    if (!m_nodeCount || !Vector(position) || !Nonnegative(radius)) {
        return All(candidates);
    }
    const Bounds query = MakeBounds(position, radius);
    std::array<std::uint16_t, 16> stack{};
    std::size_t pending = 1, visited = 0, found = 0;
    while (pending) {
        if (++visited > SPHERE_NODE_BUDGET) {
            return All(candidates);
        }
        const auto& node = m_nodes[stack[--pending]];
        if (!Overlaps(node.bounds, query)) {
            continue;
        }
        if (node.left == node.right) {
            for (std::size_t item = node.begin; item < node.end; ++item)
                if (Overlaps(m_bounds[m_order[item]], query)) {
                    candidates[found++] = m_order[item];
                }
        } else {
            if (pending + 2 > stack.size()) {
                return All(candidates);
            }
            stack[pending++] = node.left;
            stack[pending++] = node.right;
        }
    }
    // プリミティブを等個数で分割し、二分木の格納量を抑える節。
    if (found == m_count) {
        return All(candidates);
    }
    std::sort(candidates.begin(), candidates.begin() + found);
    return found;
}

void CrowdWorkspace::Reserve(std::size_t capacity) {
    capacity = std::min(capacity, MAX_AGENTS);
    std::size_t cells = 8;
    while (cells < capacity * 2) {
        cells <<= 1;
    }
    if (m_cells.size() < cells) {
        m_cells.resize(cells);
    }
    if (m_next.size() < capacity) {
        m_next.resize(capacity);
    }
    m_threats.Reserve(MAX_THREATS);
    m_obstacles.Reserve(MAX_OBSTACLES);
}

/// @brief 1 回の StepCrowd が使う作業状態と、段階ごとの処理をまとめる。
/// @note CrowdWorkspace の private な格子と空間索引を使うため friend になっている。
struct CrowdStepper {
    /// 個体を囲む移動可能範囲。blocked は床と天井の間に個体が入らない場合。
    struct Habitat {
        V lo;            ///< 個体の中心が取れる最小角 (ワールド空間 [m])。
        V hi;            ///< 個体の中心が取れる最大角 (ワールド空間 [m])。
        bool blocked;    ///< 床と天井の間に個体が収まらず、y を 1 点へ潰した場合は true。
    };
    /// 1 個体の近傍走査で集める合計と処理量。
    struct NeighborScan {
        V cohesion{};                  ///< 同じグループの近傍の位置の合計。
        V alignment{};                 ///< 同じグループの近傍の速度の合計。
        V separation{};                ///< 分離半径内の近傍から離れる向きの合計。
        std::uint32_t tests = 0;       ///< 検査した候補の数。
        std::uint32_t neighbors = 0;   ///< 採用した同じグループの近傍の数。
        float nearestDistanceSq = 0;   ///< 検知対象の最近傍までの距離の 2 乗。
    };

    const CrowdBatch& in;        ///< 更新前のスナップショット。
    std::span<CrowdAgent> output; ///< 更新後の個体の書き込み先。
    CrowdWorkspace& w;           ///< 呼び出し側が所有する作業領域。
    CrowdStats result{};         ///< この更新の統計。
    float elapsed = 0;           ///< 判断の時間を進める実経過時間 [s]。
    float dt = 0;                ///< 移動の積分に使う、最大刻みで制限した時間 [s]。
    std::size_t count = 0;       ///< 個体数。
    float cellSize = 0.001f;     ///< 近傍検索の格子の 1 辺 [m]。
    std::size_t lastDecision = 0; ///< 最後に判断した個体の次の添字。次回の判断開始位置になる。
    std::array<std::uint16_t, std::max(MAX_THREATS, MAX_OBSTACLES)> sphereCandidates{}; ///< 球の空間索引が返す候補の添字。

    CrowdStepper(const CrowdBatch& batch, std::span<CrowdAgent> out, CrowdWorkspace& workspace)
        : in(batch), output(out), w(workspace), elapsed(batch.settings.deltaSeconds),
          dt(std::min(batch.settings.deltaSeconds, batch.settings.maximumDelta)), count(batch.agents.size()) {}

    static bool AcceptsInput(const CrowdBatch& batch, std::span<CrowdAgent> output);
    int Coord(float position) const;
    std::size_t CellSlot(int x, int y, int z) const;
    void PrepareGrid();
    void RegisterAgentsInGrid();
    void UpdateThreats();
    void ReactToThreats(CrowdAgent& a);
    void DecideAll();
    void Decide(std::size_t i);
    void ScanNeighbors(std::size_t i, CrowdAgent& a, const CrowdProfile& p, NeighborScan& scan);
    void ScanCell(const CrowdWorkspace::Cell& cell, std::size_t i, CrowdAgent& a, const CrowdProfile& p, NeighborScan& scan);
    void VisitNeighbor(int j, CrowdAgent& a, const CrowdProfile& p, NeighborScan& scan);
    void CatchFear(CrowdAgent& a, const CrowdAgent& neighbor);
    void SteerAll();
    void Steer(CrowdAgent& a);
    V DesiredVelocity(const CrowdAgent& a, const CrowdProfile& p, const Habitat& h);
    void AvoidObstacles(const CrowdAgent& a, const CrowdProfile& p, V& desired);
    void ProjectOutOfObstacles(CrowdAgent& a, float radius, V& next);
    void ConstrainToHabitat(CrowdAgent& a, const Habitat& h, V& next);
    void RecoverIfStuck(CrowdAgent& a, const CrowdProfile& p, V next);
    void RecordMotion(const CrowdAgent& a, V previousVelocity);
};

namespace {
bool IsActive(const CrowdAgent& a) { return (a.flags & CrowdFlags::ACTIVE) != 0; }

/// @brief 個体の中心が取れる範囲を、半径と床・天井から求める。入らない場合は y を 1 点へ潰す。
/// @param[in] s 生息域の最小角と最大角。
/// @param[in] a 床と天井の高さを持つ個体。
/// @param[in] radius 個体の半径 [m]。
CrowdStepper::Habitat AgentHabitat(const CrowdSettings& s, const CrowdAgent& a, float radius) {
    V lo = s.minimum + V{radius, radius, radius}, hi = s.maximum - V{radius, radius, radius};
    lo.y = std::max(lo.y, a.floor + radius);
    hi.y = std::min(hi.y, a.ceiling - radius);
    const bool blocked = lo.y > hi.y;
    if (blocked) {
        lo.y = hi.y = std::clamp((a.floor + a.ceiling) * 0.5f, s.minimum.y + radius, s.maximum.y - radius);
    }
    return {lo, hi, blocked};
}

/// @brief 範囲の端に近い軸へ、内側へ戻す加速度を足す。
/// @param[in] position 個体の座標の 1 軸分。
/// @param[in] lo 範囲の最小値。
/// @param[in] hi 範囲の最大値。
/// @param[in] radius 個体の半径 [m]。
/// @param[in] push 端から押し戻す加速度の大きさ。
/// @param[in,out] desired 希望速度の同じ軸の成分。
void PushFromWall(float position, float lo, float hi, float radius, float push, float& desired) {
    if (position < lo + radius) {
        desired += push;
    }
    if (position > hi - radius) {
        desired -= push;
    }
}

/// @brief 判断のたびに、徘徊の目標を範囲に収め、到着していれば新しい目標を選ぶ。
void UpdateWanderGoal(CrowdAgent& a, const CrowdProfile& p, const CrowdStepper::Habitat& h) {
    if (a.intent != CrowdIntent::WANDER) {
        return;
    }
    a.goal = Clamp(a.goal, h.lo, h.hi);
    if ((a.goal - a.position).LengthSq() < std::max(p.arrivalRadius * p.arrivalRadius, 0.01f)) {
        a.goal = RandomPoint(a.seed, h.lo, h.hi);
    }
}

/// @brief 追跡では目標の移動を先読みした位置、それ以外では設定済みの目標を返す。
V DecisionGoal(const CrowdAgent& a, const CrowdProfile& p) {
    if (a.intent != CrowdIntent::PURSUE) {
        return a.goal;
    }
    const float prediction = std::min((a.target - a.position).Length() / std::max(p.cruiseSpeed, EPS), 2.0f);
    return a.target + a.targetVelocity * prediction;
}

/// @brief 近傍の合計と目標への向きから希望速度を作り、個体へ書き込む。
void ApplyDecisionVelocity(CrowdAgent& a, const CrowdProfile& p, V goal, V heading, const CrowdStepper::NeighborScan& scan) {
    V desired = heading * p.goalWeight;
    if (scan.neighbors) {
        desired += Unit(scan.cohesion / static_cast<float>(scan.neighbors) - a.position, V{}) * p.cohesion + Unit(scan.alignment, V{}) * p.alignment + Limit(scan.separation, 3) * p.separation;
    }
    float speed = p.cruiseSpeed;
    if (a.intent == CrowdIntent::ARRIVE) {
        speed *= std::clamp((goal - a.position).Length() / std::max(p.slowingRadius, EPS), 0.0f, 1.0f);
    }
    if (a.intent == CrowdIntent::HOLD) {
        speed = 0;
    }
    a.desiredVelocity = Unit(desired, Unit(a.velocity)) * speed;
}

/// @brief 行動モードを更新し、変化したらイベントを立てる。
void UpdateMode(CrowdAgent& a) {
    const CrowdMode previousMode = a.mode;
    a.mode = Mode(a);
    if (a.mode != previousMode) {
        a.events |= CrowdEvents::MODE_CHANGED;
    }
}

/// @brief 到着判定の範囲に入る次の位置なら ARRIVED を立てて希望速度を消す。
void CheckArrival(CrowdAgent& a, const CrowdProfile& p, V next) {
    if (a.intent == CrowdIntent::ARRIVE && a.mode != CrowdMode::FLEE && (a.goal - next).Length() <= p.arrivalRadius) {
        if ((a.goal - a.position).Length() > p.arrivalRadius) {
            a.events |= CrowdEvents::ARRIVED;
        }
        a.desiredVelocity = {};
    }
}
}

bool CrowdStepper::AcceptsInput(const CrowdBatch& batch, std::span<CrowdAgent> output) {
    // 入力全体と出力の容量を検証する。失敗した場合は作業領域や出力を更新しない。
    if (output.size() < batch.agents.size()) {
        return false;
    }
    if (!Valid(batch)) {
        return false;
    }

    // 近傍は更新前の位置を参照するため、実際に書き込む範囲が入力と重なる場合は処理できない。
    if (batch.agents.empty()) {
        return true;
    }
    const std::less<const CrowdAgent*> before;
    const auto* inputEnd = batch.agents.data() + batch.agents.size();
    const auto* outputEnd = output.data() + batch.agents.size();
    const bool overlapsInput = before(batch.agents.data(), outputEnd) && before(output.data(), inputEnd);
    return !overlapsInput;
}

/// @brief ワールド座標の 1 軸を格子の整数座標へ変換する。
int CrowdStepper::Coord(float position) const {
    return static_cast<int>(std::floor(position / cellSize));
}

/// @brief 格子の整数座標に対応するセルの添字を、ハッシュと線形探索で求める。
std::size_t CrowdStepper::CellSlot(int x, int y, int z) const {
    const std::size_t mask = w.m_cells.size() - 1;
    std::size_t slot = Hash(x, y, z) & mask;
    while (w.m_cells[slot].stamp == w.m_stamp && (w.m_cells[slot].x != x || w.m_cells[slot].y != y || w.m_cells[slot].z != z)) {
        slot = (slot + 1) & mask;
    }
    return slot;
}

/// @brief 現在のバッチの球を索引に登録し、近傍を調べるグリッドを世代番号で再利用できる状態にする。
void CrowdStepper::PrepareGrid() {
    w.Reserve(count);
    w.m_threats.Build(in.threats);
    w.m_obstacles.Build(in.obstacles);
    if (++w.m_stamp == 0) {
        for (auto& cell : w.m_cells) {
            cell.stamp = 0;
        }
        ++w.m_stamp;
    }
    for (const auto& p : in.profiles) {
        cellSize = std::max(cellSize, p.neighborRadius);
    }
    RegisterAgentsInGrid();
}

/// @brief 有効な個体を位置のセルへ連結リストで登録する。
void CrowdStepper::RegisterAgentsInGrid() {
    for (std::size_t i = 0; i < count; ++i) {
        const auto& a = in.agents[i];
        if (!IsActive(a)) {
            continue;
        }
        const int x = Coord(a.position.x), y = Coord(a.position.y), z = Coord(a.position.z);
        auto& cell = w.m_cells[CellSlot(x, y, z)];
        if (cell.stamp != w.m_stamp) {
            cell = {x, y, z, -1, w.m_stamp};
            ++result.occupiedCells;
        }
        w.m_next[i] = cell.head;
        cell.head = static_cast<int>(i);
    }
}

/// @brief 有効な個体の脅威を先に更新し、判断の予算を使い切った場合も逃走に反映できるようにする。
void CrowdStepper::UpdateThreats() {
    std::copy(in.agents.begin(), in.agents.end(), output.begin());
    for (std::size_t i = 0; i < count; ++i) {
        auto& a = output[i];
        a.events = 0;
        if (!IsActive(a)) {
            continue;
        }
        ReactToThreats(a);
    }
}

/// @brief 時間経過で恐怖と脅威の記憶を減らし、位置を含む最強の脅威へ反応して脅威の出入りイベントを立てる。
void CrowdStepper::ReactToThreats(CrowdAgent& a) {
    const bool hadThreat = a.threatIn > 0;
    a.decisionIn -= elapsed;
    a.decisionAge += elapsed;
    a.threatIn = std::max(0.0f, a.threatIn - elapsed);
    a.fear = std::max(0.0f, a.fear - in.settings.fearDecay * elapsed);
    float strongest = 0;
    const std::size_t threatCount = w.m_threats.Query(a.position, 0, sphereCandidates);
    for (std::size_t candidate = 0; candidate < threatCount; ++candidate) {
        const auto& t = in.threats[sphereCandidates[candidate]];
        if (t.group != UINT32_MAX && t.group != a.group) {
            continue;
        }
        if ((a.position - t.position).LengthSq() > t.radius * t.radius || t.strength <= strongest) {
            continue;
        }
        strongest = t.strength;
        a.dangerPosition = t.position;
        a.fear = std::max(a.fear, t.strength);
        a.threatIn = std::max(a.threatIn, std::max(t.memory, dt));
    }
    if (!hadThreat && a.threatIn > 0) {
        a.events |= CrowdEvents::THREAT_ENTERED;
        ++result.threatReactions;
    }
    if (hadThreat && a.threatIn <= 0) {
        a.events |= CrowdEvents::THREAT_LEFT;
    }
}

/// @brief 前回の続きから順に判断し、見送られた個体にも次回の判断枠が回るようにする。
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/overview-of-mass-gameplay-in-unreal-engine Simulation LOD で判断の頻度を移動から分離する設計。
void CrowdStepper::DecideAll() {
    const std::size_t start = count ? in.settings.decisionCursor % count : 0;
    lastDecision = start;
    for (std::size_t offset = 0; offset < count; ++offset) {
        const std::size_t i = (start + offset) % count;
        auto& a = output[i];
        if (!IsActive(a)) {
            continue;
        }
        const bool waitingForNextDecision = a.decisionIn > 0 && !(a.flags & CrowdFlags::REQUEST_DECISION);
        if (waitingForNextDecision) {
            continue;
        }
        if (result.decisions >= in.settings.maximumDecisions) {
            ++result.deferredDecisions;
            continue;
        }
        ++result.decisions;
        lastDecision = (i + 1) % count;
        Decide(i);
    }
    result.decisionCursor = static_cast<std::uint32_t>(lastDecision);
}

/// @brief 1 個体の判断を行う。目標と向きを決め、近傍を走査して希望速度を書き込む。
void CrowdStepper::Decide(std::size_t i) {
    const auto& s = in.settings;
    auto& a = output[i];
    const auto& p = in.profiles[a.profile];
    const Habitat h = AgentHabitat(s, a, p.bodyRadius);
    a.flags &= ~CrowdFlags::REQUEST_DECISION;
    a.decisionAge = 0;
    a.decisionIn = Interval(s, a.position);
    UpdateWanderGoal(a, p, h);
    const V goal = DecisionGoal(a, p);
    V heading = Unit(Clamp(goal, h.lo, h.hi) - a.position, Unit(a.velocity));
    if (a.intent == CrowdIntent::FLEE) {
        heading = Unit(a.position - a.target);
    }
    NeighborScan scan;
    ScanNeighbors(i, a, p, scan);
    result.candidateTests += scan.tests;
    result.neighbors += scan.neighbors;
    ApplyDecisionVelocity(a, p, goal, heading, scan);
}

/// @brief 周囲 27 セルの個体を、候補数と近傍数の上限まで調べて合計を集める。
/// @see https://www.red3d.com/cwr/boids/ 近傍だけで分離・整列・結合を評価し、全個体の組を処理しない Boids の規則。
/// @param[in] i 調べる個体の添字。自分自身は除く。
/// @param[in,out] a 最近傍の検知結果と、近傍から伝わる恐怖を書き込む個体。
/// @param[in] p 個体のプロファイル。
/// @param[out] scan 近傍の合計と検査数。
void CrowdStepper::ScanNeighbors(std::size_t i, CrowdAgent& a, const CrowdProfile& p, NeighborScan& scan) {
    a.sensedIndex = -1;
    a.sensedDistance = 0;
    scan.nearestDistanceSq = p.neighborRadius * p.neighborRadius;
    const auto& s = in.settings;
    const auto hasBudget = [&]() { return scan.tests < s.candidateLimit && scan.neighbors < s.neighborLimit; };
    const int cx = Coord(a.position.x), cy = Coord(a.position.y), cz = Coord(a.position.z);
    for (int z = -1; z <= 1 && hasBudget(); ++z) {
        for (int y = -1; y <= 1 && hasBudget(); ++y) {
            for (int x = -1; x <= 1 && hasBudget(); ++x) {
                const auto& cell = w.m_cells[CellSlot(cx + x, cy + y, cz + z)];
                if (cell.stamp != w.m_stamp) {
                    continue;
                }
                ScanCell(cell, i, a, p, scan);
            }
        }
    }
}

/// @brief 1 つのセルの連結リストをたどり、上限に達するまで近傍を評価する。
void CrowdStepper::ScanCell(const CrowdWorkspace::Cell& cell, std::size_t i, CrowdAgent& a, const CrowdProfile& p, NeighborScan& scan) {
    const auto& s = in.settings;
    for (int j = cell.head; j >= 0 && scan.tests < s.candidateLimit && scan.neighbors < s.neighborLimit; j = w.m_next[j]) {
        if (static_cast<std::size_t>(j) == i) {
            continue;
        }
        ++scan.tests;
        VisitNeighbor(j, a, p, scan);
    }
}

/// @brief 1 つの近傍候補を評価する。検知対象の更新と、同じグループなら結合・整列・分離・恐怖の伝播を行う。
void CrowdStepper::VisitNeighbor(int j, CrowdAgent& a, const CrowdProfile& p, NeighborScan& scan) {
    const auto& n = in.agents[j];
    const V away = a.position - n.position;
    const float distanceSq = away.LengthSq();
    if (distanceSq > p.neighborRadius * p.neighborRadius) {
        return;
    }
    if ((a.senseGroup == UINT32_MAX || a.senseGroup == n.group) && distanceSq <= scan.nearestDistanceSq) {
        scan.nearestDistanceSq = distanceSq;
        a.sensedIndex = j;
        a.sensedDistance = std::sqrt(distanceSq);
    }
    if (n.group != a.group) {
        return;
    }
    ++scan.neighbors;
    scan.cohesion += n.position;
    scan.alignment += n.velocity;
    if (distanceSq < p.separationRadius * p.separationRadius) {
        const V fallback = Unit(V{static_cast<float>((a.seed & 255) + 1), 0, static_cast<float>((a.seed >> 8) & 255) - 128});
        scan.separation += distanceSq > EPS * EPS ? away / std::max(distanceSq, 0.01f) : fallback;
    }
    CatchFear(a, n);
}

/// @brief 近傍がより強く怖がっていれば、その恐怖と危険位置を引き継ぐ。
void CrowdStepper::CatchFear(CrowdAgent& a, const CrowdAgent& neighbor) {
    if (!(neighbor.threatIn > 0 && neighbor.fear > a.fear + 0.05f)) {
        return;
    }
    if (a.threatIn <= 0) {
        a.events |= CrowdEvents::THREAT_ENTERED;
        ++result.threatReactions;
    }
    a.fear = neighbor.fear * 0.8f;
    a.threatIn = std::max(a.threatIn, in.settings.threatMemory);
    a.dangerPosition = neighbor.dangerPosition;
}

/// @brief 判断頻度に関係なく操舵を適用し、障害物と生息域で次の位置を制約する。
void CrowdStepper::SteerAll() {
    for (std::size_t i = 0; i < count; ++i) {
        auto& a = output[i];
        if (!IsActive(a)) {
            continue;
        }
        Steer(a);
    }
}

/// @brief 1 個体の希望速度から速度と次の位置を求め、制約・行き詰まりの復帰・統計を処理して位置を更新する。
void CrowdStepper::Steer(CrowdAgent& a) {
    const auto& p = in.profiles[a.profile];
    UpdateMode(a);
    const float radius = p.bodyRadius;
    const Habitat h = AgentHabitat(in.settings, a, radius);
    V desired = DesiredVelocity(a, p, h);
    const float maximumSpeed = a.mode == CrowdMode::FLEE ? p.fleeSpeed : p.cruiseSpeed;
    if (a.intent == CrowdIntent::ARRIVE && a.mode != CrowdMode::FLEE && (a.goal - a.position).Length() <= p.arrivalRadius) {
        desired = {};
    }
    desired = Turn(a.velocity, Limit(desired, maximumSpeed), p.maximumTurnRate * dt);
    const V previousVelocity = a.velocity;
    a.velocity += Limit(desired - a.velocity, p.maximumAcceleration * dt);
    V next = a.position + a.velocity * dt;
    CheckArrival(a, p, next);
    ProjectOutOfObstacles(a, radius, next);
    ConstrainToHabitat(a, h, next);
    RecoverIfStuck(a, p, next);
    RecordMotion(a, previousVelocity);
    a.position = next;
}

/// @brief 外部入力・逃走・床追従・障害物回避・壁からの押し戻しを順に重ねて、操舵前の希望速度を作る。
V CrowdStepper::DesiredVelocity(const CrowdAgent& a, const CrowdProfile& p, const Habitat& h) {
    const float radius = p.bodyRadius;
    V desired = a.desiredVelocity;
    if ((a.flags & CrowdFlags::OVERRIDE_STEERING) || a.intent == CrowdIntent::EXTERNAL) {
        desired = a.externalVelocity;
    }
    if (a.mode == CrowdMode::FLEE) {
        desired = Unit(a.position - (a.threatIn > 0 ? a.dangerPosition : a.target)) * p.fleeSpeed;
    }
    if (p.followFloor) {
        desired.y += (std::clamp(a.floor + p.floorOffset + radius, h.lo.y, h.hi.y) - a.position.y) * p.floorAttraction;
    }
    AvoidObstacles(a, p, desired);
    PushFromWall(a.position.x, h.lo.x, h.hi.x, radius, p.maximumAcceleration, desired.x);
    PushFromWall(a.position.y, h.lo.y, h.hi.y, radius, p.maximumAcceleration, desired.y);
    PushFromWall(a.position.z, h.lo.z, h.hi.z, radius, p.maximumAcceleration, desired.z);
    return desired;
}

/// @brief 少し先の位置が障害物の安全距離に入るなら、障害物から離れる加速度を足す。
void CrowdStepper::AvoidObstacles(const CrowdAgent& a, const CrowdProfile& p, V& desired) {
    const float radius = p.bodyRadius;
    const V ahead = a.position + a.velocity * in.settings.avoidanceLookahead;
    const std::size_t avoidanceCount = w.m_obstacles.Query(ahead, radius + p.separationRadius, sphereCandidates);
    for (std::size_t candidate = 0; candidate < avoidanceCount; ++candidate) {
        const auto& o = in.obstacles[sphereCandidates[candidate]];
        const V away = ahead - o.position;
        const float safe = o.radius + radius + p.separationRadius;
        if (away.LengthSq() < safe * safe) {
            desired += Unit(away, Unit(a.position - o.position)) * p.maximumAcceleration;
        }
    }
}

/// @brief 次の位置が障害物に入るなら表面へ押し出す。押し出しで新たに触れる後続の球も調べ直す。
void CrowdStepper::ProjectOutOfObstacles(CrowdAgent& a, float radius, V& next) {
    std::size_t projectionCount = w.m_obstacles.Query(next, radius, sphereCandidates), projectionQueries = 0;
    for (std::size_t candidate = 0; candidate < projectionCount;) {
        const auto obstacleIndex = sphereCandidates[candidate++];
        const auto& o = in.obstacles[obstacleIndex];
        const V away = next - o.position;
        const float safe = o.radius + radius;
        if (away.LengthSq() < safe * safe) {
            next = o.position + Unit(away, Unit(a.velocity)) * safe;
            a.events |= CrowdEvents::CONSTRAINED;
            if (projectionCount != in.obstacles.size()) {
                // 投影によって前回の検索外にある後続の球へ進入し得る。それ以前の添字は元の走査で既に通過している。
                projectionCount = projectionQueries++ < PROJECTION_REQUERY_LIMIT
                    ? w.m_obstacles.Query(next, radius, sphereCandidates) : w.m_obstacles.All(sphereCandidates);
                candidate = static_cast<std::size_t>(std::lower_bound(sphereCandidates.begin(), sphereCandidates.begin() + projectionCount,
                    static_cast<std::uint16_t>(obstacleIndex + 1)) - sphereCandidates.begin());
            }
        }
    }
}

/// @brief 次の位置を生息域へ収め、拘束があれば CONSTRAINED を立てて統計へ数える。範囲に入らない個体は停止する。
void CrowdStepper::ConstrainToHabitat(CrowdAgent& a, const Habitat& h, V& next) {
    const V constrained = Clamp(next, h.lo, h.hi);
    if ((constrained - next).LengthSq() > EPS * EPS || h.blocked) {
        a.events |= CrowdEvents::CONSTRAINED;
    }
    next = constrained;
    if (h.blocked) {
        a.velocity = {};
    }
    if (a.events & CrowdEvents::CONSTRAINED) {
        ++result.constraints;
    }
}

/// @brief 希望速度があるのに動けない時間を数え、2 秒以上続けばランダムな向きへ脱出させる。
void CrowdStepper::RecoverIfStuck(CrowdAgent& a, const CrowdProfile& p, V next) {
    if ((next - a.position).LengthSq() < 0.000001f && a.desiredVelocity.LengthSq() > 0.01f) {
        a.stuckSeconds += dt;
    }
    else {
        a.stuckSeconds = 0;
    }
    if (a.stuckSeconds >= 2) {
        a.desiredVelocity = Unit(RandomPoint(a.seed, {-1, -0.25f, -1}, {1, 0.25f, 1})) * p.cruiseSpeed;
        a.decisionIn = std::max(a.decisionIn, 0.5f);
        a.stuckSeconds = 0;
        a.events |= CrowdEvents::RECOVERED;
        ++result.recoveries;
    }
}

/// @brief 加速度と旋回量の最大値を統計へ記録する。
void CrowdStepper::RecordMotion(const CrowdAgent& a, V previousVelocity) {
    if (dt > 0) {
        result.maximumAcceleration = std::max(result.maximumAcceleration, (a.velocity - previousVelocity).Length() / dt);
    }
    if (a.velocity.LengthSq() > EPS * EPS && previousVelocity.LengthSq() > EPS * EPS) {
        result.maximumTurn = std::max(result.maximumTurn, std::acos(std::clamp(V::Dot(Unit(previousVelocity), Unit(a.velocity)), -1.0f, 1.0f)));
    }
}

bool StepCrowd(const CrowdBatch& batch, std::span<CrowdAgent> output, CrowdStats& stats, CrowdWorkspace& workspace) {
    if (!CrowdStepper::AcceptsInput(batch, output)) {
        return false;
    }
    CrowdStepper stepper(batch, output, workspace);
    stepper.PrepareGrid();
    stepper.UpdateThreats();
    stepper.DecideAll();
    stepper.SteerAll();
    stats = stepper.result;
    return true;
}
}
