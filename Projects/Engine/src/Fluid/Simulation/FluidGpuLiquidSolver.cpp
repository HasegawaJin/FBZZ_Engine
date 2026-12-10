/// @file    FluidGpuLiquidSolver.cpp
/// @brief   液体の粒子ソルバー (PBF) の GPU 版と、GPU へ上げる値を CPU で決める純関数 (FluidGpuLiquidPack.hpp)
/// @author  Hasegawa Jin
/// @date    2026-09-12
///
/// @note 近傍探索は «(セル番号, 粒子番号) の bitonic sort + 並べた鍵の二分探索» で組む。計数ソート
/// @note (原子加算 → 累積和 → 振り分け) にしないのは、セルの表を持てない (h=粒子半径×4 で切ると
/// @note 半径 0.002 で 9200 万セルになり、並べる要素数は粒子数だけで済む bitonic の方が軽い) のと、
/// @note 原子加算だと同じセル内の順番が実行ごとに変わり焼くたびに絵が変わるため。
/// @note x 方向に隣り合う 3 セルは鍵が連続するので、27 セルは 9 本の連続した範囲になる。範囲は刻みの頭に 1 回だけ
/// @note 二分探索で求め (LiquidRanges)、密度拘束の反復と粘性で使い回す。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Engine/Fluid/Simulation/FluidGpuLiquidSolver.hpp>
#include <Graphics/RHI/Resources/OwnedResource.hpp>

#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Fluid/Simulation/FluidGpuLiquidPack.hpp>
#include <Fluid/Operators/FluidOperatorEval.hpp>
#include <Engine/Asset/Fluid/Import/FluidSourceMaskLoader.hpp>
#include <Fluid/Stepping/FluidStepping.hpp>
#include <Math/Noise/CurlNoise.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace fbzz::asset {
namespace {

constexpr float kPi = 3.14159265358979323846f;
/// @note FluidLiquidSolver.cpp と同じ値。近傍格子が覆う範囲で、外へ出た粒子は捨てる。
constexpr float kBoundsMinX = -1.6f;
constexpr float kBoundsMaxX =  1.6f;
constexpr float kBoundsMinY = -1.6f;
constexpr float kBoundsMaxY =  3.0f;
constexpr float kBoundsMinZ = -1.6f;
constexpr float kBoundsMaxZ =  1.6f;
constexpr float kTensileStrength = 0.05f;
constexpr int kTextureEmitAttempts = 16;
/// @note 湧かない枠 (粒子が 1 つも無いレシピでもバッファは 1 要素要る) の湧く時刻。
constexpr float kNeverSpawn = 3.0e38f;
/// @note 1 Tick の Dispatch 数に上限を置く。DX12 は Dispatch 1 回ごとに SRV 32 + UAV 8 を
/// @note フレームの動的ヒープ (65536) から取り、液体は 1 刻みで 90 回前後 Dispatch するので、
/// @note 1 Tick に 4 コマ × 8 刻みを積むとヒープが尽きて同じフレームの描画まで束縛に失敗する。
/// @note 1024 回 (約 41000 枚) で打ち切り、残りは次の Tick へ回す。
constexpr int kDispatchBudgetPerTick = 1024;
constexpr std::uint32_t kParticleGroupSize = 64;
constexpr std::uint32_t kVoxelGroupSize = 4;
/// @note ComputeCall::srvBuffers の添字 = HLSL のレジスタ番号 (LiquidCommon.hlsli の一覧と一致させること)。

constexpr const char* kKernelPaths[] = {
    "Assets/Shaders/Bake/Fluid/LiquidClear.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/LiquidPredict.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/LiquidSortKeys.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/LiquidSortStep.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/LiquidSortLocal.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/LiquidRanges.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/LiquidLambda.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/LiquidDelta.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/LiquidVelocity.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/LiquidViscosity.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/LiquidSplat.cs.hlsl",
};

/// @note LiquidCommon.hlsli の cbuffer LiquidStepConstants (b0) と 1:1。
struct alignas(16) LiquidStepConstants {
    float time; ///< シミュレーション開始からの時間 [s]。
    float dt; ///< このステップの時間刻み [s]。
    float gravity; ///< 重力加速度 [m/s^2]。
    float cohesion; ///< 粒子同士を引き合わせる凝集の強さ。0..1。
    float viscosity; ///< 粘性の強さ。0..1。
    float radius; ///< 粒子の半径 [m]。
    float h; ///< カーネルの影響半径 h [m]。
    float h2; ///< h の 2 乗。距離の 2 乗との比較に使う。
    float poly6; ///< 密度カーネル (poly6) の正規化係数。
    float spikyGradient; ///< 圧力勾配カーネル (spiky) の勾配係数。
    float inverseRest; ///< 静止密度の逆数。密度拘束 C = ρ/ρ0 - 1 の計算に使う。
    float relaxation; ///< 拘束の緩和係数。ラグランジュ乗数の分母へ加える。
    float tensileReference; ///< 引張不安定の補正で基準にする poly6 の値。
    float tensileScale; ///< 引張不安定の補正の強さ。
    float maxCorrection; ///< 1 反復で動かせる補正量の上限 [m]。
    float lifetime; ///< 粒子の寿命 [s]。
    std::uint32_t floorEnabled; ///< 0 以外なら床を有効にする。
    float floorHeight; ///< 床の高さ [m]。
    float floorKeep; ///< 1 ステップで床の接触面の速度が残る割合。床摩擦から求める。
    std::uint32_t particleCount; ///< 粒子の数。
    std::uint32_t cellsX; ///< 空間格子の X 方向のセル数。
    std::uint32_t cellsY; ///< 空間格子の Y 方向のセル数。
    std::uint32_t cellsZ; ///< 空間格子の Z 方向のセル数。
    std::uint32_t sortCount; ///< 並べ替える要素の数。
    float boundsMin[3]; ///< 空間格子の最小角 [m]。
    float cellSize; ///< 空間格子のセル幅 [m]。
    float boundsMax[3]; ///< 空間格子の最大角 [m]。
    std::uint32_t forceCount; ///< 有効な外力の数。
    std::uint32_t colliderCount; ///< 有効なコライダーの数。
    std::uint32_t resolution; ///< ボリュームの 1 辺のボクセル数。
    float splatRadius; ///< ボリュームへ書き込むときの粒子の影響半径。
    float cellsPerUnit; ///< ボリューム座標 [-1,1] を格子へ変換する倍率 (解像度の半分)。
    fluid::FluidGpuForce forces[fluid::kMaxFluidGpuForces]; ///< 外力。有効な forceCount 件だけを使う。
    fluid::FluidGpuCollider colliders[fluid::kMaxFluidGpuColliders]; ///< コライダー。有効な colliderCount 件だけを使う。
};
static_assert(sizeof(LiquidStepConstants) == 144 + 48 * fluid::kMaxFluidGpuForces + 64 * fluid::kMaxFluidGpuColliders,
              "Must match LiquidStepConstants in LiquidCommon.hlsli.");

/// @note LiquidCommon.hlsli の cbuffer LiquidPassConstants (b1)。並べ替えの段 (k, j) と、鍵を作る位置の間隔。
struct alignas(16) LiquidPassConstants {
    std::uint32_t a; ///< パスごとの引数 1。keys 作成では鍵の読み出し元の種別、並べ替えでは段の k。
    std::uint32_t b; ///< パスごとの引数 2。並べ替えでは段の j。
    std::uint32_t c; ///< 予約。0 を入れる。
    std::uint32_t d; ///< 予約。0 を入れる。
};

[[nodiscard]] math::Vector3 NormalizeOr(const math::Vector3& v, const math::Vector3& fallback)
{
    const float lengthSq = v.x * v.x + v.y * v.y + v.z * v.z;
    return lengthSq < 1.0e-12f ? fallback : v * (1.0f / std::sqrt(lengthSq));
}

/// @note FluidLiquidSolver::Reset と同じ «有効な発生源を先頭から上限まで» の絞り込み。
[[nodiscard]] std::vector<fluid::FluidSource> PackedSources(const fluid::FluidRecipe& recipe)
{
    std::vector<fluid::FluidSource> sources;
    for (const fluid::FluidSource& source : recipe.sources)
        if (source.enabled && sources.size() < static_cast<std::size_t>(fluid::kMaxFluidSources)) {
            sources.push_back(source);
        }
    return sources;
}

} // namespace

