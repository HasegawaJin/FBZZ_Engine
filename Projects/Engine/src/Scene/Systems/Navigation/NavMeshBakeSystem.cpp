/// @file    NavMeshBakeSystem.cpp
/// @brief   ボクセル化 → 侵食 → 凸ポリゴン合成による NavMesh ベイクの実装。
/// @author  Hasegawa Jin
/// @date    2026-06-17
///
/// @note collectObjects == ThisObject は自身の TerrainComponent だけを、Volume は worldPosition
/// @note 中心の size ボックス内だけをベイクソースにする。パイプラインは Recast の rcConfig に
/// @note 対応: Voxelize (歩行可否判定) → Erode (agentRadius ぶん内側へ削る) → Triangulate →
/// @note Hertel-Mehlhorn 凸合成 → Polygon Mesh (NavMeshPolygon 構築 + Portal 接続)。
#include "Engine/Core/Concurrency/TaskSystem.hpp"
#include <Core/Util/Fnv1a.hpp>
#include "Engine/Scene/Systems/Navigation/NavMeshBakeSystem.hpp"
#include "Engine/Scene/Systems/Navigation/NavMeshQuery.hpp"
#include "Engine/Scene/ControlPoints/NavigationControlPoints.hpp"
#include "Engine/Core/Scheduler/SystemContext.hpp"
#include "Engine/Scene/Scene.hpp"
#include "Engine/Scene/GameObject.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshModifierComponent.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp"
#include "Engine/Scene/Components/Gameplay/TargetPointComponent.hpp"
#include "Engine/Scene/Components/Terrain/TerrainComponent.hpp"
#include "Engine/Scene/Components/Physics/ColliderComponent.hpp"
#include "Engine/Scene/Systems/Physics/ColliderSync.hpp"
#include "Engine/Scene/Systems/Transform/TransformSystem.hpp"
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <future>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::scene {

namespace {

constexpr float kPi        = 3.14159265358979323846f;
constexpr float kNoSurface = -1.0e30f;

math::Vector3 ComponentScale(const math::Vector3& a, const math::Vector3& b)
{
    return { a.x * b.x, a.y * b.y, a.z * b.z };
}

/// @name 障害物

struct Obstacle {
    bool             isBox = false;
    math::Vector3    boxCenter;
    math::Quaternion boxRotation;
    math::Vector3    boxHalfExtents;
    math::Vector3    aabbMin, aabbMax;
};

/// @brief Mesh/ConvexHull の physics::Collider を構築済みにする (障害物収集の前の同期段)。
/// @note physics::Collider は PhysicsSystem (RunMode::SimOnly) が構築する。Play していない状態で Bake すると
/// @note nullptr のままで障害物として無視されるため、ここで ColliderSync の構築を走らせ、停止中の Bake でも同じ結果にする。
/// @note 再構築の根拠は SyncMeshCollider / SyncConvexHullCollider の doc を参照。
void SyncObstacleColliders(Scene& scene, EntityID eid)
{
    GameObject* mutableGo = scene.GetGameObject(eid);
    if (!mutableGo) {
        return;
    }
    if (auto* meshCol = scene.GetComponent<MeshColliderComponent>(eid)) {
        SyncMeshCollider(*mutableGo, *meshCol);
    }
    if (auto* hullCol = scene.GetComponent<ConvexHullColliderComponent>(eid)) {
        SyncConvexHullCollider(*mutableGo, *hullCol);
    }
}

/// @pre Mesh/ConvexHull のコライダーは SyncObstacleColliders で同期済みであること。
bool TryGetObstacle(Scene& scene, EntityID eid, const GameObject& go, Obstacle& out)
{
    const math::Vector3&    p   = go.transform.worldPosition;
    const math::Quaternion& rot = go.transform.worldRotation;
    const math::Vector3&    s   = go.transform.worldScale;

    if (auto* box = scene.GetComponent<BoxColliderComponent>(eid)) {
        if (!box->enabled) {
            return false;
        }
        out.isBox          = true;
        out.boxCenter      = p + rot * ComponentScale(box->center, s);
        out.boxRotation    = rot;
        out.boxHalfExtents = { box->size.x * 0.5f * s.x,
                               box->size.y * 0.5f * s.y,
                               box->size.z * 0.5f * s.z };
        return true;
    }
    // Mesh/ConvexHull の physics::Collider は SyncObstacleColliders (Update の収集前) が構築済み。
    ColliderComponent* col = scene.GetComponent<SphereColliderComponent>(eid);
    if (!col) {
        col = scene.GetComponent<CapsuleColliderComponent>(eid);
    }
    if (!col) {
        col = scene.GetComponent<CylinderColliderComponent>(eid);
    }
    if (!col) {
        col = scene.GetComponent<AabbColliderComponent>(eid);
    }
    if (!col) {
        col = scene.GetComponent<MeshColliderComponent>(eid);
    }
    if (!col) {
        col = scene.GetComponent<ConvexHullColliderComponent>(eid);
    }
    if (!col || !col->enabled || !col->collider) {
        return false;
    }

    col->collider->Update(p + rot * ComponentScale(col->center, s), rot);
    const physics::AABB aabb = col->collider->GetAABB();
    out.isBox   = false;
    out.aabbMin = aabb.min;
    out.aabbMax = aabb.max;
    return true;
}

bool PointInObstacle(const math::Vector3& point, const Obstacle& obs)
{
    if (obs.isBox) {
        const math::Vector3 local = obs.boxRotation.Inverse() * (point - obs.boxCenter);
        return std::abs(local.x) <= obs.boxHalfExtents.x &&
               std::abs(local.y) <= obs.boxHalfExtents.y &&
               std::abs(local.z) <= obs.boxHalfExtents.z;
    }
    return point.x >= obs.aabbMin.x && point.x <= obs.aabbMax.x &&
           point.y >= obs.aabbMin.y && point.y <= obs.aabbMax.y &&
           point.z >= obs.aabbMin.z && point.z <= obs.aabbMax.z;
}

/// @name 歩行可能な面

struct WalkableSurface {
    math::Vector3    center;
    math::Quaternion rotation;
    math::Vector3    halfExtents;

    float TopY() const { return center.y + halfExtents.y; }

    bool ContainsXZ(float wx, float wz) const {
        const math::Vector3 local =
            rotation.Inverse() * (math::Vector3(wx, center.y, wz) - center);
        return std::abs(local.x) <= halfExtents.x && std::abs(local.z) <= halfExtents.z;
    }
};

bool TryGetWalkableSurface(Scene& scene, EntityID eid, const GameObject& go, WalkableSurface& out)
{
    const math::Vector3&    p   = go.transform.worldPosition;
    const math::Quaternion& rot = go.transform.worldRotation;
    const math::Vector3&    s   = go.transform.worldScale;

    if (auto* box = scene.GetComponent<BoxColliderComponent>(eid)) {
        if (!box->enabled) {
            return false;
        }
        out.center      = p + rot * ComponentScale(box->center, s);
        out.rotation    = rot;
        out.halfExtents = { box->size.x * 0.5f * s.x,
                            box->size.y * 0.5f * s.y,
                            box->size.z * 0.5f * s.z };
        return true;
    }
    if (auto* aabb = scene.GetComponent<AabbColliderComponent>(eid)) {
        if (!aabb->enabled) {
            return false;
        }
        out.center      = p + ComponentScale(aabb->center, s);
        out.rotation    = math::Quaternion::Identity();
        out.halfExtents = { aabb->size.x * 0.5f * s.x,
                            aabb->size.y * 0.5f * s.y,
                            aabb->size.z * 0.5f * s.z };
        return true;
    }
    return false;
}

/// @name Terrain 高さサンプリング

/// @brief バックグラウンドスレッドに渡すための自己完結 Terrain データ (TerrainComponent から複製し参照を持たない)。
struct TerrainBakeData {
    std::vector<float> heightData;
    std::vector<std::uint8_t> holeData;  ///< セル単位の穴。空 = 穴なし (大きさはセル数と一致するときだけ複製)
    int           columns  = 0;
    int           rows     = 0;
    float         cellSize = 1.0f;
    float         maxHeight = 1.0f;
    math::Vector3 origin{};

    float SampleH(int x, int z) const {
        x = std::clamp(x, 0, columns - 1);
        z = std::clamp(z, 0, rows    - 1);
        return heightData[static_cast<size_t>(z) * static_cast<size_t>(columns) + x] * maxHeight;
    }
    math::Vector3 ComputeNormal(int x, int z) const {
        const float dhdx = (SampleH(x+1,z) - SampleH(x-1,z)) / (2.0f * cellSize);
        const float dhdz = (SampleH(x,z+1) - SampleH(x,z-1)) / (2.0f * cellSize);
        return math::Vector3{-dhdx, 1.0f, -dhdz}.Normalized();
    }
    float GetHeightAt(float lx, float lz) const {
        if (heightData.empty()) {
            return 0.0f;
        }
        const float gx = std::clamp(lx / cellSize, 0.0f, float(columns - 1));
        const float gz = std::clamp(lz / cellSize, 0.0f, float(rows    - 1));
        const int   x0 = std::clamp(int(gx), 0, columns - 2);
        const int   z0 = std::clamp(int(gz), 0, rows    - 2);
        const float fx = gx - x0, fz = gz - z0;
        if (fx + fz <= 1.0f) {
            return SampleH(x0,z0) + fx*(SampleH(x0+1,z0)-SampleH(x0,z0)) + fz*(SampleH(x0,z0+1)-SampleH(x0,z0));
        }
        return SampleH(x0+1,z0)*(1.0f-fz) + SampleH(x0,z0+1)*(1.0f-fx) + SampleH(x0+1,z0+1)*(fx+fz-1.0f);
    }
    math::Vector3 GetNormalAt(float lx, float lz) const {
        if (heightData.empty()) {
            return {0.0f, 1.0f, 0.0f};
        }
        const int   x0 = std::clamp(int(lx / cellSize), 0, columns - 2);
        const int   z0 = std::clamp(int(lz / cellSize), 0, rows    - 2);
        const float fx = lx / cellSize - x0, fz = lz / cellSize - z0;
        const auto  n00 = ComputeNormal(x0,   z0);
        const auto  n10 = ComputeNormal(x0+1, z0);
        const auto  n01 = ComputeNormal(x0,   z0+1);
        const auto  n11 = ComputeNormal(x0+1, z0+1);
        return math::Vector3{
            n00.x*(1-fx)*(1-fz)+n10.x*fx*(1-fz)+n01.x*(1-fx)*fz+n11.x*fx*fz,
            n00.y*(1-fx)*(1-fz)+n10.y*fx*(1-fz)+n01.y*(1-fx)*fz+n11.y*fx*fz,
            n00.z*(1-fx)*(1-fz)+n10.z*fx*(1-fz)+n01.z*(1-fx)*fz+n11.z*fx*fz,
        }.Normalized();
    }
    /// @return 局所座標が穴セルに入っていれば true。地形の外と穴なしは false。
    bool IsHoleAtLocal(float lx, float lz) const {
        if (holeData.empty() || cellSize <= 0.0f || lx < 0.0f || lz < 0.0f) {
            return false;
        }
        const int cx = static_cast<int>(lx / cellSize);
        const int cz = static_cast<int>(lz / cellSize);
        if (cx >= columns - 1 || cz >= rows - 1) {
            return false;
        }
        return holeData[static_cast<size_t>(cz) * static_cast<size_t>(columns - 1) + static_cast<size_t>(cx)] != 0;
    }
};

/// @brief 地形の局所 XZ 範囲内なら高さを返す。
/// @return 範囲外と穴セルは kNoSurface。
/// @see Docs/design/terrain-layers.md §4 穴
float SampleTerrainHeight(const TerrainBakeData& td, float wx, float wz)
{
    const float localX = wx - td.origin.x;
    const float localZ = wz - td.origin.z;
    const float maxX   = static_cast<float>(td.columns - 1) * td.cellSize;
    const float maxZ   = static_cast<float>(td.rows    - 1) * td.cellSize;
    if (localX < 0.0f || localX > maxX || localZ < 0.0f || localZ > maxZ) {
        return kNoSurface;
    }
    if (td.IsHoleAtLocal(localX, localZ)) {
        return kNoSurface;
    }
    return td.GetHeightAt(localX, localZ) + td.origin.y;
}

/// @brief 複数 Terrain の最大高さを返す（上側の面を優先）。
float SampleAllTerrainsHeight(const std::vector<TerrainBakeData>& terrains, float wx, float wz)
{
    float best = kNoSurface;
    for (const auto& td : terrains) {
        const float h = SampleTerrainHeight(td, wx, wz);
        if (h > best) {
            best = h;
        }
    }
    return best;
}

/// @name Bake 入力データ（スレッドに移管するためにコピーして使う）

struct BakeInput {
    NavMeshCollectObjects       collectObjects = NavMeshCollectObjects::ThisObject;
    math::Vector3               volumeCenter{};
    math::Vector3               volumeSize{};
    float                       cellSize         = 1.0f;
    float                       maxSlopeAngleDeg = 45.0f;
    float                       agentRadius      = 0.4f;
    float                       agentHeight      = 2.0f;
    float                       maxClimb         = 0.4f;
    std::vector<TerrainBakeData> terrains;
    std::vector<WalkableSurface> walkableSurfs;
    std::vector<Obstacle>        obstacles;
};

/// @name Hertel-Mehlhorn 用作業ポリゴン

struct WorkPoly {
    std::vector<math::Vector3> verts;
    std::vector<int>           neighbors;
    bool                       alive = false;
};

float TriArea2(const math::Vector3& a, const math::Vector3& b, const math::Vector3& c)
{
    return (b.x - a.x) * (c.z - a.z) - (c.x - a.x) * (b.z - a.z);
}

bool NearlyEqualXZ(const math::Vector3& a, const math::Vector3& b)
{
    constexpr float kEps = 0.001f;
    return std::abs(a.x - b.x) < kEps && std::abs(a.z - b.z) < kEps;
}

bool IsConvexCCW(const std::vector<math::Vector3>& v)
{
    const size_t n = v.size();
    if (n < 3) {
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        const auto& a = v[(i + n - 1) % n];
        const auto& b = v[i];
        const auto& c = v[(i + 1) % n];
        if (TriArea2(a, b, c) < -1e-4f) {
            return false;
        }
    }
    return true;
}

bool TryMergeConvex(const WorkPoly& A, int ei, const WorkPoly& B, int ej,
                    std::vector<math::Vector3>& outVerts, std::vector<int>& outNeighbors)
{
    const int na = static_cast<int>(A.verts.size());
    const int nb = static_cast<int>(B.verts.size());

    outVerts.clear();
    for (int k = 0; k < na; ++k) {
        outVerts.push_back(A.verts[static_cast<size_t>((ei + 1 + k) % na)]);
    }
    for (int k = 2; k < nb; ++k) {
        outVerts.push_back(B.verts[static_cast<size_t>((ej + k) % nb)]);
    }

    if (!IsConvexCCW(outVerts)) {
        return false;
    }

    outNeighbors.clear();
    for (int k = 0; k < na - 1; ++k) {
        outNeighbors.push_back(A.neighbors[static_cast<size_t>((ei + 1 + k) % na)]);
    }
    for (int k = 0; k < nb - 1; ++k) {
        outNeighbors.push_back(B.neighbors[static_cast<size_t>((ej + 1 + k) % nb)]);
    }
    return true;
}

/// @name AllSceneObjects バウンド自動計算

struct AutoBounds {
    math::Vector3 mn = {  1e30f,  1e30f,  1e30f };
    math::Vector3 mx = { -1e30f, -1e30f, -1e30f };
    bool valid = false;

    void Expand(const math::Vector3& p)
    {
        mn.x = std::min(mn.x, p.x);
        mx.x = std::max(mx.x, p.x);
        mn.y = std::min(mn.y, p.y);
        mx.y = std::max(mx.y, p.y);
        mn.z = std::min(mn.z, p.z);
        mx.z = std::max(mx.z, p.z);
        valid = true;
    }
};

/// @brief 入力範囲を呼び出し元スレッドで処理する。
/// @note ベイク本体は共有プールのワーカーで実行されるため、内側から同じプールへ投入して待つと全ワーカーが塞がる。
/// 名前の通り、呼び出し元のスレッドで順に回す普通の for ループで、並列には動かない (以前は ParallelFor という紛らわしい名前だった)。
/// 理由: ベイク全体 (RunNavMeshBake) がすでに TaskSystem のワーカー 1 本の上で動いている。その内側から同じプールへ更にタスクを投入して完了を待つと、
/// 全ワーカーが「内側のタスクの完了を待つ外側のタスク」で埋まり、内側のタスクを実行できるワーカーが 1 本も残らず、全員が永遠に待つ (デッドロック: 誰も進めない状態) 恐れがある。
/// 並列化し直すなら、ワーカーの中で待たずに済む構造 (完了待ちの間に自分で別タスクを実行する、など) が要る。
/// 各呼び出し fn(i) は互いに独立した行を書く作りなので、将来並列化してもデータ競合 (同じメモリへの同期なしの書き込み) は起きにくい。
template<class Fn>
void ForEachIndexSerially(int count, Fn fn)
{
    for (int i = 0; i < count; ++i) {
        fn(i);
    }
}

} // namespace

/// @name バックグラウンド Bake 関数
/// @note BakeInput のコピーだけを使い、シーンのいかなるポインタにも触れない純粋な計算関数。
/// @note TaskSystem のワーカーから呼ばれる (旧記述の std::async ではない)。
/// 実際の呼び出し元は TaskSystem のワーカー (SubmitBake の TaskSystem::Submit)。std::async ではない。メインスレッドとは別スレッドで走る。
/// 共有するデータは 2 つだけ: (1) 入力 BakeInput (値で move してもらうのでワーカーが単独で所有する)、(2) 進捗を書く std::atomic<float> (メインスレッドが読む)。
/// シーンのオブジェクトへのポインターや参照を持ち込まないので、ワーカーが走る間にメインスレッドがシーンを書き換えても競合しない。

namespace {

constexpr uint8_t kWalkable = static_cast<uint8_t>(NavMeshBakeCell::Walkable);

/// ベイクの進捗を共有する窓口。ポインタが null なら何もしない。
struct BakeProgress {
    std::atomic<float>* target = nullptr; ///< 書き込み先。UI が読む。
    /// target は SubmitBake が作る shared_ptr<atomic<float>> の中身を指す。実体はジョブ (BakeJob::progress) とワーカーのラムダの両方が shared_ptr で持つので、
    /// メインスレッドがジョブを破棄しても、ワーカーが走っている間は実体が生きている (書き込み先が消えて壊れることは無い)。

    /// @brief 進捗 (0..1) を書き込む。
    void Set(float v) const
    {
        if (target) {
            // 呼ばれるスレッド: ベイクを実行する TaskSystem のワーカー。進捗はメインスレッドが表示のためだけに読む値で、
            // 「この値を見たなら、その前の結果の書き込みも見える」という保証 (acquire / release の対) は要らない。
            // 結果は future 側の同期 (get) が保証するので、ここは原子性だけで足りる relaxed を選んだ。読む側の遅れや古い値は、表示が少し遅れるだけで害が無い。
            // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
            target->store(v, std::memory_order_relaxed);
        }
    }
};

/// ベイク範囲のワールド空間 AABB。
struct BakeBounds {
    math::Vector3 min; ///< 最小点。
    math::Vector3 max; ///< 最大点。
};

/// ベイクの格子。角の高さとセルの状態を持つ。
struct BakeGrid {
    math::Vector3 boundsMin; ///< 格子の原点 (ワールド空間)。
    math::Vector3 boundsMax; ///< 格子の最大点 (ワールド空間)。
    float cellSize = 1.0f; ///< セル幅 [m]。
    int gridW = 1; ///< X 方向のセル数。
    int gridD = 1; ///< Z 方向のセル数。
    int cornerCols = 2; ///< X 方向の角の数。
    std::vector<float> cornerHeight; ///< 角の高さ。面が無い角は kNoSurface。
    /// Walkable modifier に持ち上げられた角。段差判定を「箱の縁をまたぐセル」だけに絞るのに使う。
    std::vector<uint8_t> cornerRaised;
    std::vector<uint8_t> cellState; ///< セルの状態 (NavMeshBakeCell)。

    /// @brief 範囲と寸法から格子の大きさだけを決める (配列は確保しない)。
    BakeGrid(const BakeBounds& bounds, float cell)
        : boundsMin(bounds.min), boundsMax(bounds.max), cellSize(cell)
    {
        gridW      = std::max(1, static_cast<int>((boundsMax.x - boundsMin.x) / cellSize));
        gridD      = std::max(1, static_cast<int>((boundsMax.z - boundsMin.z) / cellSize));
        cornerCols = gridW + 1;
    }

    /// @brief セル数 (幅 x 奥行き)。
    int64_t CellCount() const { return static_cast<int64_t>(gridW) * gridD; }
    /// @brief 配列を確保する。
    void Allocate()
    {
        cornerHeight.assign(static_cast<size_t>(cornerCols) * (gridD + 1), kNoSurface);
        cornerRaised.assign(cornerHeight.size(), 0);
        cellState.assign(static_cast<size_t>(gridW) * gridD, static_cast<uint8_t>(NavMeshBakeCell::NoSurface));
    }
    /// @brief 角の添字。
    size_t CornerIndex(int cx, int cz) const { return static_cast<size_t>(cz) * cornerCols + cx; }
    /// @brief セルの添字。
    size_t CellIndex(int x, int z) const { return static_cast<size_t>(z) * gridW + x; }
    /// @brief 角の高さ。
    float CornerH(int cx, int cz) const { return cornerHeight[CornerIndex(cx, cz)]; }
    /// @brief 角のワールド座標。
    math::Vector3 CornerPos(int cx, int cz) const
    {
        return math::Vector3{ boundsMin.x + cx * cellSize, CornerH(cx, cz), boundsMin.z + cz * cellSize };
    }
    /// @brief 格子内で、かつ歩行可能なセルか。
    bool CellWalkable(int x, int z) const
    {
        return x >= 0 && x < gridW && z >= 0 && z < gridD
            && cellState[CellIndex(x, z)] == kWalkable;
    }
};

/// セルの 4 隅の高さの集計。
struct CellCorners {
    float min = 1e30f; ///< 有効な角の最小高さ。
    float max = -1e30f; ///< 有効な角の最大高さ。
    float sum = 0.0f; ///< 有効な角の高さの合計。
    int count = 0; ///< 有効な角の数。
    bool anyRaised = false; ///< Walkable modifier に持ち上げられた角があるか。
};

/// @brief ThisObject は地形と歩行可能面の AABB (余白付き)、Volume は箱をベイク範囲にする。
/// @return 範囲を決められなければ false。そのとき failReason に理由を書く。
bool ComputeBakeBounds(const BakeInput& inp, BakeBounds& bounds, std::string& failReason)
{
    if (inp.collectObjects != NavMeshCollectObjects::ThisObject) {
        bounds.min = inp.volumeCenter - inp.volumeSize * 0.5f;
        bounds.max = inp.volumeCenter + inp.volumeSize * 0.5f;
        return true;
    }
    AutoBounds ab;
    for (const auto& td : inp.terrains) {
        const float w = static_cast<float>(td.columns - 1) * td.cellSize;
        const float d = static_cast<float>(td.rows    - 1) * td.cellSize;
        ab.Expand({ td.origin.x,     td.origin.y,              td.origin.z });
        ab.Expand({ td.origin.x + w, td.origin.y + td.maxHeight, td.origin.z + d });
    }
    for (const auto& surf : inp.walkableSurfs) {
        ab.Expand(surf.center - surf.halfExtents);
        ab.Expand(surf.center + surf.halfExtents);
    }
    if (!ab.valid) {
        failReason = "Could not determine the bake source bounds. Check the Terrain resolution and "
                     "the NavMesh Modifier size.";
        return false;
    }
    constexpr float kXZMargin = 0.5f;
    bounds.min = { ab.mn.x - kXZMargin, ab.mn.y - 1.0f,                       ab.mn.z - kXZMargin };
    bounds.max = { ab.mx.x + kXZMargin, ab.mx.y + inp.agentHeight + 1.0f, ab.mx.z + kXZMargin };
    return true;
}

/// @brief 各角に Terrain の高さを書く。
void SampleTerrainCorners(const BakeInput& inp, BakeGrid& g)
{
    ForEachIndexSerially(g.gridD + 1, [&](int cz) {
        for (int cx = 0; cx <= g.gridW; ++cx) {
            const float wx = g.boundsMin.x + cx * g.cellSize;
            const float wz = g.boundsMin.z + cz * g.cellSize;
            const float h  = SampleAllTerrainsHeight(inp.terrains, wx, wz);
            if (h > kNoSurface + 1.0f) {
                g.cornerHeight[g.CornerIndex(cx, cz)] = h;
            }
        }
    });
}

/// @brief Walkable modifier の上面で角を持ち上げ、持ち上げた角に印を付ける。
void RaiseCornersByWalkables(const BakeInput& inp, BakeGrid& g)
{
    ForEachIndexSerially(g.gridD + 1, [&](int cz) {
        for (int cx = 0; cx <= g.gridW; ++cx) {
            const float wx = g.boundsMin.x + cx * g.cellSize;
            const float wz = g.boundsMin.z + cz * g.cellSize;
            const size_t ci = g.CornerIndex(cx, cz);
            float& h = g.cornerHeight[ci];
            for (const auto& surf : inp.walkableSurfs) {
                if (!surf.ContainsXZ(wx, wz)) {
                    continue;
                }
                const float topY = surf.TopY();
                if (topY > h) {
                    h = topY;
                    g.cornerRaised[ci] = 1;
                }
            }
        }
    });
}

/// @brief セルの 4 隅のうち面がある角の高さを集計する。
CellCorners GatherCellCorners(const BakeGrid& g, int ix, int iz)
{
    CellCorners cc;
    for (int dz = 0; dz <= 1; ++dz) for (int dx = 0; dx <= 1; ++dx) {
        const size_t ci = g.CornerIndex(ix + dx, iz + dz);
        const float  h  = g.cornerHeight[ci];
        if (h <= kNoSurface + 1.0f) {
            continue;
        }
        cc.min  = std::min(cc.min, h);
        cc.max  = std::max(cc.max, h);
        cc.sum += h;
        ++cc.count;
        if (g.cornerRaised[ci]) {
            cc.anyRaised = true;
        }
    }
    return cc;
}

/// @brief セル中心が歩行可能面の内側なら Walkable、Terrain なら傾斜で Walkable / TooSteep、面が無ければ NoSurface。
NavMeshBakeCell BaseCellState(const BakeInput& inp, float maxSlopeCos, float worldX, float worldZ)
{
    for (const auto& surf : inp.walkableSurfs) {
        if (surf.ContainsXZ(worldX, worldZ)) {
            return NavMeshBakeCell::Walkable;
        }
    }
    for (const auto& td : inp.terrains) {
        if (SampleTerrainHeight(td, worldX, worldZ) <= kNoSurface + 1.0f) {
            continue;
        }
        const math::Vector3 n = td.GetNormalAt(worldX - td.origin.x, worldZ - td.origin.z);
        return (math::Vector3::Dot(n, math::Vector3::UP) >= maxSlopeCos)
             ? NavMeshBakeCell::Walkable
             : NavMeshBakeCell::TooSteep;
    }
    return NavMeshBakeCell::NoSurface;
}

/// @brief 点が障害物のどれかに入っているか。
bool InsideAnyObstacle(const std::vector<Obstacle>& obstacles, const math::Vector3& point)
{
    for (const auto& obs : obstacles) {
        if (PointInObstacle(point, obs)) {
            return true;
        }
    }
    return false;
}

/// @brief 1 セルの状態 (面・傾斜・段差・障害物) を決めて書き込む。
void ClassifyCell(const BakeInput& inp, BakeGrid& g, float maxSlopeCos, int ix, int iz)
{
    const CellCorners cc = GatherCellCorners(g, ix, iz);
    if (cc.count == 0) {
        return;
    }
    const float maxClimb = std::max(0.0f, inp.maxClimb);
    const float worldX = g.boundsMin.x + (ix + 0.5f) * g.cellSize;
    const float worldZ = g.boundsMin.z + (iz + 0.5f) * g.cellSize;

    NavMeshBakeCell state = BaseCellState(inp, maxSlopeCos, worldX, worldZ);

    // 段差判定は Walkable modifier の縁だけに掛ける。連続した Terrain では隣り合う
    // セルが同じ角を共有し段差が生まれず、坂の登れなさは maxSlopeAngleDeg が
    // 受け持つ。全セルへ掛けると同じ性質を 2 設定が別々に決め、45 度許可の坂が
    // maxClimb で先に落ちる。
    if (state == NavMeshBakeCell::Walkable && cc.anyRaised && maxClimb > 0.0f
     && cc.max - cc.min > maxClimb) {
        state = NavMeshBakeCell::TooHighStep;
    }

    if (state == NavMeshBakeCell::Walkable && !inp.obstacles.empty()) {
        // 有効な角だけで平均する。面の縁では kNoSurface (-1e30) が混ざり、
        // 4 で割った高さが -2.5e29 になって障害物判定が常に外れていた。
        const math::Vector3 wp = { worldX, cc.sum / static_cast<float>(cc.count), worldZ };
        if (InsideAnyObstacle(inp.obstacles, wp)) {
            state = NavMeshBakeCell::Obstructed;
        }
    }

    g.cellState[g.CellIndex(ix, iz)] = static_cast<uint8_t>(state);
}

/// @brief 全セルを分類する。
void ClassifyCells(const BakeInput& inp, BakeGrid& g)
{
    const float maxSlopeCos = std::cos(inp.maxSlopeAngleDeg * (kPi / 180.0f));
    ForEachIndexSerially(g.gridD, [&](int iz) {
        for (int ix = 0; ix < g.gridW; ++ix) {
            ClassifyCell(inp, g, maxSlopeCos, ix, iz);
        }
    });
}

/// @brief 歩行可能セルのうち面が欠けた角 (1〜3 個) に、有効な角の平均高さを補う。
void FillPartialCornerHeights(BakeGrid& g)
{
    for (int iz = 0; iz < g.gridD; ++iz) {
        for (int ix = 0; ix < g.gridW; ++ix) {
            if (g.cellState[g.CellIndex(ix, iz)] != kWalkable) {
                continue;
            }
            float sum = 0.0f;
            int cnt = 0;
            for (int dz = 0; dz <= 1; ++dz) for (int dx = 0; dx <= 1; ++dx) {
                const float h = g.CornerH(ix + dx, iz + dz);
                if (h > kNoSurface + 1.0f) {
                    sum += h;
                    ++cnt;
                }
            }
            if (cnt == 0 || cnt == 4) {
                continue;
            }
            const float avg = sum / static_cast<float>(cnt);
            for (int dz = 0; dz <= 1; ++dz) for (int dx = 0; dx <= 1; ++dx) {
                float& h = g.cornerHeight[g.CornerIndex(ix + dx, iz + dz)];
                if (h <= kNoSurface + 1.0f) {
                    h = avg;
                }
            }
        }
    }
}

constexpr uint16_t kErodeFar = 0xFFFF; ///< 距離場の初期値。

/// @brief 非歩行セルと、非歩行セルに隣り合う歩行セルを距離 0 にした距離場を作る。
/// @note 格子の外を歩行可能扱いにする。ThisObject では外周 1 マスぶんが NoSurface なので
/// 面の縁は正しく削れるが、Volume では箱が地形の途中を切っているだけなので、
/// 境界から削ると存在しない壁ぞいの隙間が空く。
std::vector<uint16_t> SeedErosionDistance(const BakeGrid& g)
{
    std::vector<uint16_t> dist(g.cellState.size(), kErodeFar);
    const auto seedNeighbor = [&](int x, int z) {
        if (x < 0 || x >= g.gridW || z < 0 || z >= g.gridD) {
            return false;
        }
        return g.cellState[g.CellIndex(x, z)] != kWalkable;
    };
    for (int z = 0; z < g.gridD; ++z) {
        for (int x = 0; x < g.gridW; ++x) {
            const size_t i = g.CellIndex(x, z);
            if (g.cellState[i] != kWalkable) {
                dist[i] = 0;
                continue;
            }
            if (seedNeighbor(x - 1, z) || seedNeighbor(x + 1, z)
             || seedNeighbor(x, z - 1) || seedNeighbor(x, z + 1)) {
                dist[i] = 0;
            }
        }
    }
    return dist;
}

/// @brief チャンファー距離 (直交 2 / 斜め 3) を前方・後方の 2 パスで伝播する。
void PropagateErosionDistance(const BakeGrid& g, std::vector<uint16_t>& dist)
{
    const auto relax = [&](size_t self, int nx, int nz, int cost) {
        if (nx < 0 || nx >= g.gridW || nz < 0 || nz >= g.gridD) {
            return;
        }
        const int nd = dist[g.CellIndex(nx, nz)] + cost;
        if (nd < dist[self]) {
            dist[self] = static_cast<uint16_t>(nd);
        }
    };
    for (int z = 0; z < g.gridD; ++z) for (int x = 0; x < g.gridW; ++x) {
        const size_t i = g.CellIndex(x, z);
        relax(i, x - 1, z, 2);
        relax(i, x - 1, z - 1, 3);
        relax(i, x, z - 1, 2);
        relax(i, x + 1, z - 1, 3);
    }
    for (int z = g.gridD - 1; z >= 0; --z) for (int x = g.gridW - 1; x >= 0; --x) {
        const size_t i = g.CellIndex(x, z);
        relax(i, x + 1, z, 2);
        relax(i, x + 1, z + 1, 3);
        relax(i, x, z + 1, 2);
        relax(i, x - 1, z + 1, 3);
    }
}

/// @brief Erode (Recast の rcErodeWalkableArea 相当)。
/// @note 非歩行セルからのチャンファー距離場を作り、agentRadius に満たないセルを落とす。
/// 距離の単位は 1 セル = 2 で、直交 2 / 斜め 3 (Recast と同じ整数近似)。
/// @see https://github.com/recastnavigation/recastnavigation/blob/main/Recast/Source/RecastArea.cpp rcErodeWalkableArea
void ErodeWalkableCells(const BakeInput& inp, BakeGrid& g)
{
    const uint16_t erodeThreshold =
        static_cast<uint16_t>((std::max(0.0f, inp.agentRadius) / g.cellSize) * 2.0f);
    if (erodeThreshold == 0) {
        return;
    }
    std::vector<uint16_t> dist = SeedErosionDistance(g);
    PropagateErosionDistance(g, dist);
    for (size_t i = 0; i < g.cellState.size(); ++i) {
        if (g.cellState[i] == kWalkable && dist[i] < erodeThreshold) {
            g.cellState[i] = static_cast<uint8_t>(NavMeshBakeCell::Eroded);
        }
    }
}

/// @brief 格子の寸法と、セル状態ごとの個数を統計へ書き、小さい格子ならデバッグ表示用の複製も作る。
void RecordGridResult(const BakeGrid& g, NavMeshBakeResult& result)
{
    result.stats.cellsX    = g.gridW;
    result.stats.cellsZ    = g.gridD;
    result.stats.boundsMin = g.boundsMin;
    result.stats.boundsMax = g.boundsMax;
    for (uint8_t s : g.cellState) {
        switch (static_cast<NavMeshBakeCell>(s)) {
        case NavMeshBakeCell::Walkable:
            ++result.stats.walkableCells;
            break;
        case NavMeshBakeCell::TooSteep:
            ++result.stats.steepCells;
            break;
        case NavMeshBakeCell::TooHighStep:
            ++result.stats.stepCells;
            break;
        case NavMeshBakeCell::Obstructed:
            ++result.stats.obstructedCells;
            break;
        case NavMeshBakeCell::Eroded:
            ++result.stats.erodedCells;
            break;
        default:
            break;
        }
    }
    if (g.CellCount() <= NavMeshBakeDebugGrid::kMaxDebugCells) {
        result.debug.columns       = g.gridW;
        result.debug.rows          = g.gridD;
        result.debug.cellSize      = g.cellSize;
        result.debug.origin        = g.boundsMin;
        result.debug.cells         = g.cellState;
        result.debug.cornerHeights = g.cornerHeight;
    }
}

/// @brief 歩行可能な 1 セルを 2 枚の三角形にして隣接を結ぶ。
/// @note TerrainRenderSystem と同じ対角線 (br→tl) で分割し、NavMesh 面の補間高さを
/// Terrain 描画面と一致させる。旧実装 (bl→tr 対角) は分割が異なるため、
/// 「谷型」地形で NavMesh 面が Terrain 面より大幅に低くなり、エージェントが
/// 地面の裏にスナップされるバグがあった。
void BuildCellTriangles(const BakeGrid& g, std::vector<WorkPoly>& polys, int ix, int iz)
{
    const math::Vector3 bl = g.CornerPos(ix,   iz);
    const math::Vector3 br = g.CornerPos(ix+1, iz);
    const math::Vector3 tr = g.CornerPos(ix+1, iz+1);
    const math::Vector3 tl = g.CornerPos(ix,   iz+1);
    const size_t cellIdx = g.CellIndex(ix, iz);
    const size_t lowId   = cellIdx * 2;
    const size_t highId  = cellIdx * 2 + 1;
    WorkPoly& low  = polys[lowId];
    WorkPoly& high = polys[highId];
    low.verts = {bl, br, tl};
    low.alive = true;
    low.neighbors = {-1, static_cast<int>(highId), -1};
    high.verts = {br, tr, tl};
    high.alive = true;
    high.neighbors = {-1, -1, static_cast<int>(lowId)};
    if (g.CellWalkable(ix,   iz-1)) {
        low.neighbors[0]  = static_cast<int>(g.CellIndex(ix,   iz-1) * 2 + 1);
    }
    if (g.CellWalkable(ix-1, iz  )) {
        low.neighbors[2]  = static_cast<int>(g.CellIndex(ix-1, iz  ) * 2 + 1);
    }
    if (g.CellWalkable(ix+1, iz  )) {
        high.neighbors[0] = static_cast<int>(g.CellIndex(ix+1, iz  ) * 2 + 0);
    }
    if (g.CellWalkable(ix,   iz+1)) {
        high.neighbors[1] = static_cast<int>(g.CellIndex(ix,   iz+1) * 2 + 0);
    }
}

/// @brief 歩行可能セルすべてを三角形の WorkPoly にする。
std::vector<WorkPoly> BuildWorkPolygons(const BakeGrid& g)
{
    std::vector<WorkPoly> polys(static_cast<size_t>(g.gridW) * g.gridD * 2);
    for (int iz = 0; iz < g.gridD; ++iz) {
        for (int ix = 0; ix < g.gridW; ++ix) {
            if (g.CellWalkable(ix, iz)) {
                BuildCellTriangles(g, polys, ix, iz);
            }
        }
    }
    return polys;
}

/// @brief A の辺 ei を共有する B の辺の添字を返す。無ければ -1。
int FindSharedEdge(const WorkPoly& A, size_t ei, const WorkPoly& B, int idA)
{
    const math::Vector3 wantA1 = A.verts[(ei + 1) % A.verts.size()];
    const math::Vector3 wantA0 = A.verts[ei];
    for (size_t k = 0; k < B.neighbors.size(); ++k) {
        if (B.neighbors[k] != idA) {
            continue;
        }
        if (NearlyEqualXZ(B.verts[k], wantA1) && NearlyEqualXZ(B.verts[(k+1)%B.verts.size()], wantA0)) {
            return static_cast<int>(k);
        }
    }
    return -1;
}

/// @brief B を A へ併合した後、B の旧隣接が持つ B への参照を A へ書き換える。
void RedirectNeighbors(std::vector<WorkPoly>& polys, int idA, int idB)
{
    for (int nbId : polys[static_cast<size_t>(idB)].neighbors) {
        if (nbId < 0 || nbId == idA) {
            continue;
        }
        WorkPoly& nbPoly = polys[static_cast<size_t>(nbId)];
        if (!nbPoly.alive) {
            continue;
        }
        for (auto& nb : nbPoly.neighbors) if (nb == idB) nb = idA;
    }
}

/// @brief A の隣のうち、凸のまま併合できる最初の 1 枚を併合する。併合したら true。
bool MergeFirstConvexNeighbor(std::vector<WorkPoly>& polys, int idA)
{
    WorkPoly& A = polys[static_cast<size_t>(idA)];
    for (size_t ei = 0; ei < A.neighbors.size(); ++ei) {
        const int idB = A.neighbors[ei];
        if (idB < 0 || idB == idA) {
            continue;
        }
        WorkPoly& B = polys[static_cast<size_t>(idB)];
        if (!B.alive) {
            continue;
        }
        const int ej = FindSharedEdge(A, ei, B, idA);
        if (ej < 0) {
            continue;
        }
        std::vector<math::Vector3> mergedVerts;
        std::vector<int>           mergedNeighbors;
        if (!TryMergeConvex(A, static_cast<int>(ei), B, ej, mergedVerts, mergedNeighbors)) {
            continue;
        }
        A.verts = std::move(mergedVerts);
        A.neighbors = std::move(mergedNeighbors);
        B.alive = false;
        RedirectNeighbors(polys, idA, idB);
        return true;
    }
    return false;
}

/// @brief Hertel-Mehlhorn 法で三角形を凸ポリゴンへ併合する。
/// @note マージ成功時は B の旧隣接だけを辿って参照を書き換え、全ポリゴン走査の O(N^2) を避ける。
/// @see https://doi.org/10.1016/0020-0190(83)90044-3 Hertel and Mehlhorn, "Fast triangulation of the plane with respect to simple polygons"
void MergeConvexPolygons(std::vector<WorkPoly>& polys, const BakeProgress& progress)
{
    std::vector<int> queue;
    queue.reserve(polys.size());
    for (size_t i = 0; i < polys.size(); ++i)
        if (polys[i].alive) {
            queue.push_back(static_cast<int>(i));
        }

    size_t qi = 0;
    const size_t queueTotal = queue.size();
    while (qi < queue.size()) {
        if ((qi & 0xFFFu) == 0 && queueTotal > 0) {
            progress.Set(0.60f + 0.30f * (static_cast<float>(qi) / static_cast<float>(queueTotal)));
        }
        const int idA = queue[qi++];
        if (!polys[static_cast<size_t>(idA)].alive) {
            continue;
        }
        while (MergeFirstConvexNeighbor(polys, idA)) {
        }
    }
}

/// @brief 生き残った WorkPoly を詰めて NavMeshPolygon にし、Portal を張る。
std::vector<NavMeshPolygon> BuildFinalPolygons(const std::vector<WorkPoly>& polys)
{
    std::vector<int>            remap(polys.size(), -1);
    std::vector<NavMeshPolygon> finalPolys;
    for (size_t i = 0; i < polys.size(); ++i) {
        if (!polys[i].alive) {
            continue;
        }
        remap[i] = static_cast<int>(finalPolys.size());
        finalPolys.emplace_back();
    }
    for (size_t i = 0; i < polys.size(); ++i) {
        if (!polys[i].alive) {
            continue;
        }
        NavMeshPolygon& outPoly = finalPolys[static_cast<size_t>(remap[i])];
        outPoly.vertices = polys[i].verts;
        const size_t n   = polys[i].verts.size();
        for (size_t e = 0; e < n; ++e) {
            const int nb = polys[i].neighbors[e];
            if (nb < 0) {
                continue;
            }
            outPoly.portals.push_back({ remap[static_cast<size_t>(nb)],
                                        polys[i].verts[e], polys[i].verts[(e + 1) % n] });
        }
    }
    return finalPolys;
}

/// @brief 全ポリゴンの XZ 面積 (靴紐公式) を area へ足し込む。
void AccumulatePolygonArea(const NavMesh& navMesh, float& area)
{
    for (const auto& poly : navMesh.Polygons()) {
        float twiceArea = 0.0f;
        const size_t n = poly.vertices.size();
        for (size_t i = 0; i < n; ++i) {
            const math::Vector3& a = poly.vertices[i];
            const math::Vector3& b = poly.vertices[(i + 1) % n];
            twiceArea += a.x * b.z - b.x * a.z;
        }
        area += std::abs(twiceArea) * 0.5f;
    }
}

/// @brief Voxelize → 歩行可否判定 → Erode までを行い、格子を完成させる。
void VoxelizeGrid(const BakeInput& inp, BakeGrid& g, const BakeProgress& progress)
{
    SampleTerrainCorners(inp, g);
    progress.Set(0.20f);
    RaiseCornersByWalkables(inp, g);
    progress.Set(0.30f);
    ClassifyCells(inp, g);
    progress.Set(0.42f);
    FillPartialCornerHeights(g);
    progress.Set(0.48f);
    ErodeWalkableCells(inp, g);
    progress.Set(0.55f);
}

/// @brief 格子から NavMesh を作り、統計の面積と失敗理由を書く。
void BuildNavMeshFromGrid(const BakeGrid& g, const BakeProgress& progress, NavMeshBakeResult& result)
{
    std::vector<WorkPoly> polys = BuildWorkPolygons(g);
    progress.Set(0.60f);
    MergeConvexPolygons(polys, progress);

    result.navMesh.SetPolygons(BuildFinalPolygons(polys));
    result.stats.polygonCount = static_cast<int>(result.navMesh.Polygons().size());
    AccumulatePolygonArea(result.navMesh, result.stats.areaSquareMeters);

    if (result.navMesh.Polygons().empty()) {
        result.stats.failReason =
            "No walkable cells remain. Increase Max Slope, decrease Agent Radius, or check that "
            "a NotWalkable NavMesh Modifier does not cover the bake range.";
    }
}

} // namespace

/// @brief Voxelize → Erode → 三角形化 → Hertel-Mehlhorn 凸合成 → NavMesh 構築の順にベイクする。
static NavMeshBakeResult RunNavMeshBake(BakeInput inp, std::atomic<float>* progressTarget = nullptr)
{
    // 呼ばれるスレッド: TaskSystem のワーカー (メインスレッドではない)。数秒かかることがあるので、メインスレッドで走らせるとフレームが止まる。
    // inp は値渡し (呼び出し側が move で渡す) なので、この関数がデータを単独で所有する。シーンへは一切触れない純粋な計算で、ロックは要らない。
    // 結果は戻り値として返し、TaskSystem の packaged_task を通じて future へ渡る。受け取るのはメインスレッドの ApplyFinishedJobs。
    // 途中の例外は packaged_task が future に預け、メインスレッドの get() で再送される。
    const auto startTime = std::chrono::steady_clock::now();
    const BakeProgress progress{progressTarget};
    progress.Set(0.02f);

    NavMeshBakeResult result;
    if (inp.terrains.empty() && inp.walkableSurfs.empty()) {
        result.stats.failReason =
            "No bake source. Attach a NavMesh Surface to a GameObject with a Terrain, "
            "or place a Walkable NavMesh Modifier on the floor.";
        return result;
    }

    BakeBounds bounds;
    if (!ComputeBakeBounds(inp, bounds, result.stats.failReason)) {
        return result;
    }
    BakeGrid grid(bounds, std::max(0.1f, inp.cellSize));

    // セル 1 個につき WorkPoly を 2 個確保するので、Cell Size を 0.1 にしただけで
    // 数 GB を要求してエディタごと落ちる。落ちる前に理由を返す。
    constexpr int64_t kMaxBakeCells = 4000000;
    if (grid.CellCount() > kMaxBakeCells) {
        result.stats.failReason =
            "Grid is too large (" + std::to_string(grid.gridW) + " x " + std::to_string(grid.gridD) +
            " cells). Increase Cell Size or narrow the bake range with a Volume.";
        return result;
    }
    grid.Allocate();

    VoxelizeGrid(inp, grid, progress);
    RecordGridResult(grid, result);
    BuildNavMeshFromGrid(grid, progress, result);

    result.stats.bakeSeconds = std::chrono::duration<float>(
        std::chrono::steady_clock::now() - startTime).count();
    progress.Set(0.98f);
    return result;
}

/// @name ベイクソースのハッシュ

namespace {

constexpr uint64_t kFnvOffset = ::fbzz::util::FBZZ_STABLE_HASH_BASIS;
constexpr uint64_t kFnvPrime  = ::fbzz::util::FNV1A_64_PRIME;

/// @note FNV-1a を 8 byte ずつ回したもの。求めるのは「前回のベイク以降に変わったか」だけなので、
/// @note 暗号強度ではなく Terrain の heightData 数 MB を数百 µs で畳めることを優先する。
void HashBytes(uint64_t& h, const void* data, size_t size)
{
    const auto* p = static_cast<const unsigned char*>(data);
    size_t i = 0;
    for (; i + 8 <= size; i += 8) {
        uint64_t chunk = 0;
        std::memcpy(&chunk, p + i, 8);
        h = (h ^ chunk) * kFnvPrime;
    }
    for (; i < size; ++i) {
        h = (h ^ p[i]) * kFnvPrime;
    }
}

template <class T>
void HashValue(uint64_t& h, const T& v)
{
    HashBytes(h, &v, sizeof(T));
}

void HashTransform(uint64_t& h, const GameObject& go)
{
    HashValue(h, go.transform.worldPosition);
    HashValue(h, go.transform.worldRotation);
    HashValue(h, go.transform.worldScale);
}

/// @brief Surface の設定値と自身の変換をハッシュする。
void HashSurfaceSettings(uint64_t& h, const NavMeshSurfaceComponent& surface, const GameObject& go)
{
    HashValue(h, surface.collectObjects);
    HashValue(h, surface.size);
    HashValue(h, surface.cellSize);
    HashValue(h, surface.maxSlopeAngleDeg);
    HashValue(h, surface.agentRadius);
    HashValue(h, surface.agentHeight);
    HashValue(h, surface.maxClimb);
    HashValue(h, surface.agentTypeId);
    HashTransform(h, go);
}

/// @brief Terrain の寸法・位置・高さ・穴をハッシュする。
void HashTerrain(uint64_t& h, const TerrainComponent& t, const GameObject& terrainGo)
{
    HashValue(h, t.columns);
    HashValue(h, t.rows);
    HashValue(h, t.cellSize);
    HashValue(h, t.maxHeight);
    HashValue(h, terrainGo.transform.worldPosition);
    if (!t.heightData.empty()) {
        HashBytes(h, t.heightData.data(), t.heightData.size() * sizeof(float));
    }
    HashValue(h, static_cast<std::uint64_t>(t.holeData.size()));
    if (!t.holeData.empty()) {
        HashBytes(h, t.holeData.data(), t.holeData.size() * sizeof(std::uint8_t));
    }
}

/// @brief ThisObject は自身の Terrain、Volume はシーン内の有効な Terrain をハッシュする。
void HashSourceTerrains(uint64_t& h, Scene& scene, EntityID surfaceId,
                        const NavMeshSurfaceComponent& surface, const GameObject& go)
{
    if (surface.collectObjects == NavMeshCollectObjects::ThisObject) {
        if (auto* t = scene.GetComponent<TerrainComponent>(surfaceId)) {
            HashTerrain(h, *t, go);
        }
        return;
    }
    for (EntityID teid : scene.GetEntities<TerrainComponent>()) {
        auto* t  = scene.GetComponent<TerrainComponent>(teid);
        auto* tg = scene.GetGameObject(teid);
        // 無効な地形は焼かないので、有効/無効の切り替えもハッシュに入れて «古い» と判定させる。
        if (t && tg && tg->activeInHierarchy()) {
            HashTerrain(h, *t, *tg);
        }
    }
}

/// @brief NavMesh Modifier とその Box / Aabb コライダーをハッシュする。
void HashModifiers(uint64_t& h, Scene& scene)
{
    for (EntityID meid : scene.GetEntities<NavMeshModifierComponent>()) {
        auto* mod   = scene.GetComponent<NavMeshModifierComponent>(meid);
        auto* modGo = scene.GetGameObject(meid);
        if (!mod || !modGo) {
            continue;
        }
        HashValue(h, mod->enabled);
        HashValue(h, modGo->activeInHierarchy());
        HashValue(h, mod->mode);
        HashValue(h, mod->areaType);
        HashTransform(h, *modGo);
        if (auto* box = scene.GetComponent<BoxColliderComponent>(meid)) {
            HashValue(h, box->enabled);
            HashValue(h, box->center);
            HashValue(h, box->size);
        }
        if (auto* aabb = scene.GetComponent<AabbColliderComponent>(meid)) {
            HashValue(h, aabb->enabled);
            HashValue(h, aabb->center);
            HashValue(h, aabb->size);
        }
    }
}

/// @brief Off-Mesh Link の設定と解決済み端点をハッシュする。
void HashOffMeshLinks(uint64_t& h, Scene& scene)
{
    for (EntityID leid : scene.GetEntities<NavMeshOffMeshLinkComponent>()) {
        auto* link = scene.GetComponent<NavMeshOffMeshLinkComponent>(leid);
        auto* linkGo = scene.GetGameObject(leid);
        if (!link) {
            continue;
        }
        HashValue(h, leid.index);
        HashValue(h, leid.generation);
        HashValue(h, linkGo && linkGo->activeInHierarchy());
        HashValue(h, link->enabled);
        HashValue(h, link->activated);
        HashValue(h, link->bidirectional);
        HashValue(h, link->traversalTime);
        HashValue(h, link->agentTypeMask);
        const NavMeshOffMeshLinkSnapshot endpoints = ResolveNavMeshOffMeshLinkEndpoints(
            scene, leid, *link);
        HashValue(h, endpoints.status);
        HashValue(h, endpoints.inputSignature);
    }
}

} // namespace

uint64_t HashNavMeshBakeSources(Scene& scene, EntityID surfaceId)
{
    auto* surface = scene.GetComponent<NavMeshSurfaceComponent>(surfaceId);
    auto* go      = scene.GetGameObject(surfaceId);
    if (!surface || !go) {
        return 0;
    }

    uint64_t h = kFnvOffset;
    HashSurfaceSettings(h, *surface, *go);
    HashSourceTerrains(h, scene, surfaceId, *surface, *go);

    // 種類ごとに書き並べる。「ベイクが古い」の判定はここが拾い漏らすと成立しないため、
    // ベイクソースを増やしたらこの関数にも同じものを足すこと。
    HashModifiers(h, scene);
    HashOffMeshLinks(h, scene);
    return h;
}

/// @name ナビゲーションメッシュの生成

ComponentAccess NavMeshBakeSystem::GetAccess() const
{
    return ComponentAccess{}
        .Reads<TerrainComponent, NavMeshModifierComponent, TargetPointComponent,
            BoxColliderComponent, AabbColliderComponent>()
        .Writes<NavMeshSurfaceComponent, NavMeshOffMeshLinkComponent, Transform>();
}

namespace {

/// @brief ベイク結果の Off-Mesh Link 入力を NavMesh へ登録する。同じポリゴンに落ちる端点は捨てる。
void RegisterOffMeshLinks(NavMesh& nm, const std::vector<NavMeshBakeOffMeshLinkInput>& inputs)
{
    std::vector<OffMeshConnection> links;
    links.reserve(inputs.size());
    for (const NavMeshBakeOffMeshLinkInput& link : inputs) {
        const int polyA = FindNearestPolygon(nm, link.startPoint);
        const int polyB = FindNearestPolygon(nm, link.endPoint);
        if (polyA < 0 || polyB < 0 || polyA == polyB) {
            continue;
        }

        OffMeshConnection conn;
        conn.polyA         = polyA;
        conn.polyB         = polyB;
        conn.posA          = link.startPoint;
        conn.posB          = link.endPoint;
        conn.bidirectional = link.bidirectional;
        conn.traversalTime = link.traversalTime;
        conn.agentTypeMask = link.agentTypeMask;
        links.push_back(conn);
    }
    nm.SetOffMeshLinks(std::move(links));
}

/// @brief Walkable modifier の areaType をポリゴンへ後処理で割り当てる。
/// @note ポリゴン Center の XZ 座標がモディファイアの AABB 内にあれば areaType を上書きする。
/// areaType 0 以外の modifier が優先される (数値が大きいほど後勝ち)。
/// モディファイアの AABB は position ± (scale/2) の簡易値を使う。
void AssignModifierAreaTypes(Scene& scene, NavMesh& nm)
{
    for (EntityID meid : scene.GetEntities<NavMeshModifierComponent>()) {
        auto* mod   = scene.GetComponent<NavMeshModifierComponent>(meid);
        auto* modGo = scene.GetGameObject(meid);
        if (!mod || !modGo || !mod->enabled || !modGo->activeInHierarchy()) {
            continue;
        }
        if (mod->mode != NavMeshModifierMode::Walkable) {
            continue;
        }
        // デフォルトは書き換え不要
        if (mod->areaType == 0) {
            continue;
        }

        const math::Vector3& wp = modGo->transform.worldPosition;
        const math::Vector3& ws = modGo->transform.worldScale;
        const float hx = std::abs(ws.x) * 0.5f + 0.05f;
        const float hz = std::abs(ws.z) * 0.5f + 0.05f;

        for (size_t i = 0; i < nm.Polygons().size(); ++i) {
            const math::Vector3 c = nm.Polygons()[i].Center();
            if (c.x >= wp.x - hx && c.x <= wp.x + hx &&
                c.z >= wp.z - hz && c.z <= wp.z + hz) {
                nm.SetAreaType(i, mod->areaType & 31);
            }
        }
    }
}

/// @brief 完了したベイク結果を Surface へ適用する。ベイク中にソースが変わっていたら捨てて再ベイクを要求する。
void ApplyBakeResult(Scene& scene, EntityID eid, NavMeshSurfaceComponent& surface,
                     NavMeshBakeResult baked, std::uint64_t sourceSignature,
                     const std::vector<NavMeshBakeOffMeshLinkInput>& offMeshLinks)
{
    // 呼ばれるスレッド: メインスレッド。ベイク開始時の署名 (sourceSignature、SubmitBake で記録) と、いまの入力から計算した署名を比べる。
    // 食い違うなら、ベイク中に入力が編集されたということ。古い入力から作った NavMesh を適用せず、捨てて再ベイクを要求する。
    const std::uint64_t currentSignature = HashNavMeshBakeSources(scene, eid);
    // ベイク中にソースが変わっていたら結果を捨てて、再ベイクを要求する。
    if (currentSignature == 0 || currentSignature != sourceSignature) {
        surface.navMesh = {};
        surface.bakeStats = {};
        surface.bakeStats.failReason = "NavMesh inputs changed during bake; scheduling a fresh bake.";
        surface.bakeDebug = {};
        surface.bakeState = NavMeshBakeState::Idle;
        surface.bakeProgress = 0.0f;
        surface.needsBake = true;
        return;
    }
    // ベイク結果を Surface に書き込む。
    // 呼ばれるスレッド: メインスレッド (NavMeshBakeSystem::Update の中)。結果をシーンのコンポーネントへ書き込めるのは、シーンを更新するこのスレッドだけ。
    // baked は future.get() が返した値で、ワーカーはもう触らない (ワーカーは関数から戻った時点で手放している)。そのため move で安全に取り込める。
    // 結果がシーンの現在の状態と合っているかを、書き込みの前に署名で確かめる。ワーカーが走っている間にメインスレッドがシーンを編集できるので、結果が古くなりうるため。
    surface.navMesh      = std::move(baked.navMesh);
    surface.bakeStats    = std::move(baked.stats);
    surface.bakeDebug    = std::move(baked.debug);
    surface.bakeState    = NavMeshBakeState::Done;
    surface.bakeProgress = 1.0f;

    RegisterOffMeshLinks(surface.navMesh, offMeshLinks);
    AssignModifierAreaTypes(scene, surface.navMesh);
}

/// @brief 有効な Off-Mesh Link の端点を解決して、ジョブへ渡す入力に写す。
/// @return 端点を解決できないリンクがあれば false。そのとき Surface へ失敗を記録する。
bool CaptureOffMeshLinks(Scene& scene, NavMeshSurfaceComponent& surface,
                         std::vector<NavMeshBakeOffMeshLinkInput>& captured)
{
    for (const EntityID linkId : scene.GetEntities<NavMeshOffMeshLinkComponent>()) {
        const auto* link = scene.GetComponent<NavMeshOffMeshLinkComponent>(linkId);
        const auto* linkGo = scene.GetGameObject(linkId);
        if (!link || !linkGo || !linkGo->activeInHierarchy()
            || !link->enabled || !link->activated) {
            continue;
        }
        const NavMeshOffMeshLinkSnapshot endpoints = ResolveNavMeshOffMeshLinkEndpoints(
            scene, linkId, *link);
        if (!endpoints.valid) {
            surface.needsBake = false;
            surface.bakeState = NavMeshBakeState::Idle;
            // 端点を解決できないリンクがあれば、失敗として Surface へ記録する。
            surface.bakeProgress = 0.0f;
            surface.navMesh = {};
            surface.bakeStats = {};
            surface.bakeStats.failReason = "An enabled Off-Mesh Link has invalid endpoints.";
            surface.bakeDebug = {};
            return false;
        }
        // ワーカースレッドへ渡せるように、リンクの値をコピーする。
        NavMeshBakeOffMeshLinkInput input;
        input.entity = linkId;
        input.inputSignature = endpoints.inputSignature;
        input.startPoint = endpoints.startPoint;
        input.endPoint = endpoints.endPoint;
        input.bidirectional = link->bidirectional;
        input.traversalTime = link->traversalTime;
        input.agentTypeMask = link->agentTypeMask;
        captured.push_back(input);
    }
    return true;
}

/// @brief TerrainComponent をワーカー用に複製する (参照を持たない)。
TerrainBakeData CopyTerrainForBake(const TerrainComponent& t, const math::Vector3& origin)
{
    TerrainBakeData tbd;
    tbd.heightData = t.heightData;
    if (t.holeData.size() == t.CellCount()) {
        tbd.holeData = t.holeData;
    }
    tbd.columns    = t.columns;
    tbd.rows       = t.rows;
    tbd.cellSize   = t.cellSize;
    tbd.maxHeight  = t.maxHeight;
    tbd.origin     = origin;
    return tbd;
}

/// @brief 収集対象に応じて、地形の高さデータをコピーする。
void CollectBakeTerrains(Scene& scene, EntityID eid, const GameObject& go,
                         const NavMeshSurfaceComponent& surface, BakeInput& input)
{
    if (surface.collectObjects == NavMeshCollectObjects::ThisObject) {
        if (auto* t = scene.GetComponent<TerrainComponent>(eid)) {
            input.terrains.push_back(CopyTerrainForBake(*t, go.transform.worldPosition));
        }
        return;
    }
    // シーン内の有効な地形をすべてコピーする。
    for (EntityID teid : scene.GetEntities<TerrainComponent>()) {
        auto* t  = scene.GetComponent<TerrainComponent>(teid);
        auto* tg = scene.GetGameObject(teid);
        if (!t || !tg || !tg->activeInHierarchy()) {
            continue;
        }
        input.terrains.push_back(CopyTerrainForBake(*t, tg->transform.worldPosition));
    }
}

/// @brief モディファイアを、通行不可の障害物と歩行可能面に分けて入力へ加える。
void CollectBakeModifiers(Scene& scene, BakeInput& input)
{
    for (EntityID meid : scene.GetEntities<NavMeshModifierComponent>()) {
        auto* mod   = scene.GetComponent<NavMeshModifierComponent>(meid);
        auto* modGo = scene.GetGameObject(meid);
        if (!mod || !modGo || !mod->enabled || !modGo->activeInHierarchy()) {
            continue;
        }
        if (mod->mode == NavMeshModifierMode::NotWalkable) {
            // 同期段。取得関数 (TryGetObstacle) の前にコライダーを構築済みにする。
            SyncObstacleColliders(scene, meid);
            Obstacle obs{};
            if (TryGetObstacle(scene, meid, *modGo, obs)) {
                input.obstacles.push_back(obs);
            }
        } else {
            WalkableSurface surf{};
            if (TryGetWalkableSurface(scene, meid, *modGo, surf)) {
                input.walkableSurfs.push_back(surf);
            }
        }
    }
}

/// @brief シーンデータをコピーして BakeInput を構築する (ワーカーへ渡す入力)。
BakeInput BuildBakeInput(Scene& scene, EntityID eid, const GameObject& go, const NavMeshSurfaceComponent& surface)
{
    // 呼ばれるスレッド: メインスレッド。ワーカーへ渡す入力を、シーンから「値としてコピー」して作る。
    // ワーカーはシーンを触れない (メインスレッドが同時に編集する) ので、必要な数値・形状はここで全部コピーする。コピーしたあとは、ワーカーだけがこの入力を所有する。
    // ポインターや参照を入れるとワーカーが走る間に指す先が変わったり消えたりするので、BakeInput にはスカラー値と配列のコピーだけを持たせる。
    BakeInput input;
    input.collectObjects   = surface.collectObjects;
    input.volumeCenter     = go.transform.worldPosition;
    input.volumeSize       = surface.size;
    input.cellSize         = surface.cellSize;
    input.maxSlopeAngleDeg = surface.maxSlopeAngleDeg;
    input.agentRadius      = surface.agentRadius;
    input.agentHeight      = surface.agentHeight;
    input.maxClimb         = surface.maxClimb;
    CollectBakeTerrains(scene, eid, go, surface, input);
    CollectBakeModifiers(scene, input);
    return input;
}

}

/// @brief 所有する Scene / コンポーネントが作り直されたジョブのうち、完了済みのものを捨てる。
void NavMeshBakeSystem::DiscardStaleJobs(Scene& scene)
{
    // 呼ばれるスレッド: メインスレッド (Update の先頭)。m_jobs はこのスレッドだけが触るので、ロックは無い。
    // ワーカーと共有するのは、各ジョブの future と progress だけ。m_jobs のコンテナ自体はワーカーに渡さない。
    // シーンやコンポーネントが作り直されたジョブの結果は不要だが、ワーカーはまだ走っているかもしれない。走っている間は消さず (future を捨てるとワーカーの結果の置き場が無くなる)、完了を確認してから消す。
    for (auto it = m_jobs.begin(); it != m_jobs.end();) {
        const BakeJob& job = it->second;
        const bool staleOwner = job.sceneGeneration != scene.GetRenderSceneGeneration()
            || job.surfaceComponentLifetime
                != scene.GetComponentLifetime<NavMeshSurfaceComponent>(job.surfaceEntity);
        if (staleOwner
            // 待ち時間 0 の wait_for は「完了しているか」の確認だけで、眠らない (メインスレッドが止まらない)。
            // 起こす側は無い。ワーカーが結果を書き終えたときに future が ready になり、次のフレームにここを通ったメインスレッドがそれを見る (ポーリング)。
            // ready なら get() は待たずに戻る。結果は捨てるが、ワーカー側で出た例外があれば get() がここへ再送する。
            && job.future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            it->second.future.get();
            it = m_jobs.erase(it);
        } else {
            ++it;
        }
    }
}

/// @brief Phase 1: 完了した Future を Surface へ適用する。未完了なら進捗だけ反映する。
void NavMeshBakeSystem::ApplyFinishedJobs(Scene& scene)
{
    // 呼ばれるスレッド: メインスレッド。毎フレーム、各 Surface のジョブについて「進捗の反映」→「完了していれば結果の適用」を行う。
    // ワーカーとの同期は future だけ。ready を確認できたときだけ get() するので、メインスレッドがベイクの完了を待って止まることは無い。
    // 起こす側・待つ側: 待つのはメインスレッド (毎フレームの確認)、状態を変えるのはワーカー (packaged_task が結果を書いて ready にする)。
    // get() が返した時点で、ワーカーが書いた結果はすべてメインスレッドから見える (happens-before: 書き込みが読み取りより先に起きたと保証される関係)。
    for (EntityID eid : scene.GetEntities<NavMeshSurfaceComponent>()) {
        // この Surface に対するベイクジョブがあるか調べる。
        auto it = m_jobs.find(eid.index);
        if (it == m_jobs.end()) {
            continue;
        }

        // エンティティ ID が別の Surface に再利用されていたら、完了済みの古いジョブだけ捨てる。
        if (it->second.surfaceEntity != eid) {
            if (it->second.future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                it->second.future.get();
                m_jobs.erase(it);
            }
            continue;
        }

        // シーンが作り直された、またはコンポーネントが作り直された場合は、古い結果を適用しない。
        if (it->second.sceneGeneration != scene.GetRenderSceneGeneration()
            || it->second.surfaceComponentLifetime
                != scene.GetComponentLifetime<NavMeshSurfaceComponent>(eid)) {
            continue;
        }

        // 進捗を Surface に反映し、完了していなければ次の Surface へ進む。
        auto* surface = scene.GetComponent<NavMeshSurfaceComponent>(eid);
        if (surface) {
            // ワーカーが relaxed で書いている進捗を読む。表示用の値で、ほかのデータの可視性を担わないので relaxed で足りる。
            // 古い値が見えても次のフレームで追いつく。この読み取りが結果 (navMesh) の読み取りと混ざらないよう、結果は必ず future.get() 経由で取る。
            surface->bakeProgress = it->second.progress->load(std::memory_order_relaxed);
        }

        if (it->second.future.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            continue;
        }

        // 完了したジョブを取り出して、結果を Surface へ適用する。
        // ジョブを m_jobs から外してローカルへ移す。先に erase するのは、ApplyBakeResult の中で何かが起きても、完了済みのジョブが m_jobs に残って二重に適用されないようにするため。
        // future は move のみ可能 (コピー不可) で、get() は 1 回しか呼べない。get() を呼ぶと future は無効になる。
        BakeJob completedJob = std::move(it->second);
        m_jobs.erase(it);
        if (surface) {
            ApplyBakeResult(scene, eid, *surface, completedJob.future.get(),
                            completedJob.sourceSignature, completedJob.offMeshLinks);
        } else {
            completedJob.future.get();
        }
    }
}

/// @brief needsBake が立っている Surface 1 件を非同期ジョブとして投入する。
void NavMeshBakeSystem::SubmitBake(Scene& scene, EntityID eid, NavMeshSurfaceComponent& surface, const GameObject& go)
{
    // 呼ばれるスレッド: メインスレッド。ベイクをワーカーへ投入するまでの準備はすべてここで行い、ワーカーが走り出してからはシーンへ触れさせない。
    // 流れ: (1) シーンからオフメッシュリンクの入力をコピー → (2) Surface をベイク中の状態へ → (3) 入力一式をコピー → (4) ワーカーへ投入。
    // 投入後、入力の所有権はワーカーのラムダへ移り、メインスレッドはもう触らない (move 済み)。
    std::vector<NavMeshBakeOffMeshLinkInput> capturedLinks;
    if (!CaptureOffMeshLinks(scene, surface, capturedLinks)) {
        return;
    }

    // ベイク開始の状態へ Surface を切り替える。
    surface.needsBake       = false;
    surface.bakeState       = NavMeshBakeState::Baking;
    surface.bakeProgress    = 0.0f;
    surface.navMesh         = {};
    surface.bakeStats       = {};
    surface.bakeDebug       = {};
    surface.bakedSourceHash = HashNavMeshBakeSources(scene, eid);

    BakeInput input = BuildBakeInput(scene, eid, go, surface);

    // ベイクジョブを登録し、ワーカーへ投入する。
    // 進捗の atomic は shared_ptr に載せ、BakeJob (メインスレッド側) とワーカーのラムダの 2 か所で所有する。
    // メインスレッドがジョブを先に破棄 (シーンの切り替えなど) しても、ワーカーが走っている間は atomic が生きているので、ワーカーが破棄済みのメモリへ書く事故が起きない。
    // 参照カウントの増減は atomic で行われ、最後の所有者が atomic を解放する。
    auto bakeProgress = std::make_shared<std::atomic<float>>(0.0f);
    BakeJob job;
    job.surfaceEntity = eid;
    job.sceneGeneration = scene.GetRenderSceneGeneration();
    job.surfaceComponentLifetime = scene.GetComponentLifetime<NavMeshSurfaceComponent>(eid);
    job.sourceSignature = surface.bakedSourceHash;
    job.offMeshLinks = std::move(capturedLinks);
    job.progress = bakeProgress;
    // ベイクを TaskSystem のワーカーへ投入する。Submit は待ち行列へ積んですぐ戻り、空いたワーカー 1 本が後で実行する。戻り値の future でメインスレッドが結果を受け取る。
    // ラムダは input を move で、progress を shared_ptr のコピーで持つ (init-capture)。シーンや this への参照を持たないので、ワーカーが走る間にこのシステムが破棄されても読み書きする先が壊れない。
    // ラムダは中で inp を move するので mutable にしている。
    // 同じ Surface の二重投入は、Update が m_jobs.contains() で防ぐ。
    job.future = TaskSystem::Submit([inp = std::move(input), p = bakeProgress]() mutable {
        return RunNavMeshBake(std::move(inp), p.get());
    });
    // 登録は Submit のあと。ワーカーはすぐに走り始めうるが、m_jobs には触れないので、登録が遅れても競合しない。
    // 同じキーの古いジョブが残っていると future が捨てられて結果の置き場が消えるが、Update が contains() で弾いているので、ここでは必ず新規になる。
    m_jobs[eid.index] = std::move(job);
}

void NavMeshBakeSystem::Update(SystemContext& ctx)
{
    // 呼ばれるスレッド: SystemScheduler が PreScript フェーズのバッチを投入したスレッド (TaskSystem のワーカー、またはメインスレッド)。このシステムの間、Scene のコンポーネントを読み書きするのはこの Update だけ (GetAccess で宣言)。
    // ベイク本体は別のワーカーへ投入するので、このスレッドは短時間で戻る。
    // 順序: 古いジョブの掃除 → 完了結果の適用 → 新しいジョブの投入。結果を適用してから投入するので、同じ Surface の古い結果が新しい入力を上書きしない。
    Scene& scene = ctx.scene;
    if (!scene.GetEntities<NavMeshSurfaceComponent>().empty()) {
        FlushWorldTransforms(scene);
    }
    DiscardStaleJobs(scene);
    ApplyFinishedJobs(scene);

    // Phase 2: needsBake が立っているものを非同期ジョブとして投入する
    for (EntityID eid : scene.GetEntities<NavMeshSurfaceComponent>()) {
        auto* surface = scene.GetComponent<NavMeshSurfaceComponent>(eid);
        auto* go      = scene.GetGameObject(eid);
        // 親ごと無効化された Surface は焼かない (無効な物はベイクの入力にも出力先にもならない)。
        if (!surface || !go || !surface->needsBake || !go->activeInHierarchy()) {
            continue;
        }
        // 既に実行中
        if (m_jobs.contains(eid.index)) {
            continue;
        }
        SubmitBake(scene, eid, *surface, *go);
    }
}

} // namespace fbzz::scene
