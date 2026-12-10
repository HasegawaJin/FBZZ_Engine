/// @file    WorldPcg.cpp
/// @brief   ワールド座標を基準にバイオームを評価し、安定した配置キーを割り当て、設定を原子的に保存する。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#include <Engine/Scene/World/WorldPcg.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace fbzz::scene {
namespace world_pcg_detail {

constexpr uint64_t HASH_OFFSET = ::fbzz::util::FBZZ_STABLE_HASH_BASIS;
constexpr uint64_t HASH_PRIME = ::fbzz::util::FNV1A_64_PRIME;
constexpr uint32_t MAX_PCG_PLACEMENTS = 1048576;
constexpr uint64_t MAX_COMPETITION_DISTANCE_TESTS = 16000000;
constexpr uint64_t MAX_CANOPY_DISTANCE_TESTS = 16000000;
constexpr int MAX_CANOPY_COUNT = 1024;
constexpr uint64_t PLACEMENT_BUDGET_STREAM = 0x68e31da496e79bb3ull;
constexpr std::array<std::pair<const char*, float WorldPcgRule::*>, 16> RULE_NUMBERS{{
    {"spacing",&WorldPcgRule::spacing},{"density",&WorldPcgRule::density},
    {"noiseScale",&WorldPcgRule::noiseScale},{"clusterStrength",&WorldPcgRule::clusterStrength},
    {"minHeight",&WorldPcgRule::minHeight},{"maxHeight",&WorldPcgRule::maxHeight},
    {"minSlope",&WorldPcgRule::minSlope},{"maxSlope",&WorldPcgRule::maxSlope},
    {"minWaterDistance",&WorldPcgRule::minWaterDistance},{"maxWaterDistance",&WorldPcgRule::maxWaterDistance},
    {"minScale",&WorldPcgRule::minScale},{"maxScale",&WorldPcgRule::maxScale},
    {"minYaw",&WorldPcgRule::minYaw},{"maxYaw",&WorldPcgRule::maxYaw},
    {"embedDepth",&WorldPcgRule::embedDepth},{"protectedDistance",&WorldPcgRule::protectedDistance}}};
constexpr std::array<std::tuple<const char*, float WorldPcgRule::*, float>, 32> OPTIONAL_RULE_NUMBERS{{
    {"scaleBias", &WorldPcgRule::scaleBias, 1.0f}, {"embedJitter", &WorldPcgRule::embedJitter, 0.0f},
    {"waterLevelFade", &WorldPcgRule::waterLevelFade, 0.0f}, {"downslopeJitter", &WorldPcgRule::downslopeJitter, 0.0f},
    {"minPatch", &WorldPcgRule::minPatch, 0.0f}, {"maxPatch", &WorldPcgRule::maxPatch, 1.0f},
    {"minSpacing", &WorldPcgRule::minSpacing, 0.0f}, {"waterFade", &WorldPcgRule::waterFade, 0.0f},
    {"minNeighborDistance", &WorldPcgRule::minNeighborDistance, 0.0f},
    {"maxNeighborDistance", &WorldPcgRule::maxNeighborDistance, 0.0f},
    {"minMaterialWeight", &WorldPcgRule::minMaterialWeight, 0.25f},
    {"excludeMaterialWeight", &WorldPcgRule::excludeMaterialWeight, 0.35f},
    {"competitionRadius", &WorldPcgRule::competitionRadius, 0.0f},
    {"competitionPriority", &WorldPcgRule::competitionPriority, 0.0f},
    {"heightFade", &WorldPcgRule::heightFade, 0.0f}, {"slopeFade", &WorldPcgRule::slopeFade, 0.0f},
    {"aspectHeading", &WorldPcgRule::aspectHeading, 0.0f}, {"aspectHalfAngle", &WorldPcgRule::aspectHalfAngle, 180.0f},
    {"aspectMinSlope", &WorldPcgRule::aspectMinSlope, 3.0f}, {"aspectFade", &WorldPcgRule::aspectFade, 0.0f},
    {"canopyRadius", &WorldPcgRule::canopyRadius, 0.0f},
    {"minWaterOffset", &WorldPcgRule::minWaterOffset, -1000000.0f},
    {"maxWaterOffset", &WorldPcgRule::maxWaterOffset, 1000000.0f},
    {"minNearRelief", &WorldPcgRule::minNearRelief, -1000000.0f},
    {"maxNearRelief", &WorldPcgRule::maxNearRelief, 1000000.0f},
    {"minFarRelief", &WorldPcgRule::minFarRelief, -1000000.0f},
    {"maxFarRelief", &WorldPcgRule::maxFarRelief, 1000000.0f},
    {"maxCliffDistance", &WorldPcgRule::maxCliffDistance, 0.0f},
    {"cliffFarScale", &WorldPcgRule::cliffFarScale, 0.45f},
    {"minPathDistance", &WorldPcgRule::minPathDistance, 0.0f},
    {"maxPathDistance", &WorldPcgRule::maxPathDistance, 1000000.0f},
    {"pathFade", &WorldPcgRule::pathFade, 0.0f}}};
constexpr std::array<std::pair<const char*, std::string WorldPcgRule::*>, 7> OPTIONAL_RULE_STRINGS{{
    {"patchGroup", &WorldPcgRule::patchGroup}, {"neighborRule", &WorldPcgRule::neighborRule},
    {"includeMaterial", &WorldPcgRule::includeMaterial}, {"excludeMaterial", &WorldPcgRule::excludeMaterial},
    {"competitionGroup", &WorldPcgRule::competitionGroup}, {"canopySourceGroup", &WorldPcgRule::canopySourceGroup},
    {"canopyGroup", &WorldPcgRule::canopyGroup}}};
constexpr std::array<std::tuple<const char*, int WorldPcgRule::*, int>, 2> OPTIONAL_RULE_COUNTS{{
    {"minCanopyCount", &WorldPcgRule::minCanopyCount, 0}, {"maxCanopyCount", &WorldPcgRule::maxCanopyCount, -1}}};

bool Range(float value, float low, float high)
{
    return std::isfinite(value) && value >= low && value <= high;
}
bool Fail(std::string& diagnostic, const std::string& message)
{
    diagnostic = message;
    return false;
}
void Hash(uint64_t& hash, uint64_t value)
{
    hash = (hash ^ value) * HASH_PRIME;
}
void Hash(uint64_t& hash, std::string_view value)
{
    for (unsigned char c : value) {
        Hash(hash, c);
    }
    Hash(hash, 0);
}
void HashFloat(uint64_t& hash, float value)
{
    Hash(hash, std::bit_cast<uint32_t>(value));
}
void HashVector(uint64_t& hash, const math::Vector3& v)
{
    HashFloat(hash, v.x);
    HashFloat(hash, v.y);
    HashFloat(hash, v.z);
}
uint64_t Mix(uint64_t value)
{
    value ^= value >> 30;
    value *= 0xbf58476d1ce4e5b9ull;
    value ^= value >> 27;
    value *= 0x94d049bb133111ebull;
    return value ^ (value >> 31);
}
float Unit(uint64_t key, uint64_t stream)
{
    return static_cast<float>(Mix(key + stream * 0x9e3779b97f4a7c15ull) >> 40) / 16777216.0f;
}

float PlacementScale(const WorldPcgRule& rule, uint64_t key)
{
    // 累積分布 F(t)=t^(1/scaleBias) の逆変換で尺度をサンプリングする。恒等写像の分岐は既存プロファイルの結果をビット単位で維持する。
    /// @see https://www.pbr-book.org/4ed/Monte_Carlo_Integration/Sampling_Using_the_Inversion_Method PBRT 4e, Sampling Using the Inversion Method.
    const float unit = Unit(key, 5);
    return std::lerp(rule.minScale, rule.maxScale, rule.scaleBias == 1.0f ? unit : std::pow(unit, rule.scaleBias));
}

float Embedding(const WorldPcgRule& rule, uint64_t key)
{
    return rule.embedJitter == 0.0f ? rule.embedDepth : rule.embedDepth + rule.embedJitter * Unit(key, 6);
}

/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/procedural-content-generation-framework-node-reference-in-unreal-engine Epic PCG Node Reference: Apply Scale to Bounds and Self Pruning.
float CompetitionRadius(const WorldPcgRule& rule, float scale)
{
    return rule.competitionRadius * (rule.scaleCompetitionRadius ? scale : 1.0f);
}

struct PlacementCandidate {
    const WorldPcgRule* rule;
    WorldCellId lattice;
    uint64_t key;
    math::Vector3 groundPosition;
    math::Vector3 normal;
    float sizeMultiplier = 1.0f;
};

struct RankedPlacement {
    uint64_t rank;
    PlacementCandidate candidate;
};

bool PlacementRankLess(const RankedPlacement& left, const RankedPlacement& right)
{
    return std::tie(left.rank, left.candidate.rule->key, left.candidate.lattice.z, left.candidate.lattice.x)
        < std::tie(right.rank, right.candidate.rule->key, right.candidate.lattice.z, right.candidate.lattice.x);
}

bool LatticeRange(const WorldPcgProfile& profile,const WorldPcgRule& rule,int32_t& x0,int32_t& x1,int32_t& z0,int32_t& z1)
{
    const double margin = static_cast<double>(rule.embedDepth) + rule.embedJitter;
    const double a=std::floor((static_cast<double>(profile.bounds.min.x)-margin)/rule.spacing);
    const double b=std::ceil((static_cast<double>(profile.bounds.max.x)+margin)/rule.spacing);
    const double c=std::floor((static_cast<double>(profile.bounds.min.z)-margin)/rule.spacing);
    const double d=std::ceil((static_cast<double>(profile.bounds.max.z)+margin)/rule.spacing);
    constexpr double LOW=static_cast<double>(INT32_MIN)+1.0,HIGH=static_cast<double>(INT32_MAX)-1.0;
    if(a<LOW||b>HIGH||c<LOW||d>HIGH) {
        return false;
    }
    x0 = static_cast<int32_t>(a);
    x1 = static_cast<int32_t>(b);
    z0 = static_cast<int32_t>(c);
    z1 = static_cast<int32_t>(d);
    return true;
}

float Noise(uint64_t seed,float x,float z,float scale)
{
    const double gx=static_cast<double>(x)/scale,gz=static_cast<double>(z)/scale;
    const auto ix=static_cast<int32_t>(std::floor(gx)),iz=static_cast<int32_t>(std::floor(gz));
    float tx=static_cast<float>(gx-ix),tz=static_cast<float>(gz-iz);
    tx = tx * tx * (3.0f - 2.0f * tx);
    tz = tz * tz * (3.0f - 2.0f * tz);
    const auto value = [&](int32_t dx, int32_t dz) { return Unit(WorldCellSeed(seed, {ix + dx, iz + dz}, 91), 7); };
    return std::lerp(std::lerp(value(0,0),value(1,0),tx),std::lerp(value(0,1),value(1,1),tx),tz);
}

math::Vector3 Rotation(const WorldPcgRule& rule, uint64_t key, const math::Vector3& normal)
{
    const float sample = Unit(key, 4);
    const float yaw = math::ToRad(std::lerp(rule.minYaw, rule.maxYaw, sample));
    if (!rule.alignToSurface && !rule.alignDownslope) {
        return {0, yaw, 0};
    }
    const auto spin = math::Quaternion::FromAxisAngle(math::Vector3::UP, yaw);
    const auto axis=math::Vector3::Cross(math::Vector3::UP,normal);
    auto rotation=math::Quaternion{axis.x,axis.y,axis.z,1.0f+normal.y}.Normalized()*spin;
    if (rule.alignDownslope) {
        const auto downhill = normal * normal.y - math::Vector3::UP;
        if (downhill.LengthSq() > 0.000001f) {
            rotation = math::Quaternion::LookRotation(downhill.Normalized(), normal)
                * math::Quaternion::FromAxisAngle(math::Vector3::UP,
                    math::ToRad(std::lerp(-rule.downslopeJitter, rule.downslopeJitter, sample)));
        }
    }
    // オイラー角は Quaternion::FromEuler と同じ YXZ 順で保存し、表面に沿う姿勢を再現する。
    const auto matrix=math::Matrix4::Rotate(rotation);
    const float pitch=std::asin(std::clamp(-matrix.m[1][2],-1.0f,1.0f));
    if(std::abs(std::cos(pitch))<=0.000001f) {
        return {pitch,std::atan2(-matrix.m[2][0],matrix.m[0][0]),0};
    }
    return {pitch,std::atan2(matrix.m[0][2],matrix.m[2][2]),std::atan2(matrix.m[1][0],matrix.m[1][1])};
}

struct PlacementSiteIndex {
    struct Site {
        math::Vector3 position;
        float radius;
    };
    using Cell = std::pair<int64_t, int64_t>;
    struct CellHash {
        std::size_t operator()(const Cell& cell) const
        {
            return static_cast<std::size_t>(Mix(Mix(static_cast<uint64_t>(cell.first)) ^ static_cast<uint64_t>(cell.second)));
        }
    };
    float size=0;
    std::unordered_map<Cell, std::vector<Site>, CellHash> cells; ///< 隣接セルを明示した順序で調べ、各セルの挿入順を保つことで、棄却と予算適用の結果を決定的にする。
    Cell Locate(const math::Vector3& p) const
    { return {static_cast<int64_t>(std::floor(static_cast<double>(p.x)/size)),static_cast<int64_t>(std::floor(static_cast<double>(p.z)/size))}; }
    void Insert(const math::Vector3& position, float radius = 0.0f)
    {
        cells[Locate(position)].push_back({position, radius});
    }
    bool Near(const math::Vector3& p, float distance, bool inclusive = false, uint64_t* remainingTests = nullptr) const
    {
        return CountNear(p, distance, inclusive, 1, remainingTests) != 0;
    }
    int CountNear(const math::Vector3& p, float distance, bool inclusive, int stopAt, uint64_t* remainingTests) const
    {
        if(distance<=0||size<=0||cells.empty()) {
            return 0;
        }
        if(std::abs(static_cast<double>(p.x)/size)>9.0e18||std::abs(static_cast<double>(p.z)/size)>9.0e18) {
            return 0;
        }
        int count = 0;
        const auto [x,z]=Locate(p);
        for(int dx=-1;dx<=1;++dx)for(int dz=-1;dz<=1;++dz){
                const auto found = cells.find({x + dx, z + dz});
                if (found == cells.end()) {
                    continue;
                }
            for(const auto& item:found->second){
                if (remainingTests) {
                    if (*remainingTests == 0) {
                        return count;
                    }
                    --*remainingTests;
                }
                const double a=static_cast<double>(item.position.x)-p.x,b=static_cast<double>(item.position.z)-p.z;
                const double reach = static_cast<double>(distance) + item.radius;
                const double squared=a*a+b*b, limit=reach*reach;
                if ((squared < limit || (inclusive && squared == limit)) && ++count == stopAt) {
                    return count;
                }
            }
        }
        return count;
    }
};

using RuleStages = std::vector<std::vector<const WorldPcgRule*>>;

bool BuildRuleStages(const WorldPcgProfile& profile, RuleStages& stages, std::string& diagnostic)
{
    struct RuleVisit {
        const WorldPcgRule* rule;
        int stage = -1;
        bool visiting = false;
    };
    std::map<std::string_view, RuleVisit> visits;
    std::map<std::string_view, std::vector<RuleVisit*>> canopySources;
    for (const auto& rule : profile.rules) {
        const auto entry = visits.emplace(rule.key, RuleVisit{&rule}).first;
        if (!rule.canopySourceGroup.empty()) {
            canopySources[rule.canopySourceGroup].push_back(&entry->second);
        }
    }
    const auto visit = [&](auto&& self, RuleVisit& entry) -> bool {
        if (entry.stage >= 0) {
            return true;
        }
        if (entry.visiting) {
            return Fail(diagnostic, "Cyclic PCG placement dependency: " + entry.rule->key);
        }
        entry.visiting = true;
        int stage = 0;
        const auto dependOn = [&](RuleVisit& source) {
            if (!self(self, source)) {
                return false;
            }
            stage = (std::max)(stage, source.stage + 1);
            return true;
        };
        if (!entry.rule->neighborRule.empty()) {
            const auto source = visits.find(entry.rule->neighborRule);
            if (source == visits.end()) {
                return Fail(diagnostic, "Unknown PCG neighbor rule: " + entry.rule->neighborRule);
            }
            if (!dependOn(source->second)) {
                return false;
            }
        }
        if (!entry.rule->canopyGroup.empty()) {
            const auto group = canopySources.find(entry.rule->canopyGroup);
            if (group == canopySources.end()) {
                return Fail(diagnostic, "Unknown PCG canopy source group: " + entry.rule->canopyGroup);
            }
            for (auto* source : group->second)
                if (!dependOn(*source)) {
                    return false;
                }
        }
        entry.stage = stage;
        return true;
    };
    for (auto& [key, entry] : visits) {
        (void)key;
        if (!visit(visit, entry)) {
            return false;
        }
        if (static_cast<std::size_t>(entry.stage) >= stages.size()) {
            stages.resize(entry.stage + 1);
        }
        stages[entry.stage].push_back(entry.rule);
    }
    for (auto& stage : stages) {
        std::sort(stage.begin(), stage.end(), [](const auto* left, const auto* right) {
            if (left->competitionPriority != right->competitionPriority) {
                return left->competitionPriority > right->competitionPriority;
            }
            return left->key < right->key;
        });
    }
    return true;
}

float MaterialWeight(const WorldPcgSurfaceSample& sample, std::string_view material, float fallback)
{
    if (material.empty()) {
        return fallback;
    }
    for (const auto& entry : sample.materialWeights)
        if (entry.material == material) {
            return entry.weight;
        }
    return 0.0f;
}

/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/procedural-content-generation-framework-node-reference-in-unreal-engine Epic PCG Node Reference: Curve Remap Density.
float FadeFromEdge(float distance, float width)
{
    if (width == 0.0f) {
        return 1.0f;
    }
    const float t = std::clamp(distance / width, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float WaterDensity(const WorldPcgRule& rule, float distance)
{
    if (rule.waterFade == 0.0f) {
        return 1.0f;
    }
    const float nearWeight = FadeFromEdge(distance - rule.minWaterDistance, rule.waterFade);
    return rule.maxWaterDistance == 1000000.0f ? nearWeight
        : (std::min)(nearWeight, FadeFromEdge(rule.maxWaterDistance - distance, rule.waterFade));
}

float ReliefDensity(const WorldPcgRule& rule, float height, float slope)
{
    if (rule.heightFade == 0.0f && rule.slopeFade == 0.0f) {
        return 1.0f;
    }
    const float heightWeight = FadeFromEdge((std::min)(height - rule.minHeight, rule.maxHeight - height), rule.heightFade);
    const float lowerSlope = rule.minSlope > 0.0f ? FadeFromEdge(slope - rule.minSlope, rule.slopeFade) : 1.0f;
    const float upperSlope = rule.maxSlope < 90.0f ? FadeFromEdge(rule.maxSlope - slope, rule.slopeFade) : 1.0f;
    return heightWeight * (std::min)(lowerSlope, upperSlope);
}

bool Inside(const WorldCellBounds& box,const math::Vector3& p)
{
    return p.x >= box.min.x && p.x <= box.max.x && p.y >= box.min.y && p.y <= box.max.y && p.z >= box.min.z && p.z <= box.max.z;
}

/// @note 除外判定は真偽値だけを返すため、走査の順序に依存せず候補の順位と除外数が決まる。
class PlacementExclusions {
public:
    explicit PlacementExclusions(std::span<const WorldCellBounds> boxes) : m_boxes(boxes)
    {
        if (boxes.size() <= LEAF_SIZE) {
            return;
        }
        m_order.reserve(boxes.size());
        for (uint32_t i = 0; i < static_cast<uint32_t>(boxes.size()); ++i) {
            m_order.push_back(i);
        }
        Build(0, static_cast<uint32_t>(m_order.size()));
    }

    [[nodiscard]] bool Contains(const math::Vector3& point) const
    {
        if (m_nodes.empty()) {
            return std::any_of(m_boxes.begin(), m_boxes.end(), [&](const auto& box) { return Inside(box, point); });
        }
        uint32_t index = 0;
        while (index < m_nodes.size()) {
            const auto& node = m_nodes[index];
            if (!Inside(node.bounds, point)) {
                index = node.next;
                continue;
            }
            for (uint32_t offset = 0; offset < node.count; ++offset)
                if (Inside(m_boxes[m_order[node.first + offset]], point)) {
                    return true;
                }
            ++index;
        }
        return false;
    }

private:
    static constexpr uint32_t LEAF_SIZE = 8;
    struct Node {
        WorldCellBounds bounds;
        uint32_t first = 0, count = 0, next = 0;
    };

    void Build(uint32_t first, uint32_t count)
    {
        const uint32_t index = static_cast<uint32_t>(m_nodes.size());
        auto bounds = m_boxes[m_order[first]];
        for (uint32_t offset = 1; offset < count; ++offset) {
            const auto& box = m_boxes[m_order[first + offset]];
            bounds.min = {(std::min)(bounds.min.x, box.min.x), (std::min)(bounds.min.y, box.min.y),
                (std::min)(bounds.min.z, box.min.z)};
            bounds.max = {(std::max)(bounds.max.x, box.max.x), (std::max)(bounds.max.y, box.max.y),
                (std::max)(bounds.max.z, box.max.z)};
        }
        m_nodes.push_back({bounds, first, count});
        if (count > LEAF_SIZE) {
            const double spanX = static_cast<double>(bounds.max.x) - bounds.min.x;
            const double spanY = static_cast<double>(bounds.max.y) - bounds.min.y;
            const double spanZ = static_cast<double>(bounds.max.z) - bounds.min.z;
            const auto axis = spanY > (std::max)(spanX, spanZ) ? &math::Vector3::y
                : spanX >= spanZ ? &math::Vector3::x : &math::Vector3::z;
            const auto center = [&](uint32_t box) {
                return static_cast<double>(m_boxes[box].min.*axis) + m_boxes[box].max.*axis;
            };
            const uint32_t half = count / 2;
            std::nth_element(m_order.begin() + first, m_order.begin() + first + half, m_order.begin() + first + count,
                [&](uint32_t a, uint32_t b) { return center(a) < center(b); });
            m_nodes[index].count = 0;
            Build(first, half);
            Build(first + half, count - half);
        }
        // 先行順では部分木が連続するため、範囲外の点では次の兄弟へ直接進める。
        m_nodes[index].next = static_cast<uint32_t>(m_nodes.size());
    }

    std::span<const WorldCellBounds> m_boxes;
    std::vector<uint32_t> m_order;
    std::vector<Node> m_nodes;
};

uint64_t ProfileHash(const WorldPcgProfile& profile,const std::vector<const WorldPcgRule*>& rules)
{
    uint64_t hash = HASH_OFFSET;
    Hash(hash, profile.key);
    Hash(hash, profile.name);
    Hash(hash, profile.seed);
    HashVector(hash, profile.grid.origin);
    HashFloat(hash, profile.grid.cellSize);
    HashVector(hash, profile.bounds.min);
    HashVector(hash, profile.bounds.max);
    Hash(hash, profile.maxInstances);
    Hash(hash, profile.maxCandidates);
    if (!profile.pathMaterial.empty()) {
        Hash(hash, "pathMaterial");
        Hash(hash, profile.pathMaterial);
    }
    if (profile.maxPlacementsPerCell) {
        Hash(hash, "maxPlacementsPerCell");
        Hash(hash, profile.maxPlacementsPerCell);
    }
    for (const auto& box : profile.exclusions) {
        HashVector(hash, box.min);
        HashVector(hash, box.max);
    }
    for(const auto* rule:rules){Hash(hash,rule->key);Hash(hash,rule->name);Hash(hash,rule->biome);Hash(hash,rule->prototypeRef);
        for (const auto& [name, member] : RULE_NUMBERS) {
            (void)name;
            HashFloat(hash, rule->*member);
        }
        Hash(hash, rule->alignToSurface ? 1 : 0);
        Hash(hash, rule->includeHlod ? 1 : 0);
        for (const auto& [field, member, initial] : OPTIONAL_RULE_NUMBERS) {
            if (rule->*member != initial) {
                Hash(hash, field);
                HashFloat(hash, rule->*member);
            }
        }
        for (const auto& [field, member] : OPTIONAL_RULE_STRINGS) {
            if (!(rule->*member).empty()) {
                Hash(hash, field);
                Hash(hash, rule->*member);
            }
        }
        for (const auto& [field, member, initial] : OPTIONAL_RULE_COUNTS) {
            if (rule->*member != initial) {
                Hash(hash, field);
                Hash(hash, static_cast<uint64_t>(rule->*member));
            }
        }
        if (rule->scaleCompetitionRadius) {
            Hash(hash, "scaleCompetitionRadius");
        }
        if (rule->useWaterLevel) {
            Hash(hash, "useWaterLevel");
        }
        if (rule->alignDownslope) {
            Hash(hash, "alignDownslope");
        }
        for (const auto& part : rule->parts) {
            Hash(hash, part.meshPath);
            Hash(hash, part.materialPath);
            Hash(hash, part.lod);
        }
        for(float height:rule->lodHeights) {
            HashFloat(hash,height);
        }
    }
    return hash;
}

toml::array VectorData(const math::Vector3& v) { return toml::array{v.x,v.y,v.z}; }
bool ReadVector(const toml::node_view<const toml::node>& view,math::Vector3& value)
{
    const auto* array = view.as_array();
    if (!array || array->size() != 3) {
        return false;
    }
    const auto x=(*array)[0].value<float>(),y=(*array)[1].value<float>(),z=(*array)[2].value<float>();
    if (!x || !y || !z) {
        return false;
    }
    value = {*x, *y, *z};
    return true;
}
bool ReadBounds(const toml::table& table, WorldCellBounds& box)
{
    return ReadVector(table["min"], box.min) && ReadVector(table["max"], box.max);
}
toml::table BoundsData(const WorldCellBounds& box) { return toml::table{{"min",VectorData(box.min)},{"max",VectorData(box.max)}}; }

}

WorldPcgProfile CreateRockNaturePcgProfile(std::string_view rockPrototype, std::string_view pebblePrototype)
{
    WorldPcgProfile profile;
    profile.key = "RockNature";
    profile.name = "Shore, riverbed and cliff rock layers";
    profile.maxPlacementsPerCell = 12000;
    const auto make = [](const char* key, std::string_view source, float spacing, float low, float high) {
        WorldPcgRule rule;
        rule.key = key;
        rule.name = key;
        rule.prototypeRef = source;
        rule.spacing = spacing;
        rule.minScale = low;
        rule.maxScale = high;
        rule.density = 0.85f;
        rule.noiseScale = 18.0f;
        rule.clusterStrength = 0.8f;
        rule.scaleBias = 2.5f;
        rule.alignToSurface = true;
        rule.maxSlope = 42.0f;
        rule.slopeFade = 6.0f;
        rule.embedDepth = low * 0.12f;
        rule.embedJitter = low * 0.15f;
        return rule;
    };
    auto boulders = make("boulders", rockPrototype, 14.0f, 0.7f, 1.8f);
    boulders.density = 0.5f;
    boulders.minSpacing = 7.0f;
    boulders.noiseScale = 48.0f;
    profile.rules.push_back(boulders);

    auto debris = make("boulder_debris", pebblePrototype, 0.9f, 0.06f, 0.4f);
    debris.neighborRule = "boulders";
    debris.minNeighborDistance = 1.5f;
    debris.maxNeighborDistance = 6.0f;
    debris.includeHlod = false;
    profile.rules.push_back(debris);

    auto shore = make("shore_pebbles", pebblePrototype, 0.6f, 0.035f, 0.22f);
    shore.includeHlod = false;
    shore.useWaterLevel = true;
    shore.minWaterOffset = -0.35f;
    shore.maxWaterOffset = 2.2f;
    shore.waterLevelFade = 0.3f;
    shore.maxWaterDistance = 18.0f;
    shore.maxSlope = 30.0f;
    profile.rules.push_back(shore);

    auto bed = make("riverbed_pebbles", pebblePrototype, 0.65f, 0.045f, 0.28f);
    bed.includeHlod = false;
    bed.useWaterLevel = true;
    bed.minWaterOffset = -15.0f;
    bed.maxWaterOffset = -0.25f;
    bed.waterLevelFade = 0.3f;
    profile.rules.push_back(bed);

    auto bedRocks = make("riverbed_rocks", rockPrototype, 4.0f, 0.25f, 0.9f);
    bedRocks.useWaterLevel = true;
    bedRocks.minWaterOffset = -15.0f;
    bedRocks.maxWaterOffset = -0.4f;
    bedRocks.waterLevelFade = 0.5f;
    bedRocks.minSpacing = 2.0f;
    bedRocks.density = 0.6f;
    profile.rules.push_back(bedRocks);

    auto talus = make("cliff_scree", rockPrototype, 1.5f, 0.12f, 1.1f);
    talus.maxCliffDistance = 20.0f;
    talus.cliffFarScale = 0.25f;
    talus.minSlope = 4.0f;
    talus.maxSlope = 55.0f;
    talus.alignDownslope = true;
    talus.downslopeJitter = 35.0f;
    profile.rules.push_back(talus);
    return profile;
}

namespace world_pcg_detail {
namespace {

/// @brief 格子、識別情報、生成する範囲を、セル座標へ変換する前に確認する。
/// @param[in] profile 検証するプロファイル。
/// @param[out] diagnostic 失敗した場合に最初の理由を格納する。
bool ValidateProfileIdentity(const WorldPcgProfile& profile, std::string& diagnostic)
{
    if (!ValidateWorldCellGrid(profile.grid, diagnostic)) {
        return false;
    }
    if (profile.key.empty() || profile.key.size() > 256 || profile.name.size() > 256
        || profile.pathMaterial.size() > 4096 || profile.rules.empty() || profile.rules.size() > 256) {
        return Fail(diagnostic, "PCG requires a key and 1..256 uniquely named rules");
    }
    if (!math::IsFinite(profile.bounds.min) || !math::IsFinite(profile.bounds.max)
        || profile.bounds.min.x >= profile.bounds.max.x || profile.bounds.min.z >= profile.bounds.max.z) {
        return Fail(diagnostic, "PCG requires finite, increasing half-open XZ bounds");
    }
    return true;
}

/// @brief 配置全体の処理量と任意のセル別上限を確認する。
bool ValidateProfileBudgets(const WorldPcgProfile& profile, std::string& diagnostic)
{
    if (profile.maxInstances == 0 || profile.maxInstances > MAX_PCG_PLACEMENTS
        || profile.maxCandidates == 0 || profile.maxCandidates > 10000000 || profile.exclusions.size() > 4096) {
        return Fail(diagnostic, "PCG candidate, instance or exclusion budget is out of range");
    }
    if (profile.maxPlacementsPerCell > MAX_PCG_PLACEMENTS) {
        return Fail(diagnostic, "PCG maxPlacementsPerCell exceeds 1048576");
    }
    return true;
}

/// @brief 保存用格子と、セル別の件数制限を有効にした場合の 128 m 格子で、範囲の端点を照合する。
bool ValidateProfileCellRange(const WorldPcgProfile& profile, std::string& diagnostic)
{
    WorldCellId cell;
    if (!TryLocateWorldCell(profile.grid, profile.bounds.min, cell)
        || !TryLocateWorldCell(profile.grid, profile.bounds.max, cell)) {
        return Fail(diagnostic, "PCG bounds exceed the world cell coordinate range");
    }
    const WorldCellGrid budgetGrid{profile.grid.origin, VEGETATION_BUDGET_CELL_SIZE};
    if (profile.maxPlacementsPerCell && (!TryLocateWorldCell(budgetGrid, profile.bounds.min, cell)
        || !TryLocateWorldCell(budgetGrid, profile.bounds.max, cell))) {
        return Fail(diagnostic, "PCG bounds exceed the 128 m placement cell coordinate range");
    }
    return true;
}

/// @brief プロファイル共通の識別情報、配置範囲、処理予算を確認する。
/// @param[in] profile 配置範囲、セル格子、配置件数の上限を持つプロファイル。
/// @param[out] diagnostic 失敗した場合に最初の理由を格納する。
bool ValidateProfileSettings(const WorldPcgProfile& profile, std::string& diagnostic)
{
    if (!ValidateProfileIdentity(profile, diagnostic) || !ValidateProfileBudgets(profile, diagnostic)
        || !ValidateProfileCellRange(profile, diagnostic)) {
        return false;
    }
    // 除外ボックスは境界を含むため、各軸で下限と上限の一致も受け入れる。
    for (const auto& box : profile.exclusions) {
        if (!math::IsFinite(box.min) || !math::IsFinite(box.max)) {
            return Fail(diagnostic, "PCG exclusion bounds are invalid");
        }
        if (box.min.x > box.max.x || box.min.y > box.max.y || box.min.z > box.max.z) {
            return Fail(diagnostic, "PCG exclusion bounds are invalid");
        }
    }
    return true;
}

/// @brief 候補を作る間隔・密度、基本の地表条件、採用後の姿勢設定を検証する。
/// @param[in] rule 散布ルールの基本設定。
/// @param[out] diagnostic 失敗した場合にルールのキーを含む理由を格納する。
bool ValidatePlacementRule(const WorldPcgRule& rule, std::string& diagnostic)
{
    const auto invalidPlacementRange = [&] {
        return Fail(diagnostic, "PCG rule range is invalid: " + rule.key);
    };
    // 候補の間隔と密度分布を確認する。
    if (!Range(rule.spacing, 0.25f, 100000.0f) || !Range(rule.density, 0, 1)
        || !Range(rule.noiseScale, 0.25f, 1000000.0f) || !Range(rule.clusterStrength, 0, 1)) {
        return invalidPlacementRange();
    }

    // 候補を選ぶ高さ・傾斜・水辺距離は、上限を下限以上に設定する。
    if (!Range(rule.minHeight, -10000000.0f, 10000000.0f) || !Range(rule.maxHeight, rule.minHeight, 10000000.0f)
        || !Range(rule.minSlope, 0, 90) || !Range(rule.maxSlope, rule.minSlope, 90)
        || !Range(rule.minWaterDistance, 0, 1000000) || !Range(rule.maxWaterDistance, rule.minWaterDistance, 1000000)) {
        return invalidPlacementRange();
    }

    // 採用した候補の姿勢、地面への埋め込み量、既存配置を守る間隔を確認する。
    if (!Range(rule.minScale, 0.001f, 1000) || !Range(rule.maxScale, rule.minScale, 1000)
        || !Range(rule.minYaw, -360, 360) || !Range(rule.maxYaw, rule.minYaw, 360)) {
        return invalidPlacementRange();
    }
    if (!Range(rule.embedDepth, 0, 1000) || !Range(rule.protectedDistance, 0, 100000)
        || !Range(rule.scaleBias, 0.1f, 8.0f) || !Range(rule.embedJitter, 0.0f, 1000.0f - rule.embedDepth)) {
        return invalidPlacementRange();
    }
    if (!Range(rule.waterLevelFade, 0.0f, 1000.0f) || (rule.waterLevelFade > 0 && !rule.useWaterLevel)
        || !Range(rule.downslopeJitter, 0.0f, 180.0f)) {
        return invalidPlacementRange();
    }
    return true;
}

/// @brief マテリアル選別と候補間の競合設定の有効性を調べる。
/// @param[in] rule 配置時の倍率範囲を検証済みのルール。
bool ValidMaterialCompetition(const WorldPcgRule& rule)
{
    // マテリアルによる選別を確認し、競合の優先度と半径がグループの指定に合うか調べる。
    if (rule.includeMaterial.size() > 4096 || rule.excludeMaterial.size() > 4096 || rule.competitionGroup.size() > 256) {
        return false;
    }
    if (!Range(rule.minMaterialWeight, 0.0001f, 1.0f) || !Range(rule.excludeMaterialWeight, 0.0001f, 1.0f)) {
        return false;
    }
    if (!Range(rule.competitionPriority, -1000.0f, 1000.0f)) {
        return false;
    }
    if (rule.competitionGroup.empty()) {
        if (rule.competitionRadius != 0.0f || rule.competitionPriority != 0.0f || rule.scaleCompetitionRadius) {
            return false;
        }
    } else if (!Range(rule.competitionRadius, 0.25f, 1000.0f) || CompetitionRadius(rule, rule.maxScale) > 1000.0f) {
        return false;
    }
    return true;
}

/// @brief 樹冠を参照するグループと、検索半径・個数の指定が対応するかを調べる。
/// @param[in] rule 樹冠の設定を含む散布ルール。
bool ValidCanopyRule(const WorldPcgRule& rule)
{
    // グループの名前と個数の範囲を確認する。樹冠を使う場合は半径と個数の下限または上限が必要。
    const bool hasCanopyCount = rule.minCanopyCount != 0 || rule.maxCanopyCount != -1;
    if (rule.canopySourceGroup.size() > 256 || rule.canopyGroup.size() > 256) {
        return false;
    }
    if (rule.minCanopyCount < 0 || rule.minCanopyCount > MAX_CANOPY_COUNT
        || rule.maxCanopyCount < -1 || rule.maxCanopyCount > MAX_CANOPY_COUNT
        || (rule.maxCanopyCount >= 0 && rule.maxCanopyCount < rule.minCanopyCount)) {
        return false;
    }
    if (rule.canopyGroup.empty()) {
        if (rule.canopyRadius != 0.0f || hasCanopyCount) {
            return false;
        }
    } else if (!Range(rule.canopyRadius, 0.25f, 1000.0f) || !hasCanopyCount) {
        return false;
    }
    return true;
}

/// @brief パッチ、近傍、マテリアル、樹冠で植生を絞り込む設定を検証する。
/// @param[in] rule 基本の配置条件を検証済みの散布ルール。
/// @param[out] diagnostic 失敗した場合に最初の理由を格納する。
bool ValidateVegetationRule(const WorldPcgRule& rule, std::string& diagnostic)
{
    // パッチ選別の範囲と間隔を確認してから、別ルールを参照する近傍距離を調べる。
    const auto invalidVegetationRange = [&] {
        return Fail(diagnostic, "PCG vegetation rule range is invalid: " + rule.key);
    };
    const auto distanceValid = [](float value) { return value == 0.0f || Range(value, 0.25f, 1000.0f); };
    if (rule.patchGroup.size() > 256 || rule.neighborRule.size() > 256) {
        return invalidVegetationRange();
    }
    if (!Range(rule.minPatch, 0.0f, 1.0f) || !Range(rule.maxPatch, rule.minPatch, 1.0f)
        || rule.minPatch == rule.maxPatch || !distanceValid(rule.minSpacing) || !Range(rule.waterFade, 0.0f, 1000.0f)) {
        return invalidVegetationRange();
    }
    if (!distanceValid(rule.minNeighborDistance) || !distanceValid(rule.maxNeighborDistance)
        || (rule.maxNeighborDistance != 0.0f && rule.maxNeighborDistance < rule.minNeighborDistance)
        || (rule.neighborRule.empty() != (rule.minNeighborDistance == 0.0f && rule.maxNeighborDistance == 0.0f))) {
        return invalidVegetationRange();
    }

    if (!ValidMaterialCompetition(rule)) {
        return Fail(diagnostic, "PCG material or competition rule is invalid: " + rule.key);
    }
    if (!ValidCanopyRule(rule)) {
        return Fail(diagnostic, "PCG canopy rule is invalid: " + rule.key);
    }
    return true;
}

/// @brief 地形の密度・方位と水面、起伏、崖、道の選別範囲を検証する。
/// @param[in] profile 道の判定に使うマテリアルを含むプロファイル。
/// @param[in] rule 検証する散布ルール。
/// @param[out] diagnostic 失敗した場合に最初の理由を格納する。
bool ValidateTerrainRule(const WorldPcgProfile& profile, const WorldPcgRule& rule, std::string& diagnostic)
{
    // 高さと傾斜による密度フェードと、斜面の方位を許容する角度を確認する。
    if (!Range(rule.heightFade, 0.0f, 100000.0f) || !Range(rule.slopeFade, 0.0f, 90.0f)
        || !Range(rule.aspectHeading, 0.0f, 360.0f) || !Range(rule.aspectHalfAngle, 0.1f, 180.0f)
        || !Range(rule.aspectMinSlope, 0.0f, 90.0f) || !Range(rule.aspectFade, 0.0f, rule.aspectHalfAngle)) {
        return Fail(diagnostic, "PCG terrain density or aspect rule is invalid: " + rule.key);
    }
    const auto invalidSurfaceBand = [&] {
        return Fail(diagnostic, "PCG water level, relief, cliff, or path band is invalid: " + rule.key);
    };
    // 水面からの高さと近距離・遠距離の起伏を確認する。
    if (!Range(rule.minWaterOffset, -1000000.0f, 1000000.0f) || !Range(rule.maxWaterOffset, rule.minWaterOffset, 1000000.0f)
        || !Range(rule.minNearRelief, -1000000.0f, 1000000.0f) || !Range(rule.maxNearRelief, rule.minNearRelief, 1000000.0f)
        || !Range(rule.minFarRelief, -1000000.0f, 1000000.0f) || !Range(rule.maxFarRelief, rule.minFarRelief, 1000000.0f)) {
        return invalidSurfaceBand();
    }
    if (!Range(rule.maxCliffDistance, 0.0f, 256.0f) || !Range(rule.cliffFarScale, 0.01f, 1.0f)) {
        return invalidSurfaceBand();
    }

    // 道との距離を使うルールには対象マテリアルが必要。上限なしでも探索する帯は 10 km に収める。
    constexpr float MAX_PATH_BAND_DISTANCE = 10000.0f;
    constexpr float UNBOUNDED_PATH_DISTANCE = 1000000.0f;
    if (!Range(rule.minPathDistance, 0.0f, MAX_PATH_BAND_DISTANCE) || !Range(rule.pathFade, 0.0f, MAX_PATH_BAND_DISTANCE)) {
        return invalidSurfaceBand();
    }
    if (!Range(rule.maxPathDistance, rule.minPathDistance, MAX_PATH_BAND_DISTANCE)
        && rule.maxPathDistance != UNBOUNDED_PATH_DISTANCE) {
        return invalidSurfaceBand();
    }
    if (rule.UsesPathBand() && profile.pathMaterial.empty()) {
        return invalidSurfaceBand();
    }
    if (rule.maxPathDistance == UNBOUNDED_PATH_DISTANCE && rule.minPathDistance + rule.pathFade > MAX_PATH_BAND_DISTANCE) {
        return invalidSurfaceBand();
    }
    return true;
}

/// @brief プロトタイプ参照またはメッシュ構成と、対応する表示切り替えの境界を検証する。
/// @param[in] rule 参照、メッシュ部品、LOD を持つ散布ルール。
/// @param[out] diagnostic 失敗した場合に最初の理由を格納する。
bool ValidateMeshLods(const WorldPcgRule& rule, std::string& diagnostic)
{
    constexpr size_t MAX_MESH_PARTS = 64;
    constexpr size_t MAX_LOD_LEVELS = 4;
    const bool missingMeshSource = rule.parts.empty() && rule.prototypeRef.empty();
    if (missingMeshSource || rule.parts.size() > MAX_MESH_PARTS
        || rule.lodHeights.empty() || rule.lodHeights.size() > MAX_LOD_LEVELS) {
        return Fail(diagnostic, "PCG mesh/LOD definition is invalid: " + rule.key);
    }

    // 画面上の高さの比率は [0, 1] で、近い段から遠い段への切り替え順に並べる。
    float previousHeight = 2.0f;
    for (float height : rule.lodHeights) {
        if (!Range(height, 0, 1) || height >= previousHeight) {
            return Fail(diagnostic, "PCG LOD heights must strictly descend");
        }
        previousHeight = height;
    }

    // 部品の参照を検証し、部品が割り当てられた LOD を記録する。
    std::array<bool, MAX_LOD_LEVELS> levelsWithParts{};
    for (const auto& part : rule.parts) {
        if (part.meshPath.empty() || part.materialPath.empty()
            || part.meshPath.size() > 4096 || part.materialPath.size() > 4096 || part.lod >= rule.lodHeights.size()) {
            return Fail(diagnostic, "PCG mesh parts require valid material and LOD references");
        }
        levelsWithParts[part.lod] = true;
    }

    // プロトタイプ参照だけのルールは、部品を展開する前でも保存できる。
    if (rule.parts.empty()) {
        return true;
    }

    // メッシュを直接指定したルールには、すべての LOD に描画する部品が必要。
    for (size_t level = 0; level < rule.lodHeights.size(); ++level) {
        if (!levelsWithParts[level]) {
            return Fail(diagnostic, "Every PCG LOD requires a mesh part");
        }
    }
    return true;
}

/// @brief 候補とノイズの格子を 32 ビット整数で扱えるか確認する。
/// @param[in] profile 検証済みのワールド空間の配置範囲を持つプロファイル。
/// @param[in] rule 間隔、埋め込み、ノイズの尺度を検証済みのルール。
/// @param[out] diagnostic 失敗した場合に最初の理由を格納する。
bool ValidateRuleCoordinates(const WorldPcgProfile& profile, const WorldPcgRule& rule, std::string& diagnostic)
{
    // 候補の格子は生成と同じ範囲計算を使い、埋め込み変位を含めて調べる。
    int32_t firstX;
    int32_t endX;
    int32_t firstZ;
    int32_t endZ;
    if (!LatticeRange(profile, rule, firstX, endX, firstZ, endZ)) {
        return Fail(diagnostic, "PCG bounds exceed the global lattice coordinate range");
    }

    // 値ノイズが隣接点も参照できるよう、最大の格子座標に余裕を残す。
    const double noiseBound = std::max({
        std::abs(static_cast<double>(profile.bounds.min.x)),
        std::abs(static_cast<double>(profile.bounds.max.x)),
        std::abs(static_cast<double>(profile.bounds.min.z)),
        std::abs(static_cast<double>(profile.bounds.max.z)),
    }) / rule.noiseScale;
    if (noiseBound > static_cast<double>(INT32_MAX) - 2) {
        return Fail(diagnostic, "PCG noise coordinates exceed the supported range");
    }
    return true;
}

} // namespace
} // namespace world_pcg_detail

bool ValidateWorldPcgProfile(const WorldPcgProfile& profile, std::string& diagnostic)
{
    using namespace world_pcg_detail;
    if (!ValidateProfileSettings(profile, diagnostic)) {
        return false;
    }

    // ルールを保存順に確認する。同じキーが現れたら、そのルールの設定を検証する前に拒否する。
    std::unordered_set<std::string> keys;
    for (const auto& rule : profile.rules) {
        if (rule.key.empty() || rule.key.size() > 256 || rule.name.size() > 256
            || rule.biome.size() > 256 || rule.prototypeRef.size() > 4096) {
            return Fail(diagnostic, "PCG rule keys must be nonempty and unique");
        }
        if (!keys.insert(rule.key).second) {
            return Fail(diagnostic, "PCG rule keys must be nonempty and unique");
        }

        if (!ValidatePlacementRule(rule, diagnostic)) {
            return false;
        }
        if (!ValidateVegetationRule(rule, diagnostic)) {
            return false;
        }
        if (!ValidateTerrainRule(profile, rule, diagnostic)) {
            return false;
        }
        if (!ValidateMeshLods(rule, diagnostic)) {
            return false;
        }
        if (!ValidateRuleCoordinates(profile, rule, diagnostic)) {
            return false;
        }
    }

    // 全ルールのキーと設定が有効になってから、近傍・樹冠の参照関係と生成順を確認する。
    RuleStages stages;
    if (!BuildRuleStages(profile, stages, diagnostic)) {
        return false;
    }
    diagnostic.clear();
    return true;
}

namespace world_pcg_detail {
namespace {

/// @brief 棄却した地点 1 つ。順位の小さいものを診断用に残す。
struct RejectedSite {
    uint64_t rank; ///< 乱数から決めた順位。小さいほど優先して残す。
    math::Vector3 position; ///< 棄却した地点の位置。
    std::string_view ruleKey; ///< 棄却した規則のキー。
    std::string_view reason; ///< 棄却理由の固定キー。
};

/// @brief 棄却サンプルを順位の小さい順に比べる。
bool RejectedRankLess(const RejectedSite& left, const RejectedSite& right)
{
    return left.rank < right.rank;
}

/// @brief 棄却数を数え、順位の小さい棄却地点を上限件数まで保持する。
class RejectionLog {
public:
    /// @brief 保持する棄却サンプルの上限を決め、領域を確保する。
    /// @param[in] limit 保持する最大件数。0 なら件数だけを数える。
    void Reset(std::size_t limit)
    {
        m_limit = limit;
        m_sites.reserve(limit);
    }

    /// @brief 棄却を 1 件数え、上限内なら順位つきで地点を記録する。
    /// @param[in,out] count 棄却理由ごとの件数。
    /// @param[in] reason 棄却理由の固定キー。
    /// @param[in] rule 棄却した規則。
    /// @param[in] candidate 候補の乱数キー。
    /// @param[in] position 候補の位置。
    void Record(uint64_t& count, std::string_view reason, const WorldPcgRule& rule,
        uint64_t candidate, const math::Vector3& position)
    {
        ++count;
        if (m_limit == 0) {
            return;
        }
        constexpr uint64_t REJECTION_STREAM = 0x9c87db62a4e59531ull;
        const RejectedSite site{Mix(candidate ^ REJECTION_STREAM), position, rule.key, reason};
        if (m_sites.size() == m_limit) {
            if (!RejectedRankLess(site, m_sites.front())) {
                return;
            }
            std::pop_heap(m_sites.begin(), m_sites.end(), RejectedRankLess);
            m_sites.back() = site;
        } else {
            m_sites.push_back(site);
        }
        std::push_heap(m_sites.begin(), m_sites.end(), RejectedRankLess);
    }

    /// @brief 記録した棄却サンプルを順位順に並べて取り出す。
    [[nodiscard]] std::vector<WorldPcgRejectedSample> TakeSamples()
    {
        std::sort_heap(m_sites.begin(), m_sites.end(), RejectedRankLess);
        std::vector<WorldPcgRejectedSample> samples;
        samples.reserve(m_sites.size());
        for (const auto& site : m_sites) {
            samples.push_back({site.position, std::string(site.ruleKey), site.reason});
        }
        return samples;
    }

private:
    std::size_t m_limit = 0; ///< 保持する棄却サンプルの上限。
    std::vector<RejectedSite> m_sites; ///< 順位を比べるヒープとして保つ棄却サンプル。
};

/// @brief 生成の入口で、プロファイルと入力が生成できる形か確認する。
/// @param[in] profile 生成するプロファイル。
/// @param[in] sample 地表の標本化関数。
/// @param[in] protectedPositions 保護する既存配置の位置。
/// @param[out] diagnostic 失敗した場合に最初の理由を格納する。
bool ValidateGenerationInputs(const WorldPcgProfile& profile, const WorldPcgSampler& sample,
    std::span<const math::Vector3> protectedPositions, std::string& diagnostic)
{
    if (!ValidateWorldPcgProfile(profile, diagnostic)) {
        return false;
    }
    if (!sample) {
        return Fail(diagnostic, "PCG requires a surface sampler");
    }
    for (const auto& rule : profile.rules) {
        if (rule.parts.empty()) {
            return Fail(diagnostic, "Resolve PCG prototype definitions before generation");
        }
    }
    if (protectedPositions.size() > 1048576) {
        return Fail(diagnostic, "PCG protected-placement budget exceeded");
    }
    return true;
}

/// @brief 地表の標本が、候補として使える有限で妥当な値かを調べる。
bool IsUsableSurface(const WorldPcgSurfaceSample& surface)
{
    const float normalLengthSq = surface.normal.LengthSq();
    return math::IsFinite(surface.position) && math::IsFinite(surface.normal) && std::isfinite(normalLengthSq)
        && normalLengthSq >= 0.000001f && Range(surface.biomeDensity, 0, 1) && Range(surface.waterDistance, 0, 1000000);
}

/// @brief 格子点と乱数キーを持つ候補 1 つ分の、判定の途中経過。
struct SiteState {
    const WorldPcgRule* rule = nullptr; ///< 判定中の規則。
    int32_t ix = 0; ///< 格子の X 番号。
    int32_t iz = 0; ///< 格子の Z 番号。
    uint64_t candidate = 0; ///< 候補の乱数キー。
    float x = 0.0f; ///< 乱数でずらした候補の X。
    float z = 0.0f; ///< 乱数でずらした候補の Z。
    WorldPcgSurfaceSample surface; ///< 取得した地表の標本。
    math::Vector3 normal; ///< 正規化した地表の法線。
    math::Vector3 position; ///< 地表上の候補位置。
    math::Vector3 authoredPosition; ///< 埋め込み量を引いた、保存される位置。
    float slope = 0.0f; ///< 傾斜 [度]。
    float aspectWeight = 1.0f; ///< 斜面の向きによる密度の重み。
    float material = 1.0f; ///< 素材の重み。
    float habitatWeight = 1.0f; ///< 水位・崖・道による密度の重み。
    float sizeMultiplier = 1.0f; ///< 崖までの距離によるサイズ倍率。
};

/// @brief 判定の 1 段階の結果。
enum class SiteStep {
    Pass, ///< 次の段階へ進む。
    Skip, ///< この候補を捨てて次の格子点へ進む。
    Failed, ///< 予算超過などで生成全体を失敗させる。
};

/// @brief 規則 1 つの生成中に変わらない値と、規則ごとの距離判定の索引。
struct RuleScan {
    const WorldPcgRule* rule = nullptr; ///< 生成する規則。
    uint64_t ruleSeed = 0; ///< 規則ごとの乱数の種。
    uint64_t patchSeed = 0; ///< パッチのノイズに使う種。
    bool filterPatch = false; ///< パッチで絞るか。
    bool filterAspect = false; ///< 斜面の向きで絞るか。
    bool needsHabitat = false; ///< 水位・起伏・崖・道の標本が要るか。
    float aspectX = 0.0f; ///< 許容する向きの X 成分。
    float aspectZ = 0.0f; ///< 許容する向きの Z 成分。
    PlacementSiteIndex* neighbor = nullptr; ///< 近傍の参照元の索引。無ければ null。
    PlacementSiteIndex* competitors = nullptr; ///< 競合グループの索引。無ければ null。
    PlacementSiteIndex* canopyGroup = nullptr; ///< 樹冠グループの索引。無ければ null。
    int canopyStopAt = 0; ///< 樹冠の数え上げを打ち切る個数。
    PlacementSiteIndex spacing; ///< 同じ規則内の最小間隔の索引。
    std::size_t spacingReservations = 0; ///< 最小間隔の索引へ登録した数。
};

/// @brief 出力するセルと規則ごとの配置と、使用済みの安定 ID。
struct OutputGroup {
    WorldPcgCellGroup data; ///< 出力する配置。
    std::unordered_set<uint32_t> ids; ///< 使用済みの安定 ID。
};

using SiteIndexMap = std::map<std::string_view, PlacementSiteIndex>;

/// @brief 索引の表から名前で索引を探す。無ければ null。
PlacementSiteIndex* FindIndex(SiteIndexMap& indexes, std::string_view name)
{
    const auto found = indexes.find(name);
    return found == indexes.end() ? nullptr : &found->second;
}

/// @brief 規則をキー順に並べた一覧から、近傍・競合・樹冠の索引の格子幅を決める。
/// @param[in] rules キー順の規則。
/// @param[out] neighborSources 近傍の参照元の索引。
/// @param[out] competition 競合グループの索引。
/// @param[out] canopy 樹冠グループの索引。
void SizeGroupIndexes(const std::vector<const WorldPcgRule*>& rules, SiteIndexMap& neighborSources,
    SiteIndexMap& competition, SiteIndexMap& canopy)
{
    for (const auto* rule : rules) {
        if (!rule->competitionGroup.empty()) {
            auto& index = competition[rule->competitionGroup];
            index.size = (std::max)(index.size, 2.0f * CompetitionRadius(*rule, rule->maxScale));
        }
        if (!rule->canopyGroup.empty()) {
            auto& index = canopy[rule->canopyGroup];
            index.size = (std::max)(index.size, rule->canopyRadius);
        }
        if (rule->neighborRule.empty()) {
            continue;
        }
        auto& index = neighborSources[rule->neighborRule];
        index.size = (std::max)({index.size, rule->minNeighborDistance, rule->maxNeighborDistance});
    }
}

/// @brief 規則の種類ごとの棄却数を、指紋へ混ぜる順に並べた表。
struct NamedRejectCount {
    std::string_view name; ///< 指紋へ混ぜる名前。
    uint64_t WorldPcgStats::* member; ///< 件数を持つ統計のメンバー。
};

/// @brief 配置を指紋へ混ぜる。セルと規則の順に、安定 ID と変換を混ぜる。
void HashGroups(uint64_t& fingerprint, const std::vector<WorldPcgCellGroup>& groups)
{
    for (const auto& group : groups) {
        Hash(fingerprint, static_cast<uint32_t>(group.cell.x));
        Hash(fingerprint, static_cast<uint32_t>(group.cell.z));
        Hash(fingerprint, group.ruleKey);
        for (size_t i = 0; i < group.placements.size(); ++i) {
            const auto& placement = group.placements[i];
            Hash(fingerprint, group.candidateKeys[i]);
            Hash(fingerprint, placement.id);
            HashVector(fingerprint, placement.position);
            HashVector(fingerprint, placement.eulerRadians);
            HashVector(fingerprint, placement.scale);
        }
    }
}

/// @brief 棄却数などの統計を指紋へ混ぜる。0 の任意項目は混ぜず、既存の指紋を保つ。
/// @param[in,out] fingerprint 混ぜ込む指紋。
/// @param[in] stats 生成の統計。
/// @param[in] hasCellBudget セル別の上限を使ったか。
void HashStats(uint64_t& fingerprint, const WorldPcgStats& stats, bool hasCellBudget)
{
    constexpr std::array<uint64_t WorldPcgStats::*, 9> ALWAYS_HASHED{
        &WorldPcgStats::candidates, &WorldPcgStats::noSurface, &WorldPcgStats::biomeRejected,
        &WorldPcgStats::densityRejected, &WorldPcgStats::heightRejected, &WorldPcgStats::slopeRejected,
        &WorldPcgStats::waterRejected, &WorldPcgStats::exclusionRejected, &WorldPcgStats::protectedRejected};
    for (const auto member : ALWAYS_HASHED) {
        Hash(fingerprint, stats.*member);
    }
    if (hasCellBudget) {
        Hash(fingerprint, stats.cellBudgetRejected);
    }
    constexpr std::array<NamedRejectCount, 11> HASHED_WHEN_NONZERO{{
        {"patchRejected", &WorldPcgStats::patchRejected}, {"neighborRejected", &WorldPcgStats::neighborRejected},
        {"spacingRejected", &WorldPcgStats::spacingRejected}, {"materialRejected", &WorldPcgStats::materialRejected},
        {"competitionRejected", &WorldPcgStats::competitionRejected}, {"aspectRejected", &WorldPcgStats::aspectRejected},
        {"canopyRejected", &WorldPcgStats::canopyRejected}, {"waterLevelRejected", &WorldPcgStats::waterLevelRejected},
        {"reliefRejected", &WorldPcgStats::reliefRejected}, {"cliffRejected", &WorldPcgStats::cliffRejected},
        {"pathRejected", &WorldPcgStats::pathRejected}}};
    for (const auto& entry : HASHED_WHEN_NONZERO) {
        const uint64_t count = stats.*entry.member;
        if (count) {
            Hash(fingerprint, entry.name);
            Hash(fingerprint, count);
        }
    }
}

/// @brief 1 つのプロファイルから配置を生成する。規則を段階順に処理し、結果を原子的に確定する。
class PcgGenerator {
public:
    /// @brief 生成に使う入力と診断の出力先を束ねる。
    /// @param[in] profile 検証済みのプロファイル。
    /// @param[in] sample 地表の標本化関数。
    /// @param[in] sampleHabitat 水位・起伏・崖・道の標本化関数。空でもよい。
    /// @param[out] diagnostic 失敗した場合に理由を格納する。
    PcgGenerator(const WorldPcgProfile& profile, const WorldPcgSampler& sample,
        const WorldPcgHabitatSampler& sampleHabitat, std::string& diagnostic)
        : m_profile(profile), m_sample(sample), m_habitat(sampleHabitat), m_diagnostic(diagnostic),
          m_exclusions(profile.exclusions), m_budgetGrid{profile.grid.origin, VEGETATION_BUDGET_CELL_SIZE}
    {
    }

    /// @brief 配置を生成して結果を確定する。失敗したときは出力を変えない。
    /// @param[in] protectedPositions 保護する既存配置の位置。
    /// @param[out] diagnostics 棄却サンプルの出力先。不要なら null。
    /// @param[out] out 成功した場合の結果。
    bool Run(std::span<const math::Vector3> protectedPositions, WorldPcgDiagnostics* diagnostics, WorldPcgResult& out)
    {
        if (!Prepare(protectedPositions)) {
            return false;
        }
        const std::size_t sampleLimit = diagnostics ? diagnostics->maxSamples : 0;
        if (sampleLimit > MAX_WORLD_PCG_DEBUG_SAMPLES) {
            return Fail(m_diagnostic, "PCG rejection sample limit exceeded");
        }
        m_log.Reset(sampleLimit);
        if (!GenerateAllStages()) {
            return false;
        }
        Finalize(diagnostics);
        out = std::move(m_staged);
        m_diagnostic.clear();
        return true;
    }

private:
    /// @brief 規則の並べ替え、段階の決定、索引の用意、保護位置の登録、候補数の見積もりを行う。
    bool Prepare(std::span<const math::Vector3> protectedPositions)
    {
        for (const auto& rule : m_profile.rules) {
            m_rules.push_back(&rule);
            m_protected.size = std::max(m_protected.size, rule.protectedDistance);
        }
        std::sort(m_rules.begin(), m_rules.end(), [](const auto* a, const auto* b) { return a->key < b->key; });
        if (!BuildRuleStages(m_profile, m_stages, m_diagnostic)) {
            return false;
        }
        SizeGroupIndexes(m_rules, m_neighborSources, m_competition, m_canopy);
        return RegisterProtected(protectedPositions) && CheckCandidateBudget();
    }

    /// @brief 保護位置が有限で索引の範囲に収まることを確かめ、距離判定の索引へ登録する。
    bool RegisterProtected(std::span<const math::Vector3> protectedPositions)
    {
        for (const auto& position : protectedPositions) {
            if (!math::IsFinite(position)) {
                return Fail(m_diagnostic, "PCG protected positions must be finite");
            }
            if (m_protected.size <= 0) {
                continue;
            }
            const auto x = static_cast<double>(position.x) / m_protected.size;
            const auto z = static_cast<double>(position.z) / m_protected.size;
            if (std::abs(x) > 9.0e18 || std::abs(z) > 9.0e18) {
                return Fail(m_diagnostic, "PCG protected-position index exceeds its range");
            }
            m_protected.Insert(position);
        }
        return true;
    }

    /// @brief 格子点の総数を見積もり、上限を超える入力を標本化の前に拒否する。
    bool CheckCandidateBudget() const
    {
        uint64_t estimated = 0;
        for (const auto* rule : m_rules) {
            int32_t x0, x1, z0, z1;
            (void)LatticeRange(m_profile, *rule, x0, x1, z0, z1);
            const auto nx = static_cast<uint64_t>(static_cast<int64_t>(x1) - x0);
            const auto nz = static_cast<uint64_t>(static_cast<int64_t>(z1) - z0);
            if (nz && nx > (m_profile.maxCandidates - estimated) / nz) {
                return Fail(m_diagnostic, "PCG candidate budget exceeded before sampling");
            }
            estimated += nx * nz;
        }
        return true;
    }

    /// @brief 段階ごとに規則を生成し、セルの上限を適用した配置を順位順に出力へ追加する。
    bool GenerateAllStages()
    {
        for (const auto& stage : m_stages) {
            for (const auto* rule : stage) {
                if (!GenerateRule(rule)) {
                    return false;
                }
            }
            if (!EmitRetainedCells()) {
                return false;
            }
        }
        return true;
    }

    /// @brief 段階の終わりに、セルごとに保持した配置を順位順に出力へ移す。
    bool EmitRetainedCells()
    {
        for (auto& [cell, ranked] : m_placementCells) {
            if (m_stages.size() > 1) {
                m_usedCellSlots[cell] += ranked.size();
            }
            // 後段で上限適用後に残った元の植生を確認できるように、順位順で出力する。
            std::sort_heap(ranked.begin(), ranked.end(), PlacementRankLess);
            for (const auto& placement : ranked) {
                if (!Emit(placement.candidate)) {
                    return false;
                }
            }
        }
        m_placementCells.clear();
        return true;
    }

    /// @brief 採用した候補を、セルと規則のグループへ追加する。
    bool Emit(const PlacementCandidate& candidate)
    {
        if (m_staged.stats.accepted >= m_profile.maxInstances) {
            return Fail(m_diagnostic, "PCG instance budget exceeded; no partial result was published");
        }
        WorldCellId cell;
        const auto& rule = *candidate.rule;
        const auto position = candidate.groundPosition - candidate.normal * Embedding(rule, candidate.key);
        if (!TryLocateWorldCell(m_profile.grid, position, cell)) {
            return Fail(m_diagnostic, "PCG candidate has no valid world cell");
        }
        auto& output = GroupFor(cell, rule);
        // 密なセルで誕生日衝突を避けるため座標値のビットを使う。折り返しと、離れた点が 0 に対応する場合は拒否する。
        const uint32_t packed = (static_cast<uint32_t>(candidate.lattice.x) & 0xffffu)
            | ((static_cast<uint32_t>(candidate.lattice.z) & 0x7fffu) << 16);
        const uint32_t id = packed == 0 ? 0x40008000u : packed;
        if (!output.ids.insert(id).second) {
            return Fail(m_diagnostic, "PCG stable ID range collided; reduce the owning cell size");
        }
        renderer::InstancePlacement placement;
        placement.id = id;
        placement.position = position - WorldCellOrigin(m_profile.grid, cell);
        placement.eulerRadians = Rotation(rule, candidate.key, candidate.normal);
        const float scale = PlacementScale(rule, candidate.key) * candidate.sizeMultiplier;
        placement.scale = {scale, scale, scale};
        if (!math::IsFinite(placement.position) || !math::IsFinite(placement.eulerRadians)) {
            return Fail(m_diagnostic, "PCG generated a nonfinite transform");
        }
        output.data.placements.push_back(placement);
        output.data.candidateKeys.push_back(candidate.key);
        if (auto* source = FindIndex(m_neighborSources, rule.key)) {
            source->Insert(candidate.groundPosition);
        }
        if (auto* source = FindIndex(m_canopy, rule.canopySourceGroup)) {
            source->Insert(candidate.groundPosition);
        }
        ++m_staged.stats.accepted;
        return true;
    }

    /// @brief セルと規則に対応する出力グループを返す。初めてなら規則の定義を写す。
    OutputGroup& GroupFor(const WorldCellId& cell, const WorldPcgRule& rule)
    {
        auto& output = m_groups[{cell, rule.key}];
        auto& group = output.data;
        if (group.ruleKey.empty()) {
            group.cell = cell;
            group.ruleKey = rule.key;
            group.prototypeRef = rule.prototypeRef;
            group.includeHlod = rule.includeHlod;
            group.parts = rule.parts;
            group.lodHeights = rule.lodHeights;
        }
        return output;
    }

    /// @brief 規則の乱数の種、フラグ、参照する索引を用意する。
    RuleScan MakeRuleScan(const WorldPcgRule* rule)
    {
        RuleScan scan;
        scan.rule = rule;
        scan.ruleSeed = HASH_OFFSET;
        Hash(scan.ruleSeed, m_profile.key);
        Hash(scan.ruleSeed, rule->key);
        Hash(scan.ruleSeed, m_profile.seed);
        HashFloat(scan.ruleSeed, rule->spacing);
        scan.patchSeed = scan.ruleSeed;
        if (!rule->patchGroup.empty()) {
            scan.patchSeed = HASH_OFFSET;
            Hash(scan.patchSeed, m_profile.key);
            Hash(scan.patchSeed, m_profile.seed);
            Hash(scan.patchSeed, rule->patchGroup);
        }
        scan.filterPatch = rule->minPatch > 0.0f || rule->maxPatch < 1.0f;
        scan.filterAspect = rule->aspectHalfAngle < 180.0f;
        scan.needsHabitat = rule->useWaterLevel || rule->UsesNearRelief() || rule->UsesFarRelief()
            || rule->maxCliffDistance > 0.0f || rule->UsesPathBand();
        const float heading = math::ToRad(rule->aspectHeading == 360.0f ? 0.0f : rule->aspectHeading);
        scan.aspectX = std::sin(heading);
        scan.aspectZ = std::cos(heading);
        scan.neighbor = FindIndex(m_neighborSources, rule->neighborRule);
        scan.competitors = FindIndex(m_competition, rule->competitionGroup);
        scan.canopyGroup = FindIndex(m_canopy, rule->canopyGroup);
        scan.canopyStopAt = rule->maxCanopyCount < 0 ? rule->minCanopyCount : rule->maxCanopyCount + 1;
        scan.spacing.size = rule->minSpacing;
        return scan;
    }

    /// @brief 1 つの規則について、格子点ごとに地表を調べ、条件を順に通った地点だけを採用する。
    bool GenerateRule(const WorldPcgRule* rule)
    {
        RuleScan scan = MakeRuleScan(rule);
        int32_t x0, x1, z0, z1;
        (void)LatticeRange(m_profile, *rule, x0, x1, z0, z1);
        // 格子の各点を、乱数でずらした候補位置として判定する。
        for (int64_t iz = z0; iz < z1; ++iz) {
            for (int64_t ix = x0; ix < x1; ++ix) {
                if (EvaluateSite(scan, static_cast<int32_t>(ix), static_cast<int32_t>(iz)) == SiteStep::Failed) {
                    return false;
                }
            }
        }
        return true;
    }

    using SiteStage = SiteStep (PcgGenerator::*)(RuleScan&, SiteState&);

    /// @brief 格子点 1 つを、地表の取得から採用の保持まで順に判定する。
    SiteStep EvaluateSite(RuleScan& scan, int32_t ix, int32_t iz)
    {
        constexpr std::array<SiteStage, 9> STAGES{
            &PcgGenerator::LoadSurface, &PcgGenerator::FilterSurface, &PcgGenerator::FilterAspect,
            &PcgGenerator::FilterMaterialPatchNeighbor, &PcgGenerator::FilterHabitat,
            &PcgGenerator::ApplyHabitatWeights, &PcgGenerator::FilterDensityAndProtection,
            &PcgGenerator::FilterCanopySpacing, &PcgGenerator::ReserveCompetition};
        SiteState site;
        site.rule = scan.rule;
        site.ix = ix;
        site.iz = iz;
        site.candidate = WorldCellSeed(scan.ruleSeed, {ix, iz}, 17);
        site.x = static_cast<float>((static_cast<double>(ix) + 0.15 + 0.7 * Unit(site.candidate, 1)) * scan.rule->spacing);
        site.z = static_cast<float>((static_cast<double>(iz) + 0.15 + 0.7 * Unit(site.candidate, 2)) * scan.rule->spacing);
        for (const SiteStage stage : STAGES) {
            const SiteStep step = (this->*stage)(scan, site);
            if (step != SiteStep::Pass) {
                return step;
            }
        }
        return RetainSite(scan, site);
    }

    /// @brief 棄却を数えて記録し、候補を捨てる結果を返す。
    SiteStep Reject(uint64_t& count, std::string_view reason, const SiteState& site)
    {
        m_log.Record(count, reason, *site.rule, site.candidate, site.position);
        return SiteStep::Skip;
    }

    /// @brief 地表を取得し、無効な地表や生成範囲外の候補を捨てる。
    SiteStep LoadSurface(RuleScan&, SiteState& site)
    {
        const auto& rule = *site.rule;
        const auto& bounds = m_profile.bounds;
        if (!m_sample(site.x, site.z, site.surface) || !IsUsableSurface(site.surface)) {
            if (site.x >= bounds.min.x && site.x < bounds.max.x && site.z >= bounds.min.z && site.z < bounds.max.z) {
                ++m_staged.stats.candidates;
                ++m_staged.stats.noSurface;
            }
            return SiteStep::Skip;
        }
        site.normal = site.surface.normal.Normalized();
        site.position = {site.x, site.surface.position.y, site.z};
        site.authoredPosition = site.position - site.normal * Embedding(rule, site.candidate);
        const auto& authored = site.authoredPosition;
        if (authored.x < bounds.min.x || authored.x >= bounds.max.x || authored.z < bounds.min.z || authored.z >= bounds.max.z) {
            return SiteStep::Skip;
        }
        ++m_staged.stats.candidates;
        return SiteStep::Pass;
    }

    /// @brief 地表の条件 (群系・除外・水・高さ・傾斜) を判定し、棄却した理由ごとに数える。
    SiteStep FilterSurface(RuleScan&, SiteState& site)
    {
        const auto& rule = *site.rule;
        const auto& surface = site.surface;
        auto& stats = m_staged.stats;
        if (!rule.biome.empty() && surface.biome != rule.biome) {
            return Reject(stats.biomeRejected, "biome", site);
        }
        if (surface.excluded || m_exclusions.Contains(site.position)) {
            return Reject(stats.exclusionRejected, "exclusion", site);
        }
        if ((!rule.useWaterLevel && surface.water) || surface.waterDistance < rule.minWaterDistance
            || surface.waterDistance > rule.maxWaterDistance) {
            return Reject(stats.waterRejected, "water", site);
        }
        if (site.position.y < rule.minHeight || site.position.y > rule.maxHeight) {
            return Reject(stats.heightRejected, "height", site);
        }
        site.slope = math::ToDeg(std::acos(std::clamp(site.normal.y, -1.0f, 1.0f)));
        if (site.slope < rule.minSlope || site.slope > rule.maxSlope) {
            return Reject(stats.slopeRejected, "slope", site);
        }
        return SiteStep::Pass;
    }

    /// @brief 斜面の向きが許容角に入るかを判定し、縁に近いほど小さい重みを決める。
    SiteStep FilterAspect(RuleScan& scan, SiteState& site)
    {
        const auto& rule = *site.rule;
        if (!scan.filterAspect || site.slope < rule.aspectMinSlope) {
            return SiteStep::Pass;
        }
        const float horizontal = std::hypot(site.normal.x, site.normal.z);
        if (horizontal <= 0.000001f) {
            return SiteStep::Pass;
        }
        // 上向き地形法線の水平投影は斜面の下り方向を指す。
        /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/procedural-content-generation-framework-node-reference-in-unreal-engine Epic PCG Node Reference: Normal To Density.
        const float dot = std::clamp((site.normal.x * scan.aspectX + site.normal.z * scan.aspectZ) / horizontal, -1.0f, 1.0f);
        const float angle = math::ToDeg(std::acos(dot));
        constexpr float ANGLE_ROUNDING_TOLERANCE = 0.0001f;
        const float remainingAngle = rule.aspectHalfAngle - angle;
        if (remainingAngle < -ANGLE_ROUNDING_TOLERANCE) {
            return Reject(m_staged.stats.aspectRejected, "aspect", site);
        }
        site.aspectWeight = FadeFromEdge(remainingAngle > ANGLE_ROUNDING_TOLERANCE ? remainingAngle : 0.0f, rule.aspectFade);
        return SiteStep::Pass;
    }

    /// @brief 素材の重み、パッチのノイズ、近傍の距離で候補を絞る。
    SiteStep FilterMaterialPatchNeighbor(RuleScan& scan, SiteState& site)
    {
        const auto& rule = *site.rule;
        auto& stats = m_staged.stats;
        site.material = MaterialWeight(site.surface, rule.includeMaterial, 1.0f);
        const float excludedMaterial = MaterialWeight(site.surface, rule.excludeMaterial, 0.0f);
        if (!Range(site.material, rule.minMaterialWeight, 1.0f) || !Range(excludedMaterial, 0.0f, 1.0f)
            || excludedMaterial >= rule.excludeMaterialWeight) {
            return Reject(stats.materialRejected, "material", site);
        }
        if (scan.filterPatch) {
            const float patch = Noise(scan.patchSeed, site.x, site.z, rule.noiseScale);
            if (patch < rule.minPatch || (rule.maxPatch < 1.0f && patch >= rule.maxPatch)) {
                return Reject(stats.patchRejected, "patch", site);
            }
        }
        if (scan.neighbor) {
            const auto& index = *scan.neighbor;
            if (index.Near(site.position, rule.minNeighborDistance)
                || (rule.maxNeighborDistance > 0.0f && !index.Near(site.position, rule.maxNeighborDistance, true))) {
                return Reject(stats.neighborRejected, "neighbor", site);
            }
        }
        return SiteStep::Pass;
    }

    /// @brief 生息条件の標本を取り、水位と起伏の範囲で候補を絞る。
    SiteStep FilterHabitat(RuleScan& scan, SiteState& site)
    {
        const auto& rule = *site.rule;
        auto& surface = site.surface;
        if (scan.needsHabitat && m_habitat) {
            m_habitat(rule, surface);
        }
        if (rule.useWaterLevel && !Range(surface.waterOffset, rule.minWaterOffset, rule.maxWaterOffset)) {
            return Reject(m_staged.stats.waterLevelRejected, "waterLevel", site);
        }
        if ((rule.UsesNearRelief() && !Range(surface.nearRelief, rule.minNearRelief, rule.maxNearRelief))
            || (rule.UsesFarRelief() && !Range(surface.farRelief, rule.minFarRelief, rule.maxFarRelief))) {
            return Reject(m_staged.stats.reliefRejected, "relief", site);
        }
        return SiteStep::Pass;
    }

    /// @brief 水位・崖・道までの距離から、密度とサイズの補正量を求める。
    SiteStep ApplyHabitatWeights(RuleScan&, SiteState& site)
    {
        const auto& rule = *site.rule;
        const auto& surface = site.surface;
        if (rule.useWaterLevel && rule.waterLevelFade > 0.0f) {
            site.habitatWeight *= FadeFromEdge(surface.waterOffset - rule.minWaterOffset, rule.waterLevelFade)
                * FadeFromEdge(rule.maxWaterOffset - surface.waterOffset, rule.waterLevelFade);
        }
        if (rule.maxCliffDistance > 0.0f) {
            if (!Range(surface.cliffDistance, 0.0f, rule.maxCliffDistance)) {
                return Reject(m_staged.stats.cliffRejected, "cliff", site);
            }
            const float distance = surface.cliffDistance / rule.maxCliffDistance;
            site.habitatWeight *= 1.0f - distance * distance * (3.0f - 2.0f * distance);
            site.sizeMultiplier = std::lerp(1.0f, rule.cliffFarScale, distance);
        }
        /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/procedural-content-generation-framework-node-reference-in-unreal-engine Epic PCG Node Reference: Distance and Density Filter.
        if (rule.UsesPathBand()) {
            if (surface.onPath || !Range(surface.pathDistance, rule.minPathDistance, rule.maxPathDistance)) {
                return Reject(m_staged.stats.pathRejected, "path", site);
            }
            site.habitatWeight *= FadeFromEdge(surface.pathDistance - rule.minPathDistance, rule.pathFade);
            if (rule.maxPathDistance < 1000000.0f) {
                site.habitatWeight *= FadeFromEdge(rule.maxPathDistance - surface.pathDistance, rule.pathFade);
            }
        }
        return SiteStep::Pass;
    }

    /// @brief 密度と偏りから採用確率を決め、保護位置との距離を判定する。
    SiteStep FilterDensityAndProtection(RuleScan& scan, SiteState& site)
    {
        const auto& rule = *site.rule;
        const float clusterWeight = rule.clusterStrength == 0.0f
            ? 1.0f
            : std::lerp(1.0f, Noise(scan.ruleSeed, site.x, site.z, rule.noiseScale), rule.clusterStrength);
        const float chance = rule.density * site.surface.biomeDensity * clusterWeight
            * WaterDensity(rule, site.surface.waterDistance) * site.material
            * ReliefDensity(rule, site.position.y, site.slope) * site.aspectWeight * site.habitatWeight;
        if (Unit(site.candidate, 3) >= chance) {
            return Reject(m_staged.stats.densityRejected, "density", site);
        }
        if (m_protected.Near(site.position, rule.protectedDistance)) {
            return Reject(m_staged.stats.protectedRejected, "protected", site);
        }
        return SiteStep::Pass;
    }

    /// @brief 樹冠の個数と、同じ規則内の最小間隔を判定する。
    SiteStep FilterCanopySpacing(RuleScan& scan, SiteState& site)
    {
        const auto& rule = *site.rule;
        /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/procedural-content-generation-framework-node-reference-in-unreal-engine Epic PCG Node Reference: Point Neighborhood.
        if (scan.canopyGroup) {
            const int count = scan.canopyGroup->CountNear(site.position, rule.canopyRadius, true, scan.canopyStopAt, &m_remainingCanopyTests);
            if (m_remainingCanopyTests == 0) {
                Fail(m_diagnostic, "PCG canopy distance test budget exceeded; narrow the region or canopy radius");
                return SiteStep::Failed;
            }
            if (count < rule.minCanopyCount || (rule.maxCanopyCount >= 0 && count > rule.maxCanopyCount)) {
                return Reject(m_staged.stats.canopyRejected, "canopy", site);
            }
        }
        if (scan.spacing.Near(site.position, scan.spacing.size)) {
            return Reject(m_staged.stats.spacingRejected, "spacing", site);
        }
        return SiteStep::Pass;
    }

    /// @brief 仮採用地点の排他円の全域と最小間隔の場所を、セルの上限を適用する前に確保する。
    /// @see https://dev.epicgames.com/documentation/unreal-engine/open-world-tools-property-reference-in-unreal-engine Epic Open World Tools: Collision Radius and Overlap Priority.
    SiteStep ReserveCompetition(RuleScan& scan, SiteState& site)
    {
        const auto& rule = *site.rule;
        if (scan.competitors) {
            auto& index = *scan.competitors;
            const float radius = CompetitionRadius(rule, rule.scaleCompetitionRadius
                                                             ? PlacementScale(rule, site.candidate) * site.sizeMultiplier
                                                             : 1.0f);
            const bool overlaps = index.Near(site.position, radius, false, &m_remainingCompetitionTests);
            if (m_remainingCompetitionTests == 0) {
                Fail(m_diagnostic, "PCG competition distance test budget exceeded; narrow the region or separate competition groups");
                return SiteStep::Failed;
            }
            if (overlaps) {
                return Reject(m_staged.stats.competitionRejected, "competition", site);
            }
            if (m_competitionSites == MAX_PCG_PLACEMENTS) {
                Fail(m_diagnostic, "PCG competition site reservation budget exceeded");
                return SiteStep::Failed;
            }
            index.Insert(site.position, radius);
            ++m_competitionSites;
        }
        if (scan.spacing.size > 0.0f) {
            if (scan.spacingReservations == MAX_PCG_PLACEMENTS) {
                Fail(m_diagnostic, "PCG minimum spacing exceeded the site reservation budget: " + rule.key);
                return SiteStep::Failed;
            }
            scan.spacing.Insert(site.position);
            ++scan.spacingReservations;
        }
        return SiteStep::Pass;
    }

    /// @brief 採用が確定した候補を、セルごとの上限を考慮して順位つきで保持する。
    SiteStep RetainSite(RuleScan&, SiteState& site)
    {
        const PlacementCandidate placement{site.rule, {site.ix, site.iz}, site.candidate, site.position, site.normal, site.sizeMultiplier};
        if (!m_profile.maxPlacementsPerCell) {
            return Emit(placement) ? SiteStep::Pass : SiteStep::Failed;
        }
        WorldCellId budgetCell;
        if (!TryLocateWorldCell(m_budgetGrid, site.authoredPosition, budgetCell)) {
            Fail(m_diagnostic, "PCG candidate has no valid placement budget cell");
            return SiteStep::Failed;
        }
        const auto used = m_usedCellSlots.find(budgetCell);
        const auto remaining = m_profile.maxPlacementsPerCell - (used == m_usedCellSlots.end() ? 0 : used->second);
        if (remaining == 0) {
            return Reject(m_staged.stats.cellBudgetRejected, "cellBudget", site);
        }
        auto& ranked = m_placementCells[budgetCell];
        const RankedPlacement next{Mix(site.candidate ^ PLACEMENT_BUDGET_STREAM), placement};
        if (ranked.size() < remaining) {
            if (m_retainedPlacements >= m_profile.maxInstances) {
                Fail(m_diagnostic, "PCG instance budget exceeded; no partial result was published");
                return SiteStep::Failed;
            }
            ranked.push_back(next);
            std::push_heap(ranked.begin(), ranked.end(), PlacementRankLess);
            ++m_retainedPlacements;
            return SiteStep::Pass;
        }
        if (!PlacementRankLess(next, ranked.front())) {
            return Reject(m_staged.stats.cellBudgetRejected, "cellBudget", site);
        }
        // 順位の低い既存の配置を押し出し、棄却として数える。
        std::pop_heap(ranked.begin(), ranked.end(), PlacementRankLess);
        const auto& removed = ranked.back().candidate;
        m_log.Record(m_staged.stats.cellBudgetRejected, "cellBudget", *removed.rule, removed.key, removed.groundPosition);
        ranked.back() = next;
        std::push_heap(ranked.begin(), ranked.end(), PlacementRankLess);
        return SiteStep::Pass;
    }

    /// @brief グループを結果へ移し、統計と設定から再現性の確認用フィンガープリントを計算する。
    void Finalize(WorldPcgDiagnostics* diagnostics)
    {
        uint64_t fingerprint = ProfileHash(m_profile, m_rules);
        m_staged.groups.reserve(m_groups.size());
        for (auto& [key, output] : m_groups) {
            (void)key;
            m_staged.groups.push_back(std::move(output.data));
        }
        HashGroups(fingerprint, m_staged.groups);
        HashStats(fingerprint, m_staged.stats, m_profile.maxPlacementsPerCell != 0);
        // 診断を求められていれば、棄却したサンプルを順位順に並べて返す。
        if (diagnostics) {
            diagnostics->rejected = m_log.TakeSamples();
        }
        std::ostringstream text;
        text << std::hex << fingerprint;
        m_staged.fingerprint = text.str();
    }

    using GroupKey = std::pair<WorldCellId, std::string_view>;

    const WorldPcgProfile& m_profile; ///< 生成するプロファイル。
    const WorldPcgSampler& m_sample; ///< 地表の標本化関数。
    const WorldPcgHabitatSampler& m_habitat; ///< 生息条件の標本化関数。空でもよい。
    std::string& m_diagnostic; ///< 失敗の理由の出力先。
    PlacementSiteIndex m_protected; ///< 保護位置の距離判定の索引。
    std::vector<const WorldPcgRule*> m_rules; ///< キー順の規則。
    RuleStages m_stages; ///< 依存から求めた生成の段階。
    SiteIndexMap m_neighborSources; ///< 近傍の参照元ごとの索引。
    SiteIndexMap m_competition; ///< 競合グループごとの索引。
    SiteIndexMap m_canopy; ///< 樹冠グループごとの索引。
    PlacementExclusions m_exclusions; ///< 除外領域。
    WorldPcgResult m_staged; ///< 確定前の結果。
    RejectionLog m_log; ///< 棄却の記録。
    std::map<GroupKey, OutputGroup> m_groups; ///< セルと規則ごとの出力。
    WorldCellGrid m_budgetGrid; ///< セル別の上限に使う格子。
    std::map<WorldCellId, std::vector<RankedPlacement>> m_placementCells; ///< セルごとに保持した順位つきの配置。
    std::map<WorldCellId, std::size_t> m_usedCellSlots; ///< 前の段階で使い切ったセルごとの枠数。
    uint64_t m_retainedPlacements = 0; ///< 保持した配置の総数。
    uint64_t m_competitionSites = 0; ///< 競合の索引へ登録した数。
    uint64_t m_remainingCompetitionTests = MAX_COMPETITION_DISTANCE_TESTS; ///< 競合の距離判定の残り回数。
    uint64_t m_remainingCanopyTests = MAX_CANOPY_DISTANCE_TESTS; ///< 樹冠の距離判定の残り回数。
};

} // namespace
} // namespace world_pcg_detail

bool GenerateWorldPcg(const WorldPcgProfile& profile,const WorldPcgSampler& sample,std::span<const math::Vector3> protectedPositions,
    WorldPcgResult& out,std::string& diagnostic,const WorldPcgGenerateOptions& options)
{
    using namespace world_pcg_detail;
    if (!ValidateGenerationInputs(profile, sample, protectedPositions, diagnostic)) {
        return false;
    }
    PcgGenerator generator(profile, sample, options.sampleHabitat, diagnostic);
    return generator.Run(protectedPositions, options.diagnostics, out);
}

bool SerializeWorldPcgProfile(const WorldPcgProfile& profile,std::string& outText,std::string& diagnostic)
{
    using namespace world_pcg_detail;
    if(!ValidateWorldPcgProfile(profile,diagnostic)) {
        return false;
    }
    toml::table document{{"format","fbzz.pcg"},{"version",1},{"key",profile.key},{"name",profile.name},{"seed",std::to_string(profile.seed)},
        {"maxInstances",profile.maxInstances},{"maxCandidates",static_cast<int64_t>(profile.maxCandidates)},
        {"grid",toml::table{{"origin",VectorData(profile.grid.origin)},{"cellSize",profile.grid.cellSize}}},{"bounds",BoundsData(profile.bounds)}};
    if (profile.maxPlacementsPerCell) {
        document.insert("maxPlacementsPerCell", profile.maxPlacementsPerCell);
    }
    if (!profile.pathMaterial.empty()) {
        document.insert("pathMaterial", profile.pathMaterial);
    }
    toml::array rules,exclusions;
    for(const auto& rule:profile.rules){
        toml::table row{{"key",rule.key},{"name",rule.name},{"biome",rule.biome},{"prototypeRef",rule.prototypeRef},{"alignToSurface",rule.alignToSurface},{"includeHlod",rule.includeHlod}};
        for(const auto& [name,member]:RULE_NUMBERS) {
            row.insert(name,rule.*member);
        }
        for (const auto& [field, member, initial] : OPTIONAL_RULE_NUMBERS)
            if (rule.*member != initial) {
                row.insert(field, rule.*member);
            }
        for (const auto& [field, member] : OPTIONAL_RULE_STRINGS)
            if (!(rule.*member).empty()) {
                row.insert(field, rule.*member);
            }
        for (const auto& [field, member, initial] : OPTIONAL_RULE_COUNTS)
            if (rule.*member != initial) {
                row.insert(field, rule.*member);
            }
        if (rule.scaleCompetitionRadius) {
            row.insert("scaleCompetitionRadius", true);
        }
        if (rule.useWaterLevel) {
            row.insert("useWaterLevel", true);
        }
        if (rule.alignDownslope) {
            row.insert("alignDownslope", true);
        }
        toml::array parts,lods;
        for(const auto& part:rule.parts) {
            parts.push_back(toml::table{{"mesh",part.meshPath},{"material",part.materialPath},{"lod",part.lod}});
        }
        for(float height:rule.lodHeights) {
            lods.push_back(height);
        }
        row.insert("parts", std::move(parts));
        row.insert("lodHeights", std::move(lods));
        rules.push_back(std::move(row));
    }
    for(const auto& box:profile.exclusions) {
        exclusions.push_back(BoundsData(box));
    }
    document.insert("rules", std::move(rules));
    document.insert("exclusions", std::move(exclusions));
    std::ostringstream text;
    text << document;
    auto encoded = text.str();
    if(encoded.size()>8*1024*1024) {
        return Fail(diagnostic,"PCG profile exceeds 8 MiB");
    }
    outText = std::move(encoded);
    diagnostic.clear();
    return true;
}

namespace world_pcg_detail {
namespace {

/// @brief プロファイルの必須項目を取り出した結果。
struct ProfileFields {
    std::optional<std::string> key; ///< プロファイルの識別キー。
    std::optional<std::string> name; ///< 表示名。
    std::optional<std::string> seed; ///< 64 ビットの種を表す 10 進文字列。
    std::optional<int64_t> maxInstances; ///< 生成する配置数の上限。
    std::optional<int64_t> maxCandidates; ///< 検討する候補数の上限。
    const toml::table* grid = nullptr; ///< 保存用の格子の表。
    const toml::table* bounds = nullptr; ///< 生成範囲の表。
    const toml::array* rules = nullptr; ///< 規則の配列。
};

/// @brief プロファイルの必須項目を取り出し、欠けていれば拒否する。
/// @param[in] parsed 読み込んだ TOML の最上位の表。
/// @param[out] fields 取り出した必須項目。
/// @param[out] diagnostic 失敗した場合に理由を格納する。
bool ReadProfileFields(const toml::table& parsed, ProfileFields& fields, std::string& diagnostic)
{
    fields.key = parsed["key"].value<std::string>();
    fields.name = parsed["name"].value<std::string>();
    fields.seed = parsed["seed"].value<std::string>();
    fields.maxInstances = parsed["maxInstances"].value<int64_t>();
    fields.maxCandidates = parsed["maxCandidates"].value<int64_t>();
    fields.grid = parsed["grid"].as_table();
    fields.bounds = parsed["bounds"].as_table();
    fields.rules = parsed["rules"].as_array();
    const bool complete = fields.key && fields.name && fields.seed && fields.maxInstances && fields.maxCandidates
        && fields.grid && fields.bounds && fields.rules;
    if (!complete || fields.rules->empty() || fields.rules->size() > 256 || *fields.maxInstances < 1
        || *fields.maxInstances > MAX_PCG_PLACEMENTS || *fields.maxCandidates < 1 || *fields.maxCandidates > 10000000) {
        return Fail(diagnostic, "PCG profile fields are incomplete");
    }
    return true;
}

/// @brief 任意の項目 (道の素材・セルごとの配置上限) を読む。
bool ReadProfileOptionals(const toml::table& parsed, WorldPcgProfile& staged, std::string& diagnostic)
{
    if (const auto material = parsed["pathMaterial"]; material) {
        const auto value = material.value<std::string>();
        if (!value) {
            return Fail(diagnostic, "Invalid PCG pathMaterial");
        }
        staged.pathMaterial = *value;
    }
    if (const auto cellLimit = parsed["maxPlacementsPerCell"]; cellLimit) {
        const auto value = cellLimit.value_exact<int64_t>();
        if (!value || *value < 0 || *value > MAX_PCG_PLACEMENTS) {
            return Fail(diagnostic, "PCG maxPlacementsPerCell must be an integer in [0,1048576]");
        }
        staged.maxPlacementsPerCell = static_cast<uint32_t>(*value);
    }
    return true;
}

/// @brief 必須項目と任意項目から、プロファイルの基本の値・種・格子・範囲を設定する。
bool ReadProfileHeader(const toml::table& parsed, const ProfileFields& fields, WorldPcgProfile& staged, std::string& diagnostic)
{
    if (!ReadProfileOptionals(parsed, staged, diagnostic)) {
        return false;
    }
    // seed は 64 ビット値を文字列で保存しているので整数へ戻す。
    const auto& seed = *fields.seed;
    const auto conversion = std::from_chars(seed.data(), seed.data() + seed.size(), staged.seed);
    if (conversion.ec != std::errc{} || conversion.ptr != seed.data() + seed.size()) {
        return Fail(diagnostic, "PCG seed is not an unsigned 64-bit decimal value");
    }
    staged.key = *fields.key;
    staged.name = *fields.name;
    staged.maxInstances = static_cast<uint32_t>(*fields.maxInstances);
    staged.maxCandidates = static_cast<uint64_t>(*fields.maxCandidates);
    const auto cellSize = (*fields.grid)["cellSize"].value<float>();
    if (!cellSize || !ReadVector((*fields.grid)["origin"], staged.grid.origin) || !ReadBounds(*fields.bounds, staged.bounds)) {
        return Fail(diagnostic, "PCG grid or bounds are incomplete");
    }
    staged.grid.cellSize = *cellSize;
    return true;
}

/// @brief 規則の数値・文字列・個数の項目を読む。任意項目は無ければ既定値にする。
bool ReadRuleValues(const toml::table& row, WorldPcgRule& rule, std::string& diagnostic)
{
    for (const auto& [field, member] : RULE_NUMBERS) {
        const auto value = row[field].value<float>();
        if (!value) {
            return Fail(diagnostic, "Missing PCG rule number: " + std::string(field));
        }
        rule.*member = *value;
    }
    for (const auto& [field, member, initial] : OPTIONAL_RULE_NUMBERS) {
        const auto fieldNode = row[field];
        if (!fieldNode) {
            rule.*member = initial;
            continue;
        }
        const auto value = fieldNode.value<float>();
        if (!value) {
            return Fail(diagnostic, "Invalid PCG vegetation number: " + std::string(field));
        }
        rule.*member = *value;
    }
    for (const auto& [field, member] : OPTIONAL_RULE_STRINGS) {
        const auto fieldNode = row[field];
        if (!fieldNode) {
            continue;
        }
        const auto value = fieldNode.value_exact<std::string>();
        if (!value) {
            return Fail(diagnostic, "Invalid PCG vegetation rule string: " + std::string(field));
        }
        rule.*member = *value;
    }
    for (const auto& [field, member, initial] : OPTIONAL_RULE_COUNTS) {
        const auto fieldNode = row[field];
        if (!fieldNode) {
            rule.*member = initial;
            continue;
        }
        const auto value = fieldNode.value_exact<int64_t>();
        if (!value || *value < -1 || *value > MAX_CANOPY_COUNT) {
            return Fail(diagnostic, "Invalid PCG canopy count: " + std::string(field));
        }
        rule.*member = static_cast<int>(*value);
    }
    return true;
}

/// @brief 規則の真偽値の任意項目 1 つの読み方。
struct OptionalRuleFlag {
    const char* field; ///< TOML のキー。
    bool WorldPcgRule::* member; ///< 設定先のメンバー。
    bool exact; ///< true なら型の変換を許さず真偽値だけを受け付ける。
    const char* error; ///< 型が合わないときの診断。
};

/// @brief 規則の真偽値の任意項目 (水位・斜面追従・競合半径の拡縮) を、あれば型を確かめて読む。
bool ReadRuleFlags(const toml::table& row, WorldPcgRule& rule, std::string& diagnostic)
{
    constexpr std::array<OptionalRuleFlag, 3> FLAGS{{
        {"useWaterLevel", &WorldPcgRule::useWaterLevel, false, "Invalid PCG useWaterLevel flag"},
        {"alignDownslope", &WorldPcgRule::alignDownslope, true, "Invalid PCG alignDownslope flag"},
        {"scaleCompetitionRadius", &WorldPcgRule::scaleCompetitionRadius, true, "Invalid PCG scaleCompetitionRadius flag"}}};
    for (const auto& flag : FLAGS) {
        const auto fieldNode = row[flag.field];
        if (!fieldNode) {
            continue;
        }
        const auto value = flag.exact ? fieldNode.value_exact<bool>() : fieldNode.value<bool>();
        if (!value) {
            return Fail(diagnostic, flag.error);
        }
        rule.*flag.member = *value;
    }
    return true;
}

/// @brief 規則のメッシュ部品と LOD ごとの高さを読む。
bool ReadRuleParts(const toml::array& parts, const toml::array& lods, WorldPcgRule& rule, std::string& diagnostic)
{
    for (const auto& partNode : parts) {
        const auto* part = partNode.as_table();
        if (!part) {
            return Fail(diagnostic, "PCG mesh part must be a table");
        }
        const auto mesh = (*part)["mesh"].value<std::string>();
        const auto material = (*part)["material"].value<std::string>();
        const auto lod = (*part)["lod"].value<int64_t>();
        if (!mesh || !material || !lod || *lod < 0 || *lod > 3) {
            return Fail(diagnostic, "PCG mesh part fields are incomplete");
        }
        rule.parts.push_back({*mesh, *material, static_cast<uint32_t>(*lod)});
    }
    rule.lodHeights.clear();
    for (const auto& lod : lods) {
        const auto value = lod.value<float>();
        if (!value) {
            return Fail(diagnostic, "PCG LOD height is not numeric");
        }
        rule.lodHeights.push_back(*value);
    }
    return true;
}

/// @brief 規則 1 つの表を読み、条件の範囲や列挙値を検査しながら内部形式へ移す。
bool ReadRule(const toml::table& row, WorldPcgRule& rule, std::string& diagnostic)
{
    // 規則の必須項目を取り出し、欠けていれば拒否する。
    const auto ruleKey = row["key"].value<std::string>();
    const auto ruleName = row["name"].value<std::string>();
    const auto biome = row["biome"].value<std::string>();
    const auto prototype = row["prototypeRef"].value<std::string>();
    const auto align = row["alignToSurface"].value<bool>();
    const auto* parts = row["parts"].as_array();
    const auto* lods = row["lodHeights"].as_array();
    if (!ruleKey || !ruleName || !biome || !prototype || !align || !parts || parts->size() > 64 || !lods || lods->size() > 4) {
        return Fail(diagnostic, "PCG rule fields are incomplete");
    }
    rule.key = *ruleKey;
    rule.name = *ruleName;
    rule.biome = *biome;
    rule.prototypeRef = *prototype;
    rule.alignToSurface = *align;
    rule.includeHlod = row["includeHlod"].value_or(true);
    return ReadRuleValues(row, rule, diagnostic) && ReadRuleFlags(row, rule, diagnostic)
        && ReadRuleParts(*parts, *lods, rule, diagnostic);
}

/// @brief 規則の配列を 1 つずつ読み、プロファイルへ追加する。
bool ReadRules(const toml::array& rules, WorldPcgProfile& staged, std::string& diagnostic)
{
    for (const auto& node : rules) {
        const auto* row = node.as_table();
        if (!row) {
            return Fail(diagnostic, "PCG rule must be a table");
        }
        WorldPcgRule rule;
        if (!ReadRule(*row, rule, diagnostic)) {
            return false;
        }
        staged.rules.push_back(std::move(rule));
    }
    return true;
}

/// @brief 除外領域の配列を読む。配列が無いプロファイルは拒否する。
bool ReadExclusions(const toml::table& parsed, WorldPcgProfile& staged, std::string& diagnostic)
{
    const auto* exclusions = parsed["exclusions"].as_array();
    if (!exclusions) {
        return Fail(diagnostic, "PCG exclusions array is missing");
    }
    if (exclusions->size() > 4096) {
        return Fail(diagnostic, "PCG exclusion budget exceeded");
    }
    for (const auto& node : *exclusions) {
        const auto* row = node.as_table();
        WorldCellBounds box;
        if (!row || !ReadBounds(*row, box)) {
            return Fail(diagnostic, "Invalid PCG exclusion bounds");
        }
        staged.exclusions.push_back(box);
    }
    return true;
}

} // namespace
} // namespace world_pcg_detail

bool DeserializeWorldPcgProfile(std::string_view text,WorldPcgProfile& out,std::string& diagnostic)
{
    // 入力の大きさを制限し、TOML として読めることと形式名・版を確かめる。
    using namespace world_pcg_detail;
    if(text.size()>8*1024*1024) {
        return Fail(diagnostic,"PCG profile exceeds 8 MiB");
    }
    const auto parsed=toml::parse(text,std::string_view{"WorldPcg.pcg"});
    if(!parsed||parsed["format"].value<std::string>()!="fbzz.pcg"||parsed["version"].value<int64_t>()!=1) {
        return Fail(diagnostic,"Unsupported or malformed PCG profile");
    }
    // 必須の項目を取り出す。途中で失敗しても out は変更しない。
    const toml::table& root = parsed;
    WorldPcgProfile staged;
    ProfileFields fields;
    if (!ReadProfileFields(root, fields, diagnostic) || !ReadProfileHeader(root, fields, staged, diagnostic)) {
        return false;
    }
    // 規則と除外領域を読み、全体を検査してから結果を確定する。
    if (!ReadRules(*fields.rules, staged, diagnostic) || !ReadExclusions(root, staged, diagnostic)) {
        return false;
    }
    if(!ValidateWorldPcgProfile(staged,diagnostic)) {
        return false;
    }
    out = std::move(staged);
    diagnostic.clear();
    return true;
}

bool SaveWorldPcgProfile(std::string_view path,const WorldPcgProfile& profile,std::string& diagnostic)
{
    std::string text;
    if (!SerializeWorldPcgProfile(profile, text, diagnostic)) {
        return false;
    }
    if(path.empty()) {
        return world_pcg_detail::Fail(diagnostic,"PCG profile path is empty");
    }
    const std::string filename(path);
    if(!util::dir_util::EnsureParentDirectory(util::path_util::FromUtf8(filename))||!util::file_io::WriteTextAtomic(filename,text)) {
        return world_pcg_detail::Fail(diagnostic,"PCG profile atomic write failed: "+filename);
    }
    diagnostic.clear();
    return true;
}

bool LoadWorldPcgProfile(std::string_view path,WorldPcgProfile& out,std::string& diagnostic)
{
    std::string text;
    std::error_code error;
    const auto size=std::filesystem::file_size(util::path_util::FromUtf8(std::string(path)),error);
    if(error||size>8*1024*1024||!util::file_io::ReadText(std::string(path),text)) {
        return world_pcg_detail::Fail(diagnostic,"PCG profile read failed or exceeds 8 MiB");
    }
    return DeserializeWorldPcgProfile(text,out,diagnostic);
}

}