/// @name 液体ソルバー用のデータ詰め替え

float GpuLiquidParticleRadius(const fluid::FluidLiquidSettings& settings)
{
    return std::clamp(settings.particleRadius, 0.002f, 0.1f);
}

GpuLiquidKernel MakeGpuLiquidKernel(float particleRadius)
{
    GpuLiquidKernel k;
    k.radius = std::clamp(particleRadius, 0.002f, 0.1f);
    k.h = k.radius * 4.0f;
    const float h2 = k.h * k.h;
    k.poly6 = 315.0f / (64.0f * kPi * std::pow(k.h, 9.0f));
    k.spikyGradient = -45.0f / (kPi * std::pow(k.h, 6.0f));
    const auto poly6 = [&](float distanceSquared) {
        if (distanceSquared >= h2) {
            return 0.0f;
        }
        const float d = h2 - distanceSquared;
        return k.poly6 * d * d * d;
    };
    const auto spikyScale = [&](float distance) {
        if (distance <= 1.0e-7f || distance >= k.h) {
            return 0.0f;
        }
        const float d = k.h - distance;
        return k.spikyGradient * d * d / distance;
    };

    // 静止密度は «粒子が直径の間隔で並んだ状態» で測る (FluidLiquidSolver::Reset と同じ演算順)。
    const float spacing = 2.0f * k.radius;
    const int reach = static_cast<int>(std::ceil(k.h / spacing));
    float density = 0.0f;
    float gradientSquared = 0.0f;
    for (int kz = -reach; kz <= reach; ++kz) {
        for (int j = -reach; j <= reach; ++j) {
            for (int i = -reach; i <= reach; ++i) {
                const float dx = static_cast<float>(i) * spacing;
                const float dy = static_cast<float>(j) * spacing;
                const float dz = static_cast<float>(kz) * spacing;
                const float r2 = dx * dx + dy * dy + dz * dz;
                density += poly6(r2);
                if (i == 0 && j == 0 && kz == 0) {
                    continue;
                }
                const float scale = spikyScale(std::sqrt(r2));
                gradientSquared += (scale * dx) * (scale * dx) + (scale * dy) * (scale * dy)
                                 + (scale * dz) * (scale * dz);
            }
        }
    }
    k.restDensity = (std::max)(density, 1.0e-6f);
    const float restGradientSum = (std::max)(gradientSquared / (k.restDensity * k.restDensity), 1.0e-12f);
    k.relaxation = 0.01f * restGradientSum;
    k.tensileReference = (std::max)(poly6((0.2f * k.h) * (0.2f * k.h)), 1.0e-12f);
    k.tensileScale = kTensileStrength / restGradientSum;
    return k;
}

GpuLiquidGrid MakeGpuLiquidGrid(float particleRadius)
{
    GpuLiquidGrid grid;
    grid.cellSize = std::clamp(particleRadius, 0.002f, 0.1f) * 4.0f;
    grid.cellsX = (std::max)(1, static_cast<int>(std::ceil((kBoundsMaxX - kBoundsMinX) / grid.cellSize)));
    grid.cellsY = (std::max)(1, static_cast<int>(std::ceil((kBoundsMaxY - kBoundsMinY) / grid.cellSize)));
    grid.cellsZ = (std::max)(1, static_cast<int>(std::ceil((kBoundsMaxZ - kBoundsMinZ) / grid.cellSize)));
    return grid;
}

int GpuLiquidParticleCapacity(const fluid::FluidRecipe& recipe, int limit)
{
    long long total = 0;
    for (const fluid::FluidSource& source : PackedSources(recipe)) {
        total += (std::max)(source.count, 0);
    }
    const long long capacity = (std::min)({ static_cast<long long>((std::max)(recipe.liquid.maxParticles, 1)),
                                            static_cast<long long>((std::max)(limit, 0)), total });
    return static_cast<int>(capacity);
}

namespace {

/// @brief 粒子 1 個を湧かせる出来事 (時刻と発生源の対)。
struct GpuLiquidEmitEvent {
    float time; ///< 発生させる時刻 [s]。
    std::uint32_t source; ///< 発生源の添字。
};

/// @brief 粒子の初期配置に使う乱数列 (LCG)。引く順序が結果を決めるので、消費順を変えないこと。
struct GpuLiquidRng {
    std::uint32_t state; ///< LCG の現在値。

