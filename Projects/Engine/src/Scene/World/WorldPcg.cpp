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

/// @brief プロファイル共通の識別情報、配置範囲、処理予算を確認する。
/// @param[in] profile 配置範囲、セル格子、配置件数の上限を持つプロファイル。
/// @param[out] diagnostic 失敗した場合に最初の理由を格納する。
bool ValidateProfileSettings(const WorldPcgProfile& profile, std::string& diagnostic)
{
    // セル座標へ変換する前に格子、識別情報、生成する範囲を確認する。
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

    // 配置全体の処理量と任意のセル別上限を確認する。
    if (profile.maxInstances == 0 || profile.maxInstances > MAX_PCG_PLACEMENTS
        || profile.maxCandidates == 0 || profile.maxCandidates > 10000000 || profile.exclusions.size() > 4096) {
        return Fail(diagnostic, "PCG candidate, instance or exclusion budget is out of range");
    }
    if (profile.maxPlacementsPerCell > MAX_PCG_PLACEMENTS) {
        return Fail(diagnostic, "PCG maxPlacementsPerCell exceeds 1048576");
    }

    // 保存用格子と、セル別の件数制限を有効にした場合の 128 m 格子で端点を照合する。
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

bool GenerateWorldPcg(const WorldPcgProfile& profile,const WorldPcgSampler& sample,std::span<const math::Vector3> protectedPositions,
    WorldPcgResult& out,std::string& diagnostic,const WorldPcgHabitatSampler& sampleHabitat)
{
    return GenerateWorldPcg(profile, sample, protectedPositions, out, diagnostic, sampleHabitat, nullptr);
}

bool GenerateWorldPcg(const WorldPcgProfile& profile,const WorldPcgSampler& sample,std::span<const math::Vector3> protectedPositions,
    WorldPcgResult& out,std::string& diagnostic,const WorldPcgHabitatSampler& sampleHabitat, WorldPcgDiagnostics* diagnostics)
{
    // プロファイルと入力を検査し、規則に配置物の定義が揃っていることを確かめる。
    using namespace world_pcg_detail;
    if(!ValidateWorldPcgProfile(profile,diagnostic)) {
        return false;
    }
    if(!sample) {
        return Fail(diagnostic,"PCG requires a surface sampler");
    }
    for(const auto& rule:profile.rules)if(rule.parts.empty())return Fail(diagnostic,"Resolve PCG prototype definitions before generation");
    if(protectedPositions.size()>1048576) {
        return Fail(diagnostic,"PCG protected-placement budget exceeded");
    }
    // 規則をキー順に並べ、規則同士の依存から生成の段階を求める。
    PlacementSiteIndex protectedIndex;
    std::vector<const WorldPcgRule*> rules;
    for (const auto& rule : profile.rules) {
        rules.push_back(&rule);
        protectedIndex.size = std::max(protectedIndex.size, rule.protectedDistance);
    }
    std::sort(rules.begin(), rules.end(), [](const auto* a, const auto* b) { return a->key < b->key; });
    RuleStages stages;
    if (!BuildRuleStages(profile, stages, diagnostic)) {
        return false;
    }
    // 近傍・競合・樹冠のグループごとに、距離判定用の索引を用意する。
    std::map<std::string_view, PlacementSiteIndex> neighborSources;
    std::map<std::string_view, PlacementSiteIndex> competition;
    std::map<std::string_view, PlacementSiteIndex> canopy;
    // 索引の格子幅は、グループ内の規則が必要とする最大距離に合わせる。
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
    // 保護位置が有限であることを確かめ、距離判定用の索引へ登録する。
    for(const auto& position:protectedPositions){if(!math::IsFinite(position))return Fail(diagnostic,"PCG protected positions must be finite");
        if (protectedIndex.size > 0) {
            const auto x = static_cast<double>(position.x) / protectedIndex.size, z = static_cast<double>(position.z) / protectedIndex.size;
            if(std::abs(x)>9.0e18||std::abs(z)>9.0e18) {
                return Fail(diagnostic,"PCG protected-position index exceeds its range");
            }
            protectedIndex.Insert(position);
        }
    }
    // 格子点の総数を見積もり、上限を超える入力を生成前に拒否する。
    uint64_t estimated=0;
    for(const auto* rule:rules){int32_t x0,x1,z0,z1;(void)LatticeRange(profile,*rule,x0,x1,z0,z1);
        const auto nx=static_cast<uint64_t>(static_cast<int64_t>(x1)-x0),nz=static_cast<uint64_t>(static_cast<int64_t>(z1)-z0);
        if (nz && nx > (profile.maxCandidates - estimated) / nz) {
            return Fail(diagnostic, "PCG candidate budget exceeded before sampling");
        }
        estimated += nx * nz;
    }
    // 除外領域と、棄却サンプルの記録先を用意する。
    const PlacementExclusions exclusions(profile.exclusions);
    WorldPcgResult staged;
    const std::size_t sampleLimit = diagnostics ? diagnostics->maxSamples : 0;
    if (sampleLimit > MAX_WORLD_PCG_DEBUG_SAMPLES) {
        return Fail(diagnostic, "PCG rejection sample limit exceeded");
    }
    struct RejectedSite {
        uint64_t rank;
        math::Vector3 position;
        std::string_view ruleKey, reason;
    };
    std::vector<RejectedSite> rejected;
    rejected.reserve(sampleLimit);
    const auto rankLess = [](const RejectedSite& left, const RejectedSite& right) { return left.rank < right.rank; };
    const auto reject = [&](uint64_t& count, std::string_view reason, const WorldPcgRule& rule,
        uint64_t candidate, const math::Vector3& position) {
        ++count;
        if (sampleLimit == 0) {
            return;
        }
        constexpr uint64_t REJECTION_STREAM = 0x9c87db62a4e59531ull;
        const RejectedSite site{Mix(candidate ^ REJECTION_STREAM), position, rule.key, reason};
        if (rejected.size() == sampleLimit) {
            if (!rankLess(site, rejected.front())) {
                return;
            }
            std::pop_heap(rejected.begin(), rejected.end(), rankLess);
            rejected.back() = site;
        } else {
            rejected.push_back(site);
        }
        std::push_heap(rejected.begin(), rejected.end(), rankLess);
    };
    // 採用地点を、セルと規則ごとのグループにまとめて出力する。
    using GroupKey = std::pair<WorldCellId, std::string_view>;
    struct OutputGroup {
        WorldPcgCellGroup data;
        std::unordered_set<uint32_t> ids;
    };
    std::map<GroupKey, OutputGroup> groups;
    const auto emit = [&](const PlacementCandidate& candidate) {
        if (staged.stats.accepted >= profile.maxInstances) {
            return Fail(diagnostic, "PCG instance budget exceeded; no partial result was published");
        }
        WorldCellId cell;
        const auto& rule = *candidate.rule;
        const auto position = candidate.groundPosition - candidate.normal * Embedding(rule, candidate.key);
        if (!TryLocateWorldCell(profile.grid, position, cell)) {
            return Fail(diagnostic, "PCG candidate has no valid world cell");
        }
        auto& output = groups[{cell, rule.key}];
        auto& group = output.data;
        if (group.ruleKey.empty()) {
            group.cell = cell;
            group.ruleKey = rule.key;
            group.prototypeRef = rule.prototypeRef;
            group.includeHlod = rule.includeHlod;
            group.parts = rule.parts;
            group.lodHeights = rule.lodHeights;
        }
        // 密なセルで誕生日衝突を避けるため座標値のビットを使う。折り返しと、離れた点が 0 に対応する場合は拒否する。
        const uint32_t packed = (static_cast<uint32_t>(candidate.lattice.x) & 0xffffu)
            | ((static_cast<uint32_t>(candidate.lattice.z) & 0x7fffu) << 16);
        const uint32_t id = packed == 0 ? 0x40008000u : packed;
        if (!output.ids.insert(id).second) {
            return Fail(diagnostic, "PCG stable ID range collided; reduce the owning cell size");
        }
        renderer::InstancePlacement placement;
        placement.id = id;
        placement.position = position - WorldCellOrigin(profile.grid, cell);
        placement.eulerRadians = Rotation(rule, candidate.key, candidate.normal);
        const float scale = PlacementScale(rule, candidate.key) * candidate.sizeMultiplier;
        placement.scale = {scale, scale, scale};
        if (!math::IsFinite(placement.position) || !math::IsFinite(placement.eulerRadians)) {
            return Fail(diagnostic, "PCG generated a nonfinite transform");
        }
        group.placements.push_back(placement);
        group.candidateKeys.push_back(candidate.key);
        if (const auto source = neighborSources.find(rule.key); source != neighborSources.end()) {
            auto& index = source->second;
            index.Insert(candidate.groundPosition);
        }
        if (const auto source = canopy.find(rule.canopySourceGroup); source != canopy.end()) {
            source->second.Insert(candidate.groundPosition);
        }
        ++staged.stats.accepted;
        return true;
    };
    // セルごとの配置数の上限と、距離判定の試行回数の予算を管理する状態を用意する。
    const WorldCellGrid budgetGrid{profile.grid.origin, VEGETATION_BUDGET_CELL_SIZE};
    std::map<WorldCellId, std::vector<RankedPlacement>> placementCells;
    std::map<WorldCellId, std::size_t> usedCellSlots;
    uint64_t retainedPlacements = 0;
    uint64_t competitionSites = 0;
    uint64_t remainingCompetitionTests = MAX_COMPETITION_DISTANCE_TESTS;
    uint64_t remainingCanopyTests = MAX_CANOPY_DISTANCE_TESTS;
    // 1 つの規則について、格子点ごとに地表を調べ、条件を順に通った地点だけを採用する。
    const auto generateRule = [&](const WorldPcgRule* rule) {
        uint64_t ruleSeed = HASH_OFFSET;
        Hash(ruleSeed, profile.key);
        Hash(ruleSeed, rule->key);
        Hash(ruleSeed, profile.seed);
        HashFloat(ruleSeed, rule->spacing);
        uint64_t patchSeed = ruleSeed;
        if (!rule->patchGroup.empty()) {
            patchSeed = HASH_OFFSET;
            Hash(patchSeed, profile.key);
            Hash(patchSeed, profile.seed);
            Hash(patchSeed, rule->patchGroup);
        }
        const bool filterPatch = rule->minPatch > 0.0f || rule->maxPatch < 1.0f;
        const bool filterAspect = rule->aspectHalfAngle < 180.0f;
        const bool needsHabitat = rule->useWaterLevel || rule->UsesNearRelief() || rule->UsesFarRelief()
            || rule->maxCliffDistance > 0.0f || rule->UsesPathBand();
        const float heading = math::ToRad(rule->aspectHeading == 360.0f ? 0.0f : rule->aspectHeading);
        const float aspectX = std::sin(heading), aspectZ = std::cos(heading);
        const auto source = neighborSources.find(rule->neighborRule);
        const auto competitors = competition.find(rule->competitionGroup);
        const auto canopyGroup = canopy.find(rule->canopyGroup);
        const int canopyStopAt = rule->maxCanopyCount < 0 ? rule->minCanopyCount : rule->maxCanopyCount + 1;
        PlacementSiteIndex spacing;
        spacing.size = rule->minSpacing;
        std::size_t spacingReservations = 0;
        int32_t x0, x1, z0, z1;
        (void)LatticeRange(profile, *rule, x0, x1, z0, z1);
        // 格子の各点を、乱数でずらした候補位置として判定する。
        for (int64_t iz = z0; iz < z1; ++iz) {
            for (int64_t ix = x0; ix < x1; ++ix) {
                const uint64_t candidate = WorldCellSeed(ruleSeed, {static_cast<int32_t>(ix), static_cast<int32_t>(iz)}, 17);
                const float x = static_cast<float>((static_cast<double>(ix) + 0.15 + 0.7 * Unit(candidate, 1)) * rule->spacing);
                const float z = static_cast<float>((static_cast<double>(iz) + 0.15 + 0.7 * Unit(candidate, 2)) * rule->spacing);
                // 地表を取得し、無効な地表や生成範囲外の候補を捨てる。
                WorldPcgSurfaceSample surface;
                if (!sample(x, z, surface) || !math::IsFinite(surface.position) || !math::IsFinite(surface.normal) || !std::isfinite(surface.normal.LengthSq()) || surface.normal.LengthSq() < 0.000001f || !Range(surface.biomeDensity, 0, 1) || !Range(surface.waterDistance, 0, 1000000)) {
                    if (x >= profile.bounds.min.x && x < profile.bounds.max.x && z >= profile.bounds.min.z && z < profile.bounds.max.z) {
                        ++staged.stats.candidates;
                        ++staged.stats.noSurface;
                    }
                    continue;
                }
                const auto normal = surface.normal.Normalized();
                math::Vector3 position{x, surface.position.y, z};
                const auto authoredPosition = position - normal * Embedding(*rule, candidate);
                if (authoredPosition.x < profile.bounds.min.x || authoredPosition.x >= profile.bounds.max.x || authoredPosition.z < profile.bounds.min.z || authoredPosition.z >= profile.bounds.max.z) {
                    continue;
                }
                // 地表の条件 (群系・除外・水・高さ・傾斜) を判定し、棄却した理由ごとに数える。
                ++staged.stats.candidates;
                if (!rule->biome.empty() && surface.biome != rule->biome) {
                    reject(staged.stats.biomeRejected, "biome", *rule, candidate, position);
                    continue;
                }
                if (surface.excluded || exclusions.Contains(position)) {
                    reject(staged.stats.exclusionRejected, "exclusion", *rule, candidate, position);
                    continue;
                }
                if ((!rule->useWaterLevel && surface.water) || surface.waterDistance < rule->minWaterDistance || surface.waterDistance > rule->maxWaterDistance) {
                    reject(staged.stats.waterRejected, "water", *rule, candidate, position);
                    continue;
                }
                if (position.y < rule->minHeight || position.y > rule->maxHeight) {
                    reject(staged.stats.heightRejected, "height", *rule, candidate, position);
                    continue;
                }
                const float slope = math::ToDeg(std::acos(std::clamp(normal.y, -1.0f, 1.0f)));
                if (slope < rule->minSlope || slope > rule->maxSlope) {
                    reject(staged.stats.slopeRejected, "slope", *rule, candidate, position);
                    continue;
                }
                // 斜面の向き・素材の重み・パッチ・近傍・生息条件を判定する。
                float aspectWeight = 1.0f;
                if (filterAspect && slope >= rule->aspectMinSlope) {
                    const float horizontal = std::hypot(normal.x, normal.z);
                    if (horizontal > 0.000001f) {
                        // 上向き地形法線の水平投影は斜面の下り方向を指す。
                        /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/procedural-content-generation-framework-node-reference-in-unreal-engine Epic PCG Node Reference: Normal To Density.
                        const float dot = std::clamp((normal.x * aspectX + normal.z * aspectZ) / horizontal, -1.0f, 1.0f);
                        const float angle = math::ToDeg(std::acos(dot));
                        constexpr float ANGLE_ROUNDING_TOLERANCE = 0.0001f;
                        const float remainingAngle = rule->aspectHalfAngle - angle;
                        if (remainingAngle < -ANGLE_ROUNDING_TOLERANCE) {
                            reject(staged.stats.aspectRejected, "aspect", *rule, candidate, position);
                            continue;
                        }
                        aspectWeight = FadeFromEdge(remainingAngle > ANGLE_ROUNDING_TOLERANCE ? remainingAngle : 0.0f, rule->aspectFade);
                    }
                }
                const float material = MaterialWeight(surface, rule->includeMaterial, 1.0f);
                const float excludedMaterial = MaterialWeight(surface, rule->excludeMaterial, 0.0f);
                if (!Range(material, rule->minMaterialWeight, 1.0f) || !Range(excludedMaterial, 0.0f, 1.0f) || excludedMaterial >= rule->excludeMaterialWeight) {
                    reject(staged.stats.materialRejected, "material", *rule, candidate, position);
                    continue;
                }
                if (filterPatch) {
                    const float patch = Noise(patchSeed, x, z, rule->noiseScale);
                    if (patch < rule->minPatch || (rule->maxPatch < 1.0f && patch >= rule->maxPatch)) {
                        reject(staged.stats.patchRejected, "patch", *rule, candidate, position);
                        continue;
                    }
                }
                if (source != neighborSources.end()) {
                    const auto& index = source->second;
                    if (index.Near(position, rule->minNeighborDistance) || (rule->maxNeighborDistance > 0.0f && !index.Near(position, rule->maxNeighborDistance, true))) {
                        reject(staged.stats.neighborRejected, "neighbor", *rule, candidate, position);
                        continue;
                    }
                }
                if (needsHabitat && sampleHabitat) {
                    sampleHabitat(*rule, surface);
                }
                if (rule->useWaterLevel && !Range(surface.waterOffset, rule->minWaterOffset, rule->maxWaterOffset)) {
                    reject(staged.stats.waterLevelRejected, "waterLevel", *rule, candidate, position);
                    continue;
                }
                if ((rule->UsesNearRelief() && !Range(surface.nearRelief, rule->minNearRelief, rule->maxNearRelief)) || (rule->UsesFarRelief() && !Range(surface.farRelief, rule->minFarRelief, rule->maxFarRelief))) {
                    reject(staged.stats.reliefRejected, "relief", *rule, candidate, position);
                    continue;
                }
                // 水位や崖までの距離から、密度とサイズの補正量を求める。
                float habitatWeight = 1.0f;
                if (rule->useWaterLevel && rule->waterLevelFade > 0.0f) {
                    habitatWeight *= FadeFromEdge(surface.waterOffset - rule->minWaterOffset, rule->waterLevelFade) * FadeFromEdge(rule->maxWaterOffset - surface.waterOffset, rule->waterLevelFade);
                }
                float sizeMultiplier = 1.0f;
                if (rule->maxCliffDistance > 0.0f) {
                    if (!Range(surface.cliffDistance, 0.0f, rule->maxCliffDistance)) {
                        reject(staged.stats.cliffRejected, "cliff", *rule, candidate, position);
                        continue;
                    }
                    const float distance = surface.cliffDistance / rule->maxCliffDistance;
                    habitatWeight *= 1.0f - distance * distance * (3.0f - 2.0f * distance);
                    sizeMultiplier = std::lerp(1.0f, rule->cliffFarScale, distance);
                }
                /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/procedural-content-generation-framework-node-reference-in-unreal-engine Epic PCG Node Reference: Distance and Density Filter.
                if (rule->UsesPathBand()) {
                    if (surface.onPath || !Range(surface.pathDistance, rule->minPathDistance, rule->maxPathDistance)) {
                        reject(staged.stats.pathRejected, "path", *rule, candidate, position);
                        continue;
                    }
                    habitatWeight *= FadeFromEdge(surface.pathDistance - rule->minPathDistance, rule->pathFade);
                    if (rule->maxPathDistance < 1000000.0f) {
                        habitatWeight *= FadeFromEdge(rule->maxPathDistance - surface.pathDistance, rule->pathFade);
                    }
                }
                // 密度と偏りから採用確率を決め、保護位置・樹冠・間隔・競合との距離を判定する。
                const float clusterWeight = rule->clusterStrength == 0.0f ? 1.0f
                                                                          : std::lerp(1.0f, Noise(ruleSeed, x, z, rule->noiseScale), rule->clusterStrength);
                const float chance = rule->density * surface.biomeDensity * clusterWeight * WaterDensity(*rule, surface.waterDistance) * material * ReliefDensity(*rule, position.y, slope) * aspectWeight * habitatWeight;
                if (Unit(candidate, 3) >= chance) {
                    reject(staged.stats.densityRejected, "density", *rule, candidate, position);
                    continue;
                }
                if (protectedIndex.Near(position, rule->protectedDistance)) {
                    reject(staged.stats.protectedRejected, "protected", *rule, candidate, position);
                    continue;
                }
                /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/procedural-content-generation-framework-node-reference-in-unreal-engine Epic PCG Node Reference: Point Neighborhood.
                if (canopyGroup != canopy.end()) {
                    const int count = canopyGroup->second.CountNear(position, rule->canopyRadius, true, canopyStopAt, &remainingCanopyTests);
                    if (remainingCanopyTests == 0) {
                        return Fail(diagnostic, "PCG canopy distance test budget exceeded; narrow the region or canopy radius");
                    }
                    if (count < rule->minCanopyCount || (rule->maxCanopyCount >= 0 && count > rule->maxCanopyCount)) {
                        reject(staged.stats.canopyRejected, "canopy", *rule, candidate, position);
                        continue;
                    }
                }
                if (spacing.Near(position, spacing.size)) {
                    reject(staged.stats.spacingRejected, "spacing", *rule, candidate, position);
                    continue;
                }
                // 仮採用地点はセルごとの上限を適用する前に、排他円の全域を確保する。
                /// @see https://dev.epicgames.com/documentation/unreal-engine/open-world-tools-property-reference-in-unreal-engine Epic Open World Tools: Collision Radius and Overlap Priority.
                if (competitors != competition.end()) {
                    auto& index = competitors->second;
                    const float radius = CompetitionRadius(*rule, rule->scaleCompetitionRadius
                                                                      ? PlacementScale(*rule, candidate) * sizeMultiplier
                                                                      : 1.0f);
                    const bool overlaps = index.Near(position, radius, false, &remainingCompetitionTests);
                    if (remainingCompetitionTests == 0) {
                        return Fail(diagnostic, "PCG competition distance test budget exceeded; narrow the region or separate competition groups");
                    }
                    if (overlaps) {
                        reject(staged.stats.competitionRejected, "competition", *rule, candidate, position);
                        continue;
                    }
                    if (competitionSites == MAX_PCG_PLACEMENTS) {
                        return Fail(diagnostic, "PCG competition site reservation budget exceeded");
                    }
                    index.Insert(position, radius);
                    ++competitionSites;
                }
                if (spacing.size > 0.0f) {
                    if (spacingReservations == MAX_PCG_PLACEMENTS) {
                        return Fail(diagnostic, "PCG minimum spacing exceeded the site reservation budget: " + rule->key);
                    }
                    spacing.Insert(position);
                    ++spacingReservations;
                }
                // 採用が確定した候補を、セルごとの上限を考慮して順位つきで保持する。
                const PlacementCandidate placement{rule, {static_cast<int32_t>(ix), static_cast<int32_t>(iz)}, candidate, position, normal, sizeMultiplier};
                if (!profile.maxPlacementsPerCell) {
                    if (!emit(placement)) {
                        return false;
                    }
                    continue;
                }
                WorldCellId budgetCell;
                if (!TryLocateWorldCell(budgetGrid, authoredPosition, budgetCell)) {
                    return Fail(diagnostic, "PCG candidate has no valid placement budget cell");
                }
                const auto used = usedCellSlots.find(budgetCell);
                const auto remaining = profile.maxPlacementsPerCell - (used == usedCellSlots.end() ? 0 : used->second);
                if (remaining == 0) {
                    reject(staged.stats.cellBudgetRejected, "cellBudget", *rule, candidate, position);
                    continue;
                }
                auto& ranked = placementCells[budgetCell];
                const RankedPlacement next{Mix(candidate ^ PLACEMENT_BUDGET_STREAM), placement};
                if (ranked.size() < remaining) {
                    if (retainedPlacements >= profile.maxInstances) {
                        return Fail(diagnostic, "PCG instance budget exceeded; no partial result was published");
                    }
                    ranked.push_back(next);
                    std::push_heap(ranked.begin(), ranked.end(), PlacementRankLess);
                    ++retainedPlacements;
                } else {
                    if (PlacementRankLess(next, ranked.front())) {
                        std::pop_heap(ranked.begin(), ranked.end(), PlacementRankLess);
                        const auto& removed = ranked.back().candidate;
                        reject(staged.stats.cellBudgetRejected, "cellBudget", *removed.rule, removed.key, removed.groundPosition);
                        ranked.back() = next;
                        std::push_heap(ranked.begin(), ranked.end(), PlacementRankLess);
                    } else {
                        reject(staged.stats.cellBudgetRejected, "cellBudget", *rule, candidate, position);
                    }
                }
            }
        }
        return true;
    };
    // 段階ごとに規則を生成し、セルの上限を適用した配置を順位順に出力へ追加する。
    for (const auto& stage : stages) {
        for (const auto* rule : stage)
            if (!generateRule(rule)) {
                return false;
            }
        for (auto& [cell, ranked] : placementCells) {
            if (stages.size() > 1) {
                usedCellSlots[cell] += ranked.size();
            }
            // 後段で上限適用後に残った元の植生を確認できるように、順位順で出力する。
            std::sort_heap(ranked.begin(), ranked.end(), PlacementRankLess);
            for (const auto& placement : ranked)
                if (!emit(placement.candidate)) {
                    return false;
                }
        }
        placementCells.clear();
    }
    // グループを結果へ移し、統計と設定から再現性の確認用フィンガープリントを計算する。
    uint64_t fingerprint=ProfileHash(profile,rules);
    staged.groups.reserve(groups.size());
    for (auto& [key, output] : groups) {
        (void)key;
        auto& group = output.data;
        Hash(fingerprint, static_cast<uint32_t>(group.cell.x));
        Hash(fingerprint, static_cast<uint32_t>(group.cell.z));
        Hash(fingerprint, group.ruleKey);
        for(size_t i=0;i<group.placements.size();++i){const auto& placement=group.placements[i];Hash(fingerprint,group.candidateKeys[i]);Hash(fingerprint,placement.id);
            HashVector(fingerprint, placement.position);
            HashVector(fingerprint, placement.eulerRadians);
            HashVector(fingerprint, placement.scale);
        }
        staged.groups.push_back(std::move(group));
    }
    // 棄却数などの統計も、フィンガープリントへ混ぜる。
    Hash(fingerprint, staged.stats.candidates);
    Hash(fingerprint, staged.stats.noSurface);
    Hash(fingerprint, staged.stats.biomeRejected);
    Hash(fingerprint, staged.stats.densityRejected);
    Hash(fingerprint, staged.stats.heightRejected);
    Hash(fingerprint, staged.stats.slopeRejected);
    Hash(fingerprint, staged.stats.waterRejected);
    Hash(fingerprint, staged.stats.exclusionRejected);
    Hash(fingerprint, staged.stats.protectedRejected);
    if (profile.maxPlacementsPerCell) {
        Hash(fingerprint, staged.stats.cellBudgetRejected);
    }
    if (staged.stats.patchRejected) {
        Hash(fingerprint, "patchRejected");
        Hash(fingerprint, staged.stats.patchRejected);
    }
    if (staged.stats.neighborRejected) {
        Hash(fingerprint, "neighborRejected");
        Hash(fingerprint, staged.stats.neighborRejected);
    }
    if (staged.stats.spacingRejected) {
        Hash(fingerprint, "spacingRejected");
        Hash(fingerprint, staged.stats.spacingRejected);
    }
    if (staged.stats.materialRejected) {
        Hash(fingerprint, "materialRejected");
        Hash(fingerprint, staged.stats.materialRejected);
    }
    if (staged.stats.competitionRejected) {
        Hash(fingerprint, "competitionRejected");
        Hash(fingerprint, staged.stats.competitionRejected);
    }
    if (staged.stats.aspectRejected) {
        Hash(fingerprint, "aspectRejected");
        Hash(fingerprint, staged.stats.aspectRejected);
    }
    if (staged.stats.canopyRejected) {
        Hash(fingerprint, "canopyRejected");
        Hash(fingerprint, staged.stats.canopyRejected);
    }
    // 数えた配置の内訳を名前ごとにフィンガープリントへ混ぜる。
    for (const auto& [name, count] : std::array{
            std::pair{"waterLevelRejected", staged.stats.waterLevelRejected},
            std::pair{"reliefRejected", staged.stats.reliefRejected},
            std::pair{"cliffRejected", staged.stats.cliffRejected},
            std::pair{"pathRejected", staged.stats.pathRejected}}) {
        if (count) {
            Hash(fingerprint, name);
            Hash(fingerprint, count);
        }
    }
    // 診断を求められていれば、棄却したサンプルを順位順に並べて返す。
    if (diagnostics) {
        std::sort_heap(rejected.begin(), rejected.end(), rankLess);
        std::vector<WorldPcgRejectedSample> samples;
        samples.reserve(rejected.size());
        for (const auto& site : rejected) {
            samples.push_back({site.position, std::string(site.ruleKey), site.reason});
        }
        diagnostics->rejected = std::move(samples);
    }
    // フィンガープリントを 16 進文字列にして結果を確定する。
    std::ostringstream text;
    text << std::hex << fingerprint;
    staged.fingerprint = text.str();
    out = std::move(staged);
    diagnostic.clear();
    return true;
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
    // 必須の項目を取り出し、欠けていれば拒否する。途中で失敗しても out は変更しない。
    WorldPcgProfile staged;
    const auto key=parsed["key"].value<std::string>(),name=parsed["name"].value<std::string>(),seed=parsed["seed"].value<std::string>();
    const auto maxInstances=parsed["maxInstances"].value<int64_t>(),maxCandidates=parsed["maxCandidates"].value<int64_t>();
    const auto* grid = parsed["grid"].as_table();
    const auto* bounds = parsed["bounds"].as_table();
    const auto* rules = parsed["rules"].as_array();
    if(!key||!name||!seed||!maxInstances||!maxCandidates||!grid||!bounds||!rules||rules->empty()||rules->size()>256
        ||*maxInstances<1||*maxInstances>MAX_PCG_PLACEMENTS||*maxCandidates<1||*maxCandidates>10000000) {
        return Fail(diagnostic,"PCG profile fields are incomplete");
    }
    // 任意の項目 (道の素材・セルごとの配置上限) を読む。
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
    // seed は 64 ビット値を文字列で保存しているので整数へ戻す。
    const auto conversion=std::from_chars(seed->data(),seed->data()+seed->size(),staged.seed);
    if(conversion.ec!=std::errc{}||conversion.ptr!=seed->data()+seed->size()) {
        return Fail(diagnostic,"PCG seed is not an unsigned 64-bit decimal value");
    }
    // 基本の値と、格子・範囲を設定する。
    staged.key = *key;
    staged.name = *name;
    staged.maxInstances = static_cast<uint32_t>(*maxInstances);
    staged.maxCandidates = static_cast<uint64_t>(*maxCandidates);
    const auto cellSize=(*grid)["cellSize"].value<float>();
    if(!cellSize||!ReadVector((*grid)["origin"],staged.grid.origin)||!ReadBounds(*bounds,staged.bounds)) {
        return Fail(diagnostic,"PCG grid or bounds are incomplete");
    }
    staged.grid.cellSize=*cellSize;
    // 規則を 1 つずつ読み、条件の範囲や列挙値を検査しながら内部形式へ移す。
    for(const auto& node:*rules){
        const auto* row = node.as_table();
        if (!row) {
            return Fail(diagnostic, "PCG rule must be a table");
        }
        // 規則の必須項目を取り出し、欠けていれば拒否する。
        WorldPcgRule rule;
        const auto ruleKey=(*row)["key"].value<std::string>(),ruleName=(*row)["name"].value<std::string>(),biome=(*row)["biome"].value<std::string>(),prototype=(*row)["prototypeRef"].value<std::string>();
        const auto align = (*row)["alignToSurface"].value<bool>();
        const auto* parts = (*row)["parts"].as_array();
        const auto* lods = (*row)["lodHeights"].as_array();
        if(!ruleKey||!ruleName||!biome||!prototype||!align||!parts||parts->size()>64||!lods||lods->size()>4) {
            return Fail(diagnostic,"PCG rule fields are incomplete");
        }
        rule.key = *ruleKey;
        rule.name = *ruleName;
        rule.biome = *biome;
        rule.prototypeRef = *prototype;
        rule.alignToSurface = *align;
        rule.includeHlod = (*row)["includeHlod"].value_or(true);
        // 数値の項目を、範囲を確かめながら読む。
        for (const auto& [field, member] : RULE_NUMBERS) {
            const auto value = (*row)[field].value<float>();
            if (!value) {
                return Fail(diagnostic, "Missing PCG rule number: " + std::string(field));
            }
            rule.*member = *value;
        }
        for (const auto& [field, member, initial] : OPTIONAL_RULE_NUMBERS) {
            const auto fieldNode = (*row)[field];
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
        // 文字列の任意項目を読む。
        for (const auto& [field, member] : OPTIONAL_RULE_STRINGS) {
            const auto fieldNode = (*row)[field];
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
            const auto fieldNode = (*row)[field];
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
        // 真偽値や数値の任意項目 (水位・競合半径など) を、あれば型を確かめて読む。
        if (const auto fieldNode = (*row)["useWaterLevel"]; fieldNode) {
            const auto value = fieldNode.value<bool>();
            if (!value) {
                return Fail(diagnostic, "Invalid PCG useWaterLevel flag");
            }
            rule.useWaterLevel = *value;
        }
        if (const auto fieldNode = (*row)["alignDownslope"]; fieldNode) {
            const auto value = fieldNode.value_exact<bool>();
            if (!value) {
                return Fail(diagnostic, "Invalid PCG alignDownslope flag");
            }
            rule.alignDownslope = *value;
        }
        if (const auto fieldNode = (*row)["scaleCompetitionRadius"]; fieldNode) {
            const auto value = fieldNode.value_exact<bool>();
            if (!value) {
                return Fail(diagnostic, "Invalid PCG scaleCompetitionRadius flag");
            }
            rule.scaleCompetitionRadius = *value;
        }
        for(const auto& partNode:*parts){const auto* part=partNode.as_table();if(!part)return Fail(diagnostic,"PCG mesh part must be a table");
            const auto mesh = (*part)["mesh"].value<std::string>(), material = (*part)["material"].value<std::string>();
            const auto lod = (*part)["lod"].value<int64_t>();
            if (!mesh || !material || !lod || *lod < 0 || *lod > 3) {
                return Fail(diagnostic, "PCG mesh part fields are incomplete");
            }
            rule.parts.push_back({*mesh, *material, static_cast<uint32_t>(*lod)});
        }
        // LOD ごとの高さを読む。
        rule.lodHeights.clear();
        for (const auto& lod : *lods) {
            const auto value = lod.value<float>();
            if (!value) {
                return Fail(diagnostic, "PCG LOD height is not numeric");
            }
            rule.lodHeights.push_back(*value);
        }
        staged.rules.push_back(std::move(rule));
    }
    // 除外領域を読む。
    if(const auto* exclusions=parsed["exclusions"].as_array()){
        if(exclusions->size()>4096) {
            return Fail(diagnostic,"PCG exclusion budget exceeded");
        }
        for (const auto& node : *exclusions) {
            const auto* row = node.as_table();
            WorldCellBounds box;
            if (!row || !ReadBounds(*row, box)) {
                return Fail(diagnostic, "Invalid PCG exclusion bounds");
            }
            staged.exclusions.push_back(box);
        }
    }else return Fail(diagnostic,"PCG exclusions array is missing");
    // 読み込んだ内容全体を検査してから、結果を確定する。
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