    float Next()
    {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(state >> 8) * (1.0f / 16777216.0f);
    }
};

/// @brief 発生源の寸法を粒子半径まで広げる (FluidLiquidSolver::Reset と同じ)。
/// @note 0 の軸が残ると形の体積が 0 になり、発生源の寸法を測る処理と粒子の配置処理で同じ形を使う。
void ExpandSourcesToRadius(std::vector<fluid::FluidSource>& sources, float radius)
{
    for (fluid::FluidSource& source : sources) {
        source.size.x = (std::max)(source.size.x, radius);
        source.size.y = (std::max)(source.size.y, radius);
        source.size.z = (std::max)(source.size.z, radius);
    }
}

/// @brief Texture 発生源のマスクを読み込む。読めなかった発生源のマスクは空にする。
std::vector<fluid::FluidSourceMask> LoadSourceMasks(const std::vector<fluid::FluidSource>& sources)
{
    std::vector<fluid::FluidSourceMask> masks(sources.size());
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (sources[i].shape != fluid::FluidSourceShape::Texture || sources[i].texture.empty()) {
            continue;
        }
        if (!LoadFluidSourceMask(sources[i].texture, masks[i])) {
            masks[i].values.clear();
        }
    }
    return masks;
}

/// @brief 全発生源の出来事を時刻順に並べ、枠 (capacity) までに切り詰める。
std::vector<GpuLiquidEmitEvent> BuildEmitEvents(const std::vector<fluid::FluidSource>& sources, int capacity)
{
    std::vector<GpuLiquidEmitEvent> events;
    for (std::size_t e = 0; e < sources.size(); ++e) {
        const fluid::FluidSource& source = sources[e];
        const int count = (std::max)(source.count, 0);
        for (int k = 0; k < count; ++k) {
            const float time = source.duration <= 0.0f
                ? source.startTime
                : source.startTime + source.duration * (static_cast<float>(k + 1) / static_cast<float>(count));
            events.push_back({ time, static_cast<std::uint32_t>(e) });
        }
    }
    // CPU は枠が尽きたら後から湧く粒を出さない。先に湧く粒から枠を渡す (同時刻は発生源の順を保つ)。
    std::stable_sort(events.begin(), events.end(),
                     [](const GpuLiquidEmitEvent& a, const GpuLiquidEmitEvent& b) { return a.time < b.time; });
    events.resize(static_cast<std::size_t>(capacity));
    return events;
}

/// @brief 発生源の形の中から粒子の位置を 1 つ引く。Texture はマスクで棄却しながら最大 kTextureEmitAttempts 回試す。
math::Vector3 SampleSpawnPoint(const fluid::FluidSource& source, const fluid::FluidOperatorPose& pose,
                               const fluid::FluidSourceMask& mask, GpuLiquidRng& rng)
{
    math::Vector3 point = pose.center;
    bool placed = false;
    if (source.shape == fluid::FluidSourceShape::Texture) {
        for (int attempt = 0; attempt < kTextureEmitAttempts && !placed; ++attempt) {
            const float u0 = rng.Next();
            const float u1 = rng.Next();
            const float u2 = rng.Next();
            const float accept = rng.Next();
            placed = fluid::SampleFluidTextureSourcePoint(source, pose.center, mask, u0, u1, u2, accept,
                                                   /*volumetric=*/true, point);
        }
    }
    if (!placed) {
        const float u0 = rng.Next();
        const float u1 = rng.Next();
        const float u2 = rng.Next();
        point = fluid::SampleFluidSourcePoint(source, pose.center, u0, u1, u2, /*volumetric=*/true);
    }
    return point;
}

/// @brief 出来事 1 件ぶんの粒子の湧かせ方 (位置・時刻・初速・色の鍵) を作る。
GpuLiquidSpawn MakeGpuLiquidSpawn(const fluid::FluidRecipe& recipe, const fluid::FluidSource& source,
                                  const fluid::FluidSourceMask& mask, float time, GpuLiquidRng& rng)
{
    const fluid::FluidOperatorPose pose = fluid::PoseFluidSource(source, time);
    const math::Vector3 launch = source.velocity + pose.motionVelocity;
    const float speed = launch.Length();
    // CPU ソルバーと同じ計算へ、この時刻の発生源の移動速度を含めて渡す。
    const float scale = fluid::FluidLiquidEmitScale(source, recipe.liquid, /*volumetric=*/true, launch);
    const float jitterScale = math::Clamp01(source.spread) * speed;

    const math::Vector3 point = SampleSpawnPoint(source, pose, mask, rng);
    // ばらつきの向きは球面上で一様にする (CPU と同じ引き方)。
    const float cz = rng.Next() * 2.0f - 1.0f;
    const float angle = rng.Next() * 2.0f * kPi;
    const float ring = std::sqrt((std::max)(0.0f, 1.0f - cz * cz));
    const float jitter = rng.Next() * jitterScale;

    GpuLiquidSpawn spawn{};
    spawn.positionTime[0] = pose.center.x + (point.x - pose.center.x) * scale;
    spawn.positionTime[1] = pose.center.y + (point.y - pose.center.y) * scale;
    spawn.positionTime[2] = pose.center.z + (point.z - pose.center.z) * scale;
    spawn.positionTime[3] = time;
    spawn.velocityKey[0] = launch.x + ring * std::cos(angle) * jitter;
    spawn.velocityKey[1] = launch.y + ring * std::sin(angle) * jitter;
    spawn.velocityKey[2] = launch.z + cz * jitter;
    spawn.velocityKey[3] = source.colorKey;
    return spawn;
}

}

std::vector<GpuLiquidSpawn> BuildGpuLiquidEmission(const fluid::FluidRecipe& recipe, int limit)
{
    std::vector<GpuLiquidSpawn> spawns;
    const int capacity = GpuLiquidParticleCapacity(recipe, limit);
    if (capacity <= 0) {
        return spawns;
    }

    std::vector<fluid::FluidSource> sources = PackedSources(recipe);
    ExpandSourcesToRadius(sources, GpuLiquidParticleRadius(recipe.liquid));
    const std::vector<fluid::FluidSourceMask> masks = LoadSourceMasks(sources);
    const std::vector<GpuLiquidEmitEvent> events = BuildEmitEvents(sources, capacity);

    GpuLiquidRng rng{ math::PcgHash(recipe.seed * 747796405u + 2891336453u) | 1u };
    spawns.reserve(events.size());
    for (const GpuLiquidEmitEvent& event : events) {
        spawns.push_back(MakeGpuLiquidSpawn(recipe, sources[event.source], masks[event.source], event.time, rng));
    }
    return spawns;
}

int PackGpuLiquidForces(const fluid::FluidRecipe& recipe, float time, fluid::FluidGpuForce (&out)[fluid::kMaxFluidGpuForces])
{
    int count = 0;
    for (const fluid::FluidForce& force : recipe.forces) {
        if (!force.enabled) {
            continue;
        }
        if (count >= fluid::kMaxFluidGpuForces) {
            break;
        }
        fluid::FluidGpuForce& f = out[count++];
        const fluid::FluidOperatorPose pose = fluid::PoseFluidForce(force, time);
        const math::Vector3 direction = NormalizeOr(force.direction, math::Vector3{ 1.0f, 0.0f, 0.0f });
        f.centerType[0] = pose.center.x;
        f.centerType[1] = pose.center.y;
        f.centerType[2] = pose.center.z;
        f.centerType[3] = static_cast<float>(force.type);
        f.directionStrength[0] = direction.x;
        f.directionStrength[1] = direction.y;
        f.directionStrength[2] = direction.z;
        // 量のエンベロープは強さへ畳む (CPU の FluidForceDelta と掛ける順を揃える)。
        f.directionStrength[3] =
            fluid::FluidForceActive(force, time) ? force.strength * fluid::FluidForceAmount(force, time) : 0.0f;
        f.params[0] = force.radius;
        f.params[1] = force.falloffPower;
        f.params[2] = force.noiseFrequency;
        f.params[3] = force.noiseSpeed;
    }
    for (int i = count; i < fluid::kMaxFluidGpuForces; ++i) {
        out[i] = fluid::FluidGpuForce{};
    }
    return count;
}

int PackGpuLiquidColliders(const fluid::FluidRecipe& recipe, float time, float dt,
                           fluid::FluidGpuCollider (&out)[fluid::kMaxFluidGpuColliders])
{
    int count = 0;
    for (const fluid::FluidCollider& collider : recipe.colliders) {
        if (!collider.enabled) {
            continue;
        }
        if (count >= fluid::kMaxFluidGpuColliders) {
            break;
        }
        fluid::FluidGpuCollider& c = out[count++];
        const fluid::FluidOperatorPose pose = fluid::PoseFluidCollider(collider, time);
        const bool sphere = collider.shape == fluid::FluidColliderShape::Sphere;
        const float sizeX = (std::max)(collider.size.x, 0.0f);
        c.centerShape[0] = pose.center.x;
        c.centerShape[1] = pose.center.y;
        c.centerShape[2] = pose.center.z;
        c.centerShape[3] = static_cast<float>(collider.shape);
        c.sizeActive[0] = sizeX;
        c.sizeActive[1] = sphere ? sizeX : (std::max)(collider.size.y, 0.0f);
        c.sizeActive[2] = sphere ? sizeX : (std::max)(collider.size.z, 0.0f);
        c.sizeActive[3] = fluid::FluidColliderActive(collider, time) ? 1.0f : 0.0f;
        const math::Vector3 normal = NormalizeOr(collider.direction, math::Vector3{ 0.0f, 1.0f, 0.0f });
        c.normal[0] = normal.x;
        c.normal[1] = normal.y;
        c.normal[2] = normal.z;
        c.normal[3] = 0.0f;
        c.velocity[0] = pose.motionVelocity.x;
        c.velocity[1] = pose.motionVelocity.y;
        c.velocity[2] = pose.motionVelocity.z;
        c.velocity[3] = std::exp(-(std::max)(collider.friction, 0.0f) * 10.0f * dt);
    }
    for (int i = count; i < fluid::kMaxFluidGpuColliders; ++i) {
        out[i] = fluid::FluidGpuCollider{};
    }
    return count;
}

std::uint32_t GpuLiquidSortCount(int particleCount)
{
    std::uint32_t count = kGpuLiquidSortBlock;
    while (count < static_cast<std::uint32_t>((std::max)(particleCount, 0))) {
        count <<= 1;
    }
    return count;
}

std::vector<GpuLiquidSortStage> BuildGpuLiquidSortStages(std::uint32_t sortCount)
{
    std::vector<GpuLiquidSortStage> stages;
    for (std::uint32_t k = 2u; k <= sortCount; k <<= 1) {
        for (std::uint32_t j = k >> 1; j > 0u; j >>= 1) {
            if (j <= kGpuLiquidSortBlock / 2u) {
                // 比較の相手が 1 グループ内に収まったら、残る段は全部グループ共有メモリで回す。
                stages.push_back({ k, j, true });
                break;
            }
            stages.push_back({ k, j, false });
        }
    }
    return stages;
}

/// @name GPU 液体ソルバー

struct FluidGpuLiquidSolver::Impl {
    using TextureHandle = renderer::ResourceHandle<renderer::TextureTag>;
    using ConstantHandle = renderer::ResourceHandle<renderer::ConstantBufferTag>;
    using BufferHandle = renderer::ResourceHandle<renderer::StructuredBufferTag>;

    using OwnedBuffer = renderer::OwnedResource<renderer::StructuredBufferTag>;
    using OwnedConstant = renderer::OwnedResource<renderer::ConstantBufferTag>;

    enum Kernel : std::size_t {
        Clear, Predict, SortKeys, SortStep, SortLocal, Ranges, Lambda, Delta, Velocity, Viscosity, Splat, KernelCount
    };
    std::array<renderer::ResourceHandle<renderer::ShaderTag>, KernelCount> kernels{};

    OwnedBuffer spawn; ///< 湧かせ方 (float4 × 2 / 粒子)。Initialize で一度だけ上げる。
    std::array<OwnedBuffer, 2> state{}; ///< 粒子の状態 (float4 × 2 / 粒子)。粘性は近傍の速度を読むので 2 本を交互に使う。
    std::array<OwnedBuffer, 2> predicted{}; ///< 予測位置 (float4 / 粒子。w = 1 なら生きている)。密度拘束の反復で交互に使う。
    OwnedBuffer lambda; ///< 密度拘束のラグランジュ乗数を置くバッファ。
    OwnedBuffer sortBuffer; ///< (セル番号, 粒子番号)。sortCount 要素。
    OwnedBuffer rangeBuffer; ///< 粒子ごとの近傍 9 行ぶんの並べ替え済み範囲 [lo, hi)。

    std::vector<OwnedConstant> stepConstants; ///< 刻みごとの定数 (FluidGpuSolver と同じ理由で刻みの数だけ別に持つ)。
    std::size_t nextStepConstant = 0; ///< 次に使う stepConstants の添字。フレームの先頭で 0 へ戻す。
    OwnedConstant outputConstants; ///< ボリューム出力のパスで使う定数。
    OwnedConstant keysFromPredicted; ///< 鍵を作る位置の読み方 (予測位置 = 間隔 1 / 状態の位置 = 間隔 2)。中身は作ったときから変えない。
    OwnedConstant keysFromState; ///< 状態の位置から鍵を作るときの定数。
    std::vector<OwnedConstant> sortStageConstants; ///< 並べ替えの段ごとの (k, j)。フレーム内で書き直さないよう段の数だけ持つ。
    std::vector<GpuLiquidSortStage> sortStages; ///< 並べ替えの段 (k, j) の列。
    std::uint32_t sortStagesFor = 0; ///< sortStages を作ったときの sortCount。変わったら作り直す。

    fluid::FluidRecipe recipe; ///< 液体のレシピ。
    GpuLiquidKernel kernel; ///< カーネル係数。
    GpuLiquidGrid grid; ///< 近傍探索の空間格子。
    int resolution = 0; ///< 出力ボリュームの 1 辺のボクセル数。
    float frameDt = 1.0f / 24.0f; ///< 1 フレームの時間 [s]。
    int substeps = 1; ///< 1 フレームのサブステップ数。
    int iterations = 4; ///< 密度拘束の反復回数。
    float splatRadius = 0.03f; ///< ボリュームへ書き込むときの粒子の影響半径。
    int particleCount = 0; ///< 粒子数。
    std::uint32_t sortCount = 0; ///< 並べ替える要素数。粒子数を 2 の累乗へ切り上げた値。
    float time = 0.0f; ///< シミュレーションの経過時間 [s]。
    int warmupFrames = 0; ///< 出力の前に先行して進めるウォームアップのフレーム数。
    int steppedFrames = 0; ///< これまでに進めたフレーム数。
    std::size_t currentState = 0; ///< 現在の粒子状態が入っている state の添字。
    int dispatchesThisTick = 0; ///< このティックで発行した計算の回数。予算の管理に使う。
    bool needsClear = true; ///< true なら次のステップの前に状態を初期化する。
    bool ready = false; ///< 初期化済みで進められるか。
    renderer::ResourceEpoch epoch; ///< 資源を作成した時点の ResourceManager の世代。
    std::uint64_t resourceOwner = 0; ///< 資源の所有者を識別する ResourceManager の ID。

    bool LoadKernels(renderer::ResourceManager& resources, std::string& outError);
    bool CreateParticleBuffers(renderer::ResourceManager& resources, const fluid::FluidRecipe& recipe, std::string& outError);
    bool CreateConstantBuffers(renderer::ResourceManager& resources, std::string& outError);

    [[nodiscard]] bool Owned(const renderer::ResourceManager& resources) const
    {
        return resourceOwner == resources.GetInstanceId() && epoch.IsCurrent(resources);
    }

    /// @note 各所有資源を作成元へ返し、借用カーネルも次の初期化で解決し直す。
    void ReleaseOwnedHandles()
    {
        kernels = {};
        spawn = {};
        state = {};
        predicted = {};
        lambda = {};
        sortBuffer = {};
        rangeBuffer = {};
        stepConstants.clear();
        outputConstants = {};
        keysFromPredicted = {};
        keysFromState = {};
        sortStageConstants.clear();
        sortStagesFor = 0;
    }

    void ReleaseBuffers(renderer::ResourceManager& resources)
    {
        (void)resources;
        const auto release = [](auto& buffer) { buffer.Reset(); };
        release(spawn);
        for (auto& buffer : state) {
            release(buffer);
        }
        for (auto& buffer : predicted) {
            release(buffer);
        }
        release(lambda);
        release(sortBuffer);
        release(rangeBuffer);
    }

    void ReleaseSortStageConstants(renderer::ResourceManager& resources)
    {
        (void)resources;
        sortStageConstants.clear();
        sortStagesFor = 0;
    }

    void ReleaseConstants(renderer::ResourceManager& resources)
    {
        stepConstants.clear();
        outputConstants = {};
        keysFromPredicted = {};
        keysFromState = {};
        ReleaseSortStageConstants(resources);
    }

    [[nodiscard]] LiquidStepConstants Pack(float stepTime, float dt) const
    {
        const fluid::FluidLiquidSettings& liquid = recipe.liquid;
        LiquidStepConstants c{};
        c.time = stepTime;
        c.dt = dt;
        c.gravity = liquid.gravity;
        c.cohesion = math::Clamp01(liquid.cohesion);
        c.viscosity = math::Clamp01(liquid.viscosity);
        c.radius = kernel.radius;
        c.h = kernel.h;
        c.h2 = kernel.h * kernel.h;
        c.poly6 = kernel.poly6;
        c.spikyGradient = kernel.spikyGradient;
        c.inverseRest = 1.0f / kernel.restDensity;
        c.relaxation = kernel.relaxation;
        c.tensileReference = kernel.tensileReference;
        c.tensileScale = kernel.tensileScale;
        // 1 反復の補正を粒子半径の半分までに抑える (CPU と同じ)。
        c.maxCorrection = kernel.radius * 0.5f;
        c.lifetime = liquid.particleLifetime;
        c.floorEnabled = liquid.floor ? 1u : 0u;
        c.floorHeight = liquid.floorHeight;
        c.floorKeep = std::exp(-(std::max)(liquid.floorFriction, 0.0f) * 10.0f * dt);
        c.particleCount = static_cast<std::uint32_t>(particleCount);
        c.cellsX = static_cast<std::uint32_t>(grid.cellsX);
        c.cellsY = static_cast<std::uint32_t>(grid.cellsY);
        c.cellsZ = static_cast<std::uint32_t>(grid.cellsZ);
        c.sortCount = sortCount;
        for (int axis = 0; axis < 3; ++axis) {
            c.boundsMin[axis] = grid.boundsMin[axis];
            c.boundsMax[axis] = grid.boundsMax[axis];
        }
        c.cellSize = grid.cellSize;
        c.forceCount = static_cast<std::uint32_t>(PackGpuLiquidForces(recipe, stepTime, c.forces));
        c.colliderCount = static_cast<std::uint32_t>(PackGpuLiquidColliders(recipe, stepTime, dt, c.colliders));
        c.resolution = static_cast<std::uint32_t>(resolution);
        c.splatRadius = splatRadius;
        c.cellsPerUnit = static_cast<float>(resolution) * 0.5f;
        return c;
    }

    [[nodiscard]] int DispatchesPerFrame() const
    {
        const int perStep = 5 + static_cast<int>(sortStages.size()) + 2 * iterations;
        return substeps * perStep;
    }

    [[nodiscard]] renderer::ComputeCall Call(Kernel k, ConstantHandle b0, std::uint32_t groups,
                                             ConstantHandle b1 = {}) const
    {
        renderer::ComputeCall call;
        call.shader = kernels[k];
        call.constantBuffers[renderer::cb::LIQUID_STEP] = b0;
        call.constantBuffers[renderer::cb::LIQUID_PASS] = b1;
        call.dispatchX = (std::max)(groups, 1u);
        return call;
    }

    [[nodiscard]] std::uint32_t ParticleGroups() const
    {
        return (static_cast<std::uint32_t>(particleCount) + kParticleGroupSize - 1u) / kParticleGroupSize;
    }

    void Run(renderer::IRenderer& renderer, renderer::ResourceManager& resources, const renderer::ComputeCall& call)
    {
        renderer.Dispatch(call, resources);
        ++dispatchesThisTick;
    }

    void ClearState(renderer::IRenderer& renderer, renderer::ResourceManager& resources, ConstantHandle constants)
    {
        // 作ったばかりの RW バッファの中身は未定義。全粒子を «まだ湧いていない» (0) から始める。
        const std::uint32_t elements = static_cast<std::uint32_t>(particleCount) * 2u;
        renderer::ComputeCall clear = Call(Clear, constants, (elements + kParticleGroupSize - 1u) / kParticleGroupSize);
        clear.uavBuffers[renderer::StructuredUavIndex(renderer::uav::LIQUID_STATE)] = state[currentState];
        Run(renderer, resources, clear);
        needsClear = false;
    }

    void BuildSort(renderer::IRenderer& renderer, renderer::ResourceManager& resources, ConstantHandle constants,
                   ConstantHandle keyMode, BufferHandle positions)
    {
        const std::uint32_t groups = sortCount / kGpuLiquidSortBlock;
        renderer::ComputeCall keys = Call(SortKeys, constants, groups, keyMode);
        keys.srvBuffers[renderer::srv::LIQUID_PARTICLES] = positions;
        // u3
        keys.uavBuffers[renderer::StructuredUavIndex(renderer::uav::LIQUID_SORT)] = sortBuffer;
        Run(renderer, resources, keys);
        for (std::size_t i = 0; i < sortStages.size(); ++i) {
            renderer::ComputeCall stage =
                Call(sortStages[i].local ? SortLocal : SortStep, constants, groups, sortStageConstants[i]);
            stage.uavBuffers[renderer::StructuredUavIndex(renderer::uav::LIQUID_SORT)] = sortBuffer;
            Run(renderer, resources, stage);
        }
    }

    void Step(renderer::IRenderer& renderer, renderer::ResourceManager& resources, float dt)
    {
        const ConstantHandle constants = stepConstants[nextStepConstant++];
        const LiquidStepConstants packed = Pack(time, dt);
        resources.Update(constants, &packed, sizeof(packed));
        if (needsClear) {
            ClearState(renderer, resources, constants);
        }

        const BufferHandle current = state[currentState];
        const BufferHandle next = state[1 - currentState];
        const std::uint32_t groups = ParticleGroups();

        // 湧かせる → 寿命 → 重力・外力 → 位置の予測。
        renderer::ComputeCall predict = Call(Predict, constants, groups);
        predict.srvBuffers[renderer::srv::LIQUID_SPAWN] = spawn;
        // u2
        predict.uavBuffers[renderer::StructuredUavIndex(renderer::uav::LIQUID_STATE)] = current;
        // u3
        predict.uavBuffers[renderer::StructuredUavIndex(renderer::uav::LIQUID_PREDICTION)] = predicted[0];
        Run(renderer, resources, predict);

        // 近傍は反復の前に 1 回だけ組む (CPU と同じ)。
        BuildSort(renderer, resources, constants, keysFromPredicted, predicted[0]);
        renderer::ComputeCall ranges = Call(Ranges, constants, groups);
        ranges.srvBuffers[renderer::srv::LIQUID_PARTICLES] = predicted[0];
        ranges.srvBuffers[renderer::srv::LIQUID_SORTED] = sortBuffer;
        ranges.uavBuffers[renderer::StructuredUavIndex(renderer::uav::LIQUID_RANGES)] = rangeBuffer;
        Run(renderer, resources, ranges);

        std::size_t solved = 0;
        for (int iteration = 0; iteration < iterations; ++iteration) {
            renderer::ComputeCall lambdaCall = Call(Lambda, constants, groups);
            lambdaCall.srvBuffers[renderer::srv::LIQUID_PARTICLES] = predicted[solved];
            lambdaCall.srvBuffers[renderer::srv::LIQUID_SORTED] = sortBuffer;
            lambdaCall.srvBuffers[renderer::srv::LIQUID_NEIGHBORS] = rangeBuffer;
            lambdaCall.uavBuffers[renderer::StructuredUavIndex(renderer::uav::LIQUID_LAMBDA)] = lambda;
            Run(renderer, resources, lambdaCall);

            // 全粒子の補正を読んでから動かす (CPU の «全員分を求めてから足す» と同じ)。書き先は別の予測位置。
            renderer::ComputeCall delta = Call(Delta, constants, groups);
            delta.srvBuffers[renderer::srv::LIQUID_PARTICLES] = predicted[solved];
            delta.srvBuffers[renderer::srv::LIQUID_SORTED] = sortBuffer;
            delta.srvBuffers[renderer::srv::LIQUID_NEIGHBORS] = rangeBuffer;
            delta.srvBuffers[renderer::srv::LIQUID_LAMBDA] = lambda;
            delta.uavBuffers[renderer::StructuredUavIndex(renderer::uav::LIQUID_DELTA)] = predicted[1 - solved];
            Run(renderer, resources, delta);
            solved = 1 - solved;
        }

        renderer::ComputeCall velocity = Call(Velocity, constants, groups);
        velocity.srvBuffers[renderer::srv::LIQUID_PARTICLES] = predicted[solved];
        velocity.uavBuffers[renderer::StructuredUavIndex(renderer::uav::LIQUID_STATE)] = current;
        Run(renderer, resources, velocity);

        // 粘性 + 年齢 + 領域外。近傍の «更新後の» 速度を読むので書き先は別の状態バッファ。
        renderer::ComputeCall viscosity = Call(Viscosity, constants, groups);
        viscosity.srvBuffers[renderer::srv::LIQUID_PARTICLES] = current;
        viscosity.srvBuffers[renderer::srv::LIQUID_SORTED] = sortBuffer;
        viscosity.srvBuffers[renderer::srv::LIQUID_NEIGHBORS] = rangeBuffer;
        viscosity.uavBuffers[renderer::StructuredUavIndex(renderer::uav::LIQUID_STATE)] = next;
        Run(renderer, resources, viscosity);

        currentState = 1 - currentState;
        time += dt;
    }
};

/// @brief 11 本の計算シェーダーのうち未読込のものを読み込む。1 本でも読めなければ outError に理由を書いて false。
bool FluidGpuLiquidSolver::Impl::LoadKernels(renderer::ResourceManager& resources, std::string& outError)
{
    static_assert(sizeof(kKernelPaths) / sizeof(kKernelPaths[0]) == KernelCount,
                  "kKernelPaths must correspond 1:1 with the Kernel order.");
    for (std::size_t i = 0; i < KernelCount; ++i) {
        if (!kernels[i].IsValid()) {
            kernels[i] = resources.Shaders().Load(AssetManager::ResolveAssetPath(kKernelPaths[i]));
        }
        if (!kernels[i].IsValid()) {
            outError = std::string("Cannot load the liquid compute shader: ") + kKernelPaths[i];
            return false;
        }
    }
    return true;
}

/// @brief 湧かせ方から粒子数を決め、粒子・予測位置・ラグランジュ乗数・並べ替えの GPU バッファを作る。
bool FluidGpuLiquidSolver::Impl::CreateParticleBuffers(renderer::ResourceManager& resources, const fluid::FluidRecipe& recipe,
                                                       std::string& outError)
{
    // 粒子の枠と湧かせ方はレシピで決まるので、同じ大きさでも作り直す。
    ReleaseBuffers(resources);
    std::vector<GpuLiquidSpawn> spawns = BuildGpuLiquidEmission(recipe, kMaxParticles);
    if (spawns.empty()) {
        GpuLiquidSpawn never{};
        never.positionTime[3] = kNeverSpawn;
        spawns.push_back(never);
    }
    particleCount = static_cast<int>(spawns.size());
    sortCount = GpuLiquidSortCount(particleCount);
    const auto count = static_cast<std::uint32_t>(particleCount);
    constexpr auto kFloat4 = static_cast<std::uint32_t>(sizeof(float) * 4u);
    spawn = resources.Buffers().CreateRWStructured(spawns.data(), count * 2u, kFloat4);
    for (auto& buffer : state) {
        buffer = resources.Buffers().CreateRWStructured(nullptr, count * 2u, kFloat4);
    }
    for (auto& buffer : predicted) {
        buffer = resources.Buffers().CreateRWStructured(nullptr, count, kFloat4);
    }
    lambda = resources.Buffers().CreateRWStructured(nullptr, count, static_cast<std::uint32_t>(sizeof(float)));
    sortBuffer = resources.Buffers().CreateRWStructured(nullptr, sortCount,
                                                      static_cast<std::uint32_t>(sizeof(std::uint32_t) * 2u));
    rangeBuffer = resources.Buffers().CreateRWStructured(nullptr, count * 9u,
                                                       static_cast<std::uint32_t>(sizeof(std::uint32_t) * 2u));
    bool ok = spawn.IsValid() && lambda.IsValid() && sortBuffer.IsValid() && rangeBuffer.IsValid();
    for (const auto& buffer : state) {
        ok &= buffer.IsValid();
    }
    for (const auto& buffer : predicted) {
        ok &= buffer.IsValid();
    }
    if (!ok) {
        ReleaseBuffers(resources);
        outError = "Cannot create the liquid particle buffer (this backend is unsupported or VRAM is insufficient).";
        return false;
    }
    return true;
}

/// @brief 刻み・出力・鍵作り・並べ替えの段ごとの定数バッファを足りない分だけ作り、全部が有効か確かめる。
bool FluidGpuLiquidSolver::Impl::CreateConstantBuffers(renderer::ResourceManager& resources, std::string& outError)
{
    const std::size_t constantCount = static_cast<std::size_t>(kMaxFramesPerTick) * kMaxSubsteps;
    stepConstants.resize(constantCount);
    for (auto& constants : stepConstants)
        if (!constants.IsValid()) {
            constants = resources.Buffers().CreateConstant(sizeof(LiquidStepConstants));
        }
    if (!outputConstants.IsValid()) {
        outputConstants = resources.Buffers().CreateConstant(sizeof(LiquidStepConstants));
    }
    const auto makePass = [&](const LiquidPassConstants& value) {
        const ConstantHandle handle = resources.Buffers().CreateConstant(sizeof(LiquidPassConstants));
        if (handle.IsValid()) {
            resources.Update(handle, &value, sizeof(value));
        }
        return handle;
    };
    if (!keysFromPredicted.IsValid()) {
        keysFromPredicted = makePass({ 1u, 0u, 0u, 0u });
    }
    if (!keysFromState.IsValid()) {
        keysFromState = makePass({ 2u, 0u, 0u, 0u });
    }
    if (sortStagesFor != sortCount) {
        ReleaseSortStageConstants(resources);
        sortStages = BuildGpuLiquidSortStages(sortCount);
        for (const GpuLiquidSortStage& stage : sortStages) {
            sortStageConstants.push_back(makePass({ stage.k, stage.j, 0u, 0u }));
        }
        sortStagesFor = sortCount;
    }

    for (std::size_t index = 0; index < sortStages.size(); ++index) {
        const auto& stage = sortStages[index];
        if (!sortStageConstants[index].IsValid()) {
            sortStageConstants[index] = makePass({ stage.k, stage.j, 0u, 0u });
        }
    }
    const auto validConstants = [](const auto& handles) {
        return std::all_of(handles.begin(), handles.end(), [](const auto& handle) { return handle.IsValid(); });
    };
    if (!validConstants(stepConstants) || !validConstants(sortStageConstants)
        || !outputConstants.IsValid() || !keysFromPredicted.IsValid() || !keysFromState.IsValid()) {
        outError = "Cannot create the liquid solver constant buffer.";
        return false;
    }
    return true;
}
FluidGpuLiquidSolver::FluidGpuLiquidSolver()
    : m_impl(std::make_unique<Impl>())
{
}

FluidGpuLiquidSolver::~FluidGpuLiquidSolver() = default;

bool FluidGpuLiquidSolver::Initialize(renderer::ResourceManager& resources, const fluid::FluidRecipe& recipe, int resolution,
                                      float frameDt, float radiusScale, std::string& outError)
{
    Impl& s = *m_impl;
    if (!IsLiquidKind(recipe.kind)) {
        outError = "The GPU particle solver can only solve liquid recipes (kind = liquid).";
        return false;
    }
    s.ready = false;
    if (!s.Owned(resources)) {
        s.ReleaseOwnedHandles();
        s.epoch = resources.Lifetime().CurrentEpoch();
        s.resourceOwner = resources.GetInstanceId();
    }
    if (!s.LoadKernels(resources, outError)) {
        return false;
    }
    if (!s.CreateParticleBuffers(resources, recipe, outError)) {
        return false;
    }
    if (!s.CreateConstantBuffers(resources, outError)) {
        return false;
    }

    s.recipe = recipe;
    s.kernel = MakeGpuLiquidKernel(recipe.liquid.particleRadius);
    s.grid = MakeGpuLiquidGrid(recipe.liquid.particleRadius);
    s.resolution = std::clamp(resolution, 1, 256);
    s.frameDt = (std::max)(frameDt, 1.0e-4f);
    s.substeps = std::clamp(recipe.output.substeps, 1, kMaxSubsteps);
    s.iterations = std::clamp(recipe.liquid.solverIterations, 1, 20);
    s.splatRadius = s.kernel.radius * (std::max)(radiusScale, 0.5f);
    s.warmupFrames = fluid::FluidWarmupFrames(recipe.output.warmup, s.frameDt);
    s.ready = true;
    Restart();
    return true;
}

void FluidGpuLiquidSolver::Release(renderer::ResourceManager& resources)
{
    Impl& s = *m_impl;
    s.ReleaseBuffers(resources);
    s.ReleaseConstants(resources);
    s.kernels = {};
    s.ready = false;
}

bool FluidGpuLiquidSolver::IsReady() const
{
    return m_impl->ready;
}
int FluidGpuLiquidSolver::Resolution() const
{
    return m_impl->resolution;
}
int FluidGpuLiquidSolver::SolvedFrame() const
{
    return m_impl->steppedFrames - m_impl->warmupFrames - 1;
}

void FluidGpuLiquidSolver::Restart()
{
    Impl& s = *m_impl;
    s.time = 0.0f;
    s.steppedFrames = 0;
    s.needsClear = true;
    s.currentState = 0;
}

void FluidGpuLiquidSolver::BeginTick()
{
    m_impl->nextStepConstant = 0;
    m_impl->dispatchesThisTick = 0;
}

bool FluidGpuLiquidSolver::StepFrame(renderer::IRenderer& renderer, renderer::ResourceManager& resources)
{
    Impl& s = *m_impl;
    if (!s.Owned(resources) || !s.ready || s.nextStepConstant + static_cast<std::size_t>(s.substeps) > s.stepConstants.size()) {
        return false;
    }
    // 1 コマ目は予算を超えても進める (でないと刻みの多いレシピが永遠に進まない)。
    if (s.dispatchesThisTick > 0 && s.dispatchesThisTick + s.DispatchesPerFrame() > kDispatchBudgetPerTick) {
        return false;
    }
    const float stepDt = s.frameDt / static_cast<float>(s.substeps);
    for (int step = 0; step < s.substeps; ++step) {
        s.Step(renderer, resources, stepDt);
    }
    ++s.steppedFrames;
    return true;
}

void FluidGpuLiquidSolver::WriteVolumes(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                        renderer::ResourceHandle<renderer::TextureTag> medium,
                                        renderer::ResourceHandle<renderer::TextureTag> velocity)
{
    Impl& s = *m_impl;
    if (!s.Owned(resources) || !s.ready || !medium.IsValid() || !velocity.IsValid()) {
        return;
    }
    const LiquidStepConstants packed = s.Pack(s.time, 0.0f);
    resources.Update(s.outputConstants.Get(), &packed, sizeof(packed));
    if (s.needsClear) {
        s.ClearState(renderer, resources, s.outputConstants);
    }

    // 格子は最後の刻みの «解く前の» 予測位置で組んである。解いた後の位置で組み直してから塗る。
    const Impl::BufferHandle current = s.state[s.currentState];
    s.BuildSort(renderer, resources, s.outputConstants, s.keysFromState, current);

    const std::uint32_t groups = (static_cast<std::uint32_t>(s.resolution) + kVoxelGroupSize - 1u) / kVoxelGroupSize;
    renderer::ComputeCall splat = s.Call(Impl::Splat, s.outputConstants, groups);
    splat.dispatchY = splat.dispatchZ = groups;
    splat.srvBuffers[renderer::srv::LIQUID_PARTICLES] = current;
    splat.srvBuffers[renderer::srv::LIQUID_SORTED] = s.sortBuffer;
    splat.srvBuffers[renderer::srv::LIQUID_SPAWN] = s.spawn;
    splat.uavOutputs[renderer::uav::VOLUME_MEDIUM] = medium;
    splat.uavOutputs[renderer::uav::VOLUME_VELOCITY] = velocity;
    s.Run(renderer, resources, splat);
}

} // namespace fbzz::asset
