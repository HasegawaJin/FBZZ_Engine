/// @file    RenderParticleGpuSimulation.cpp
/// @brief   粒子 GPU シミュレーションのバッファ・スポーン・定数の準備。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include "RenderParticleExtraction.hpp"
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/ParticleConstantsCB.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleGpuSort.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include "../../../Scene/Systems/VFX/ParticleSimulationHelpers.hpp"
#include "FlowFieldGpu.hpp"
#include "../../Passes/Geometry/SceneGeometryPasses.hpp"
#include <Engine/Scene/Systems/VFX/ParticleSimulationRuntime.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitterSpace.hpp>
#include <Engine/Scene/Fields/FlowFieldFrame.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Engine/Scene/Rendering/SceneRenderResources.hpp>
#include <Engine/Fluid/Rendering/VelocityFieldAtlas.hpp>
#include <Fluid/Fields/VectorFieldAsset.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace fbzz::scene::particle_extraction_detail {

namespace {

using namespace particle_simulation_detail;

/// @brief GPU シミュレーションへ渡す力場とスポーンの StructuredBuffer を貸し出すプールの持ち主。
/// @note エミッターに 1 本ずつ持たせず、シミュレーションのたびにプールから借りる。DX12 の
/// @note 読み取り専用 StructuredBuffer は Upload ヒープへの直 memcpy のため、1 本を毎フレーム
/// @note 書き直すと GPU がまだ読んでいる前フレームの内容を上書きする (詳細は `DynamicBufferPool.hpp`)。
/// @note ResourceManager ごとに 1 つ (AcquireOwnedSystem)。Reset では ReleaseResources でプールを返す。
struct ParticleSimulationBuffers final : renderer::IGpuResourceOwner {
    renderer::DynamicStructuredBufferPool forceBuffers; ///< 力場の貸出元。
    renderer::DynamicStructuredBufferPool spawnBuffers; ///< スポーンの貸出元。

    void CreateResources(renderer::ResourceManager&) override {}

    void ReleaseResources(renderer::ResourceManager& resources) override
    {
        forceBuffers.ReleaseAll(resources);
        spawnBuffers.ReleaseAll(resources);
    }
};

/// @brief 力場バッファを借りて今フレームの内容を書き込む。
void AcquireGpuForceBuffer(ParticleEmitter& emitter,
                           const std::vector<renderer::GpuFlowField>& forces,
                           renderer::ResourceManager& resources)
{
    // 0 本でも 1 要素は借りる。要素数 0 の StructuredBuffer は作れず、
    // 未束縛の SRV は DX12 で null ディスクリプタの次元不一致になる。
    const size_t required = (std::max)(forces.size(), size_t{ 1 });
    ParticleSimulationBuffers& buffers = resources.Lifetime().AcquireOwnedSystem<ParticleSimulationBuffers>();
    emitter.runtime.gpuForceBuffer =
        buffers.forceBuffers.Acquire(resources, required, static_cast<uint32_t>(sizeof(renderer::GpuFlowField)));
    if (!forces.empty() && emitter.runtime.gpuForceBuffer.IsValid()) {
        resources.Update(emitter.runtime.gpuForceBuffer, forces.data(),
                         forces.size() * sizeof(renderer::GpuFlowField));
    }
}

void PrepareGpuParticleStorage(ParticleEmitter& emitter, int particleCapacity, renderer::ResourceManager& resources)
{
    const bool invalidResources = emitter.runtime.gpuInitialized
        && (!emitter.runtime.gpuEpoch.IsCurrent(resources)
            || !resources.Get(emitter.runtime.gpuParticleBuffer.Get()) || !resources.Get(emitter.runtime.gpuEmitterCB.Get()));
    if (emitter.runtime.gpuClearPending || invalidResources
        || (emitter.runtime.gpuInitialized && emitter.runtime.gpuCapacity != static_cast<uint32_t>(particleCapacity))) {
        ReleaseParticleSimulationGpuResources(emitter);
        emitter.runtime.gpuClearPending = false;
    }

    // バッファ未作成なら初期化 (要素ゼロで確保し CS が age>=lifetime で無視する)
    if (!emitter.runtime.gpuInitialized)
    {
        emitter.runtime.flowMinimumAge = 0.0f;
        emitter.runtime.flowMaxLifetime = 0.0f;
        emitter.runtime.flowBoundsRadius = 0.0f;
        emitter.runtime.flowSpeedBound = 0.0f;
        std::vector<GpuParticle> initialParticles(static_cast<size_t>(particleCapacity));
        // 全粒子を「死亡済み」で初期化
        for (auto& particle : initialParticles) {
            particle.age = particle.lifetime = 1.0f;
        }
        emitter.runtime.gpuParticleBuffer = resources.Buffers().CreateRWStructured(
            initialParticles.data(), static_cast<uint32_t>(particleCapacity), sizeof(GpuParticle));

        emitter.runtime.gpuEmitterCB = resources.Buffers().CreateConstant(sizeof(renderer::GpuParticleEmitterCB));
        emitter.runtime.gpuWriteHead     = 0;
        emitter.runtime.gpuSpawnCount    = 0;
        emitter.runtime.gpuEpoch         = resources.Lifetime().CurrentEpoch();
        emitter.runtime.gpuCapacity      = static_cast<uint32_t>(particleCapacity);
        emitter.runtime.gpuInitialized   = true;
    }
}

std::vector<GpuSpawnEntry> CollectGpuParticleSpawns(ParticleEmitter& emitter, const Transform& transform,
    const AnimatorComponent* animator, bool canEmit, float deltaTime, int particleCapacity)
{
    // SubEmitter からの «発火元つき» スポーンは GPU 経路では出せない (InitGpuSpawnEntry は
    // 位置と速度の上書きを持たない)。捨てないと、GPU のエミッターを SubEmitter に指した
    // 構成で古い発火位置が溜まり続ける。
    emitter.runtime.injectedSpawns.clear();
    // 今フレームのスポーンエントリを構築
    std::vector<GpuSpawnEntry> spawns;
    if (!canEmit && emitter.runtime.burstPending <= 0) {
        emitter.runtime.emitAccum = 0.0f;
        return spawns;
    }

    const int burstCount = (std::min)((std::max)(emitter.runtime.burstPending, 0), particleCapacity);
    emitter.runtime.burstPending = 0;
    for (int burstIndex = 0; burstIndex < burstCount; ++burstIndex) {
        GpuSpawnEntry spawn;
        InitGpuSpawnEntry(spawn, emitter, transform, animator);
        spawns.push_back(spawn);
    }
    if (!canEmit) {
        return spawns;
    }

    // CPU 経路と同じ LOD 係数を連続の発生レートへ掛ける。
    emitter.runtime.emitAccum += emitter.settings.emitRate * emitter.runtime.lodRateScale
        * EmitRateCurveScale(emitter) * deltaTime;
    while (emitter.runtime.emitAccum >= 1.0f && static_cast<int>(spawns.size()) < particleCapacity) {
        emitter.runtime.emitAccum -= 1.0f;
        GpuSpawnEntry spawn;
        InitGpuSpawnEntry(spawn, emitter, transform, animator);
        spawns.push_back(spawn);
    }
    return spawns;
}

/// @brief 今回のスポーンを含めて、粒子が届き得る範囲 (球と速さ・寿命の上限) を更新する。
void GrowFlowBoundsWithSpawns(ParticleEmitter& emitter, const Transform& transform, const std::vector<GpuSpawnEntry>& spawns)
{
    // 前回の移動上限で膨らませた球を引き継ぎ、今回の実スポーンを追加する。
    if (emitter.runtime.flowMinimumAge >= emitter.runtime.flowMaxLifetime) {
        emitter.runtime.flowBoundsCenter = TransformEmitterPoint(transform, emitter.settings.emitPosition);
        emitter.runtime.flowBoundsRadius = 0.0f;
        emitter.runtime.flowSpeedBound = 0.0f;
        emitter.runtime.flowMinimumAge = 0.0f;
        emitter.runtime.flowMaxLifetime = 0.0f;
    }
    for (const auto& spawn : spawns) {
        emitter.runtime.flowBoundsRadius = (std::max)(emitter.runtime.flowBoundsRadius,
            (spawn.position - emitter.runtime.flowBoundsCenter).Length());
        emitter.runtime.flowSpeedBound = (std::max)(emitter.runtime.flowSpeedBound, spawn.velocity.Length());
        emitter.runtime.flowMinimumAge = 0.0f;
        emitter.runtime.flowMaxLifetime = (std::max)(emitter.runtime.flowMaxLifetime, spawn.lifetime);
    }
}

/// @brief スポーンバッファを借りて CPU → GPU 転送する。
void UploadGpuParticleSpawns(ParticleEmitter& emitter, const std::vector<GpuSpawnEntry>& spawns,
    renderer::ResourceManager& resources)
{
    // 0 件でも 1 要素は借りる (t15 を空にしない)。
    ParticleSimulationBuffers& buffers = resources.Lifetime().AcquireOwnedSystem<ParticleSimulationBuffers>();
    emitter.runtime.gpuSpawnBuffer = buffers.spawnBuffers.Acquire(
        resources, (std::max)(spawns.size(), size_t{ 1 }), static_cast<uint32_t>(sizeof(GpuSpawnEntry)));
    if (!emitter.runtime.gpuSpawnBuffer.IsValid()) {
        emitter.runtime.gpuSpawnCount = 0;
    }
    if (emitter.runtime.gpuSpawnCount > 0) {
        resources.Update(emitter.runtime.gpuSpawnBuffer, spawns.data(),
                         emitter.runtime.gpuSpawnCount * sizeof(GpuSpawnEntry));
    }
}

void StageGpuParticleSpawns(const GpuEmitterRequest& request, int particleCapacity, renderer::ResourceManager& resources)
{
    ParticleEmitter& emitter = request.emitter;
    const auto spawns = CollectGpuParticleSpawns(emitter, request.transform, request.animator,
        request.canEmit, request.deltaTime, particleCapacity);
    GrowFlowBoundsWithSpawns(emitter, request.transform, spawns);
    emitter.runtime.gpuSpawnCount = static_cast<uint32_t>(spawns.size());
    UploadGpuParticleSpawns(emitter, spawns, resources);
}

/// @brief カーブを GPU 定数へ詰める。有効キーより先は最終キーの時刻と値で埋める。
auto PackParticleSimulationCurve(const renderer::ParticleCurve& curve)
{
    constexpr size_t KEYS_PER_VECTOR = 2;
    std::array<math::Vector4, renderer::kMaxParticleCurveKeys / KEYS_PER_VECTOR> packed;
    const size_t last = static_cast<size_t>(
        (std::max)(1u, (std::min)(curve.keyCount, renderer::kMaxParticleCurveKeys)) - 1u);
    for (size_t group = 0; group < packed.size(); ++group) {
        const size_t first = group * KEYS_PER_VECTOR;
        const auto& firstKey = curve.keys[(std::min)(first, last)];
        const auto& secondKey = curve.keys[(std::min)(first + 1u, last)];
        packed[group] = {firstKey.time, firstKey.value, secondKey.time, secondKey.value};
    }
    return packed;
}

/// @brief フリップブックのフレーム範囲を CPU 経路・Inspector プレビューと同じ関数で丸めて詰める。
void FillFlipbookConstants(renderer::GpuParticleEmitterCB& constants, const ParticleEmitter& emitter)
{
    // 丸めは CPU 経路・Inspector プレビューと同じ関数で行う (end = 0 を «最後まで» と読む等)。
    const asset::FlipbookFrameRange range =
        asset::ResolveFlipbookRange(emitter.runtime.material.flipbook);
    constants.spriteColumns    = static_cast<uint32_t>(range.columns);
    constants.spriteRows       = static_cast<uint32_t>(range.rows);
    constants.spriteStartFrame = static_cast<uint32_t>(range.first);
    constants.spriteEndFrame   = static_cast<uint32_t>(range.last);
    constants.flipbookMode = static_cast<uint32_t>(emitter.runtime.material.flipbook.flipbookMode);
    constants.flipbookFramesPerSecond = (std::max)(emitter.runtime.material.flipbook.flipbookFramesPerSecond, 0.0f);
    // 周回と放射は gParticleForces (Vortex / Source) 側へ移った。CB の orbitalAxis /
    // orbitalVelocity / radialVelocity は誰も書かない死んだ枠で、cb{} のゼロ初期化のまま
    // GPU へ渡る (書いていた 0 と同じ値)。フィールド自体は残す ─ この CB は
    // ParticleGpuSim.cs.hlsl と 1 バイト単位で対で、途中を削ると以降の全オフセットがずれる。
    constants.spriteRandomFlags = (emitter.runtime.material.flipbook.spriteRandomStartFrame ? 1u : 0u)
        | (emitter.runtime.material.flipbook.spriteRandomRow ? 2u : 0u);
}

/// @brief エミッター位置・色・サイズなど、フレームごとの基本値を詰める。
void FillBasicSimulationConstants(renderer::GpuParticleEmitterCB& constants, const ParticleEmitter& emitter,
    const Transform& transform, float deltaTime, float time, int particleCapacity)
{
    constants.emitterPos      = TransformEmitterPoint(transform, emitter.settings.emitPosition);
    constants.deltaTime       = deltaTime;
    // 乱流・周回・放射は専用スロットではなく gFlowFields へ入る。
    // 重力と結合係数は «媒質の運動ではない» のでエミッターの値をそのまま渡す。
    constants.gravity         = emitter.settings.gravity;
    constants.maxParticles    = static_cast<uint32_t>(particleCapacity);
    constants.colorStart      = emitter.settings.colorStart;
    constants.colorEnd        = emitter.settings.colorEnd;
    constants.spawnCount      = emitter.runtime.gpuSpawnCount;
    constants.spawnOffset     = emitter.runtime.gpuWriteHead;
    constants.colorCurvePower = emitter.settings.colorCurvePower;
    constants.flowCoupling    = emitter.settings.flowCoupling;
    constants.sizeStart       = emitter.settings.sizeStart;
    constants.sizeEnd         = emitter.settings.sizeEnd;
    constants.sizeCurvePower  = emitter.settings.sizeCurvePower;
    constants.time           = time;
    // 乱流は gParticleForces 側へ
    constants.noiseStrength  = 0.0f;
    constexpr float LEGACY_NOISE_FREQUENCY = 0.5f;
    constants.noiseFrequency = LEGACY_NOISE_FREQUENCY;
    constants.noiseSpeed     = 1.0f;
}

/// @brief 流れの影響で粒子が届き得る範囲 (速さ・半径・最小年齢の上限) を更新する。
void AdvanceFlowBounds(ParticleEmitter& emitter, const std::vector<ActiveFlowField>& emitterForces, float deltaTime)
{
    float flowSpeedBound = 0.0f;
    for (const auto& field : emitterForces) {
        flowSpeedBound += FlowSpeedBound(field);
    }
    // 緩和は凸結合なので、重力後の速さと合成流速の大きい方が次の速さの上限になる。
    constexpr float FLOW_SPEED_ROUNDING_MARGIN = 1.00001f;
    constexpr float FLOW_RADIUS_ROUNDING_MARGIN = 1.0e-4f;
    emitter.runtime.flowSpeedBound = (std::max)(
        emitter.runtime.flowSpeedBound + emitter.settings.gravity.Length() * std::abs(deltaTime), flowSpeedBound)
        * FLOW_SPEED_ROUNDING_MARGIN;
    // 任意の速度カーブの上限が未確定ならカリングを無効化して粒子を取りこぼさない。
    if (emitter.settings.useVelocityCurve) {
        emitter.runtime.flowBoundsRadius = std::numeric_limits<float>::infinity();
    }
    else {
        emitter.runtime.flowBoundsRadius += emitter.runtime.flowSpeedBound * std::abs(deltaTime)
            + FLOW_RADIUS_ROUNDING_MARGIN;
    }
    // GPU と同じ加算で最小年齢を進める。残り寿命の減算では丸めが違い、早く球を捨て得る。
    emitter.runtime.flowMinimumAge += deltaTime;
}

/// @brief 内蔵の流れとシーンの場を 1 本の StructuredBuffer へ詰め、本数を定数へ書く。
void FillFlowForceConstants(renderer::GpuParticleEmitterCB& constants, const GpuEmitterRequest& request,
    const RenderViewInputs& context)
{
    ParticleEmitter& emitter = request.emitter;
    // 内蔵の流れもシーンの場も同じ StructuredBuffer へ詰める。CS 側は届いた分を全部
    // 合流させればよい。本数の上限は無いので «場が捨てられて粒子が流れない» は起きない。
    std::vector<ActiveFlowField> emitterForces;
    ResolveEmitterForces(emitter, request.transform, request.flowFields, emitterForces, true);
    AdvanceFlowBounds(emitter, emitterForces, request.deltaTime);

    std::vector<renderer::GpuFlowField> gpuForces;
    gpuForces.reserve(emitterForces.size());
    for (const ActiveFlowField& f : emitterForces) {
        gpuForces.push_back(PackGpuFlowField(f, context.resources));
    }
    constants.flowFieldCount = static_cast<uint32_t>(gpuForces.size());
    AcquireGpuForceBuffer(emitter, gpuForces, context.resources);
}

/// @brief カーブの有効キー数 (1 以上、上限まで) を返す。
float CurveKeyCount(const renderer::ParticleCurve& curve)
{
    return static_cast<float>(
        (std::max)(1u, (std::min)(curve.keyCount, renderer::kMaxParticleCurveKeys)));
}

/// @brief 黒体モードを焼き込んだ実効グラデーションを GPU 定数へ詰める。CPU 経路も同じ runtimeGradient を見る。
void FillGradientConstants(renderer::GpuParticleEmitterCB& constants, const ParticleEmitter& emitter)
{
    const auto& gradient = emitter.runtime.runtimeGradient;
    const size_t lastGradientKey = static_cast<size_t>(
        (std::max)(1u, (std::min)(gradient.keyCount, renderer::kMaxParticleCurveKeys)) - 1u);
    const auto gradientTime = [&](size_t index) {
        return gradient.keys[(std::min)(index, lastGradientKey)].time;
    };
    const auto packGradientTimes = [&gradientTime](size_t first) {
        return math::Vector4{gradientTime(first), gradientTime(first + 1), gradientTime(first + 2), gradientTime(first + 3)};
    };
    constexpr size_t GRADIENT_KEYS_PER_GROUP = 4;
    constants.gradientTimes = packGradientTimes(0);
    constants.gradientTimes47 = packGradientTimes(GRADIENT_KEYS_PER_GROUP);
    for (size_t index = 0; index < GRADIENT_KEYS_PER_GROUP; ++index) {
        constants.gradientColors[index] = gradient.keys[(std::min)(index, lastGradientKey)].color;
        constants.gradientColors47[index] =
            gradient.keys[(std::min)(index + GRADIENT_KEYS_PER_GROUP, lastGradientKey)].color;
    }
    // z = 補間色空間 (ParticleColorSpace)。EvaluateGradient8 がこれを見て CPU と同じ空間で混ぜる。
    constants.gradientMeta = { static_cast<float>(lastGradientKey + 1),
                        static_cast<float>(gradient.interpolation),
                        static_cast<float>(gradient.colorSpace), 0.0f };
}

/// @brief over-lifetime カーブ 4 本 (サイズ・速度・回転・drag) の有効フラグ・キー・補間モードを詰める。
void FillCurveConstants(renderer::GpuParticleEmitterCB& constants, const ParticleEmitter& emitter)
{
    constants.curveFlags = {
        emitter.settings.useSizeCurve ? 1.0f : 0.0f,
        emitter.settings.useVelocityCurve ? 1.0f : 0.0f,
        emitter.settings.useColorGradient ? 1.0f : 0.0f,
        emitter.runtime.material.flipbook.flipbookFrameBlending ? 1.0f : 0.0f
    };
    const auto sizeKeys = PackParticleSimulationCurve(emitter.settings.sizeCurve);
    constants.sizeCurveKeys01 = sizeKeys[0];
    constants.sizeCurveKeys23 = sizeKeys[1];
    constants.sizeCurveKeys45 = sizeKeys[2];
    constants.sizeCurveKeys67 = sizeKeys[3];
    const auto velocityKeys = PackParticleSimulationCurve(emitter.settings.velocityCurve);
    constants.velocityCurveKeys01 = velocityKeys[0];
    constants.velocityCurveKeys23 = velocityKeys[1];
    constants.velocityCurveKeys45 = velocityKeys[2];
    constants.velocityCurveKeys67 = velocityKeys[3];
    // over-lifetime モジュール (回転カーブ / drag カーブ / 周回・放射)
    constants.curveFlags2 = {
        emitter.settings.useRotationCurve ? 1.0f : 0.0f,
        emitter.settings.useDragCurve ? 1.0f : 0.0f,
        0.0f, 0.0f
    };
    const auto rotationKeys = PackParticleSimulationCurve(emitter.settings.rotationCurve);
    constants.rotationCurveKeys01 = rotationKeys[0];
    constants.rotationCurveKeys23 = rotationKeys[1];
    constants.rotationCurveKeys45 = rotationKeys[2];
    constants.rotationCurveKeys67 = rotationKeys[3];
    const auto dragKeys = PackParticleSimulationCurve(emitter.settings.dragCurve);
    constants.dragCurveKeys01 = dragKeys[0];
    constants.dragCurveKeys23 = dragKeys[1];
    constants.dragCurveKeys45 = dragKeys[2];
    constants.dragCurveKeys67 = dragKeys[3];
    // 4 本のカーブの有効キー数と補間モード。GPU 側はこれを見て CPU と同じ区間を選ぶ。
    constants.curveKeyCounts = {
        CurveKeyCount(emitter.settings.sizeCurve), CurveKeyCount(emitter.settings.velocityCurve),
        CurveKeyCount(emitter.settings.rotationCurve), CurveKeyCount(emitter.settings.dragCurve)
    };
    constants.curveModes = {
        static_cast<float>(emitter.settings.sizeCurve.interpolation),
        static_cast<float>(emitter.settings.velocityCurve.interpolation),
        static_cast<float>(emitter.settings.rotationCurve.interpolation),
        static_cast<float>(emitter.settings.dragCurve.interpolation)
    };
}

/// @brief 深度コリジョン用の射影行列・画面サイズ・厚み・反発を詰める。
void FillDepthCollisionConstants(renderer::GpuParticleEmitterCB& constants, const ParticleEmitter& emitter,
    const RenderViewInputs& context)
{
    // 深度コリジョンは深度バッファを screen space で引くので、それを焼いたのと同じ
    // (TAA ジッター込みの) 行列で射影しないと当たり位置が半ピクセルずれる。
    constants.viewProjection = renderer::MakeJitteredViewProjection(context.camera, context.taaJitterNdcX, context.taaJitterNdcY);
    constants.screenWidth = static_cast<float>(context.width);
    constants.screenHeight = static_cast<float>(context.height);
    constexpr float MIN_DEPTH_THICKNESS = 0.001f;
    constexpr float DEPTH_THICKNESS_PER_RADIUS = 0.002f;
    constants.depthThickness = (std::max)(MIN_DEPTH_THICKNESS, emitter.settings.collisionRadius * DEPTH_THICKNESS_PER_RADIUS);
    constants.depthBounciness = std::clamp(emitter.settings.collisionBounciness, 0.0f, 1.0f);
    constants.depthCollision = emitter.settings.collisionMode == ParticleCollisionMode::Depth ? 1u : 0u;
    constants.depthResponse = static_cast<std::uint32_t>(emitter.settings.collisionResponse);
    constants.depthDamping = std::clamp(emitter.settings.collisionDamping, 0.0f, 1.0f);
}

renderer::GpuParticleEmitterCB BuildGpuSimulationConstants(const GpuEmitterRequest& request, int particleCapacity,
    const RenderViewInputs& context)
{
    ParticleEmitter& emitter = request.emitter;
    // CS 用定数バッファ更新
    renderer::GpuParticleEmitterCB constants{};
    FillBasicSimulationConstants(constants, emitter, request.transform, request.deltaTime, request.time, particleCapacity);
    FillFlipbookConstants(constants, emitter);
    FillFlowForceConstants(constants, request, context);
    FillCurveConstants(constants, emitter);
    FillGradientConstants(constants, emitter);
    FillDepthCollisionConstants(constants, emitter, context);
    return constants;
}

void PrepareGpuParticleSort(ParticleEmitter& emitter, uint32_t sortCapacity, renderer::ResourceManager& resources)
{
    auto& runtime = emitter.runtime;
    if (sortCapacity == 0) {
        if (runtime.gpuSortBuffer.IsValid()) {
            resources.Release(runtime.gpuSortBuffer.Get());
            runtime.gpuSortBuffer = {};
            runtime.gpuSortCapacity = 0;
        }
        return;
    }

    // 容量が変わったら既存のバッファを返し、新しい容量でソートキーと粒子添字を確保する。
    if (!runtime.gpuSortBuffer.IsValid() || runtime.gpuSortCapacity != sortCapacity) {
        if (runtime.gpuSortBuffer.IsValid()) {
            resources.Release(runtime.gpuSortBuffer.Get());
        }
        runtime.gpuSortBuffer = resources.Buffers().CreateRWStructured(
            nullptr, sortCapacity, static_cast<uint32_t>(sizeof(uint32_t) * 2u));
        runtime.gpuSortCapacity = sortCapacity;
    }
    if (!runtime.gpuSortCB.IsValid()) {
        runtime.gpuSortCB = resources.Buffers().CreateConstant(sizeof(renderer::GpuParticleSortCB));
    }
}

} // namespace

void PrepareGpuEmitter(const GpuEmitterRequest& request, const RenderViewInputs& context,
    renderer::RenderParticleInput& input)
{
    auto& resources = context.resources;
    auto& handles         = context.handles;
    ParticleEmitter& emitter = request.emitter;

    if (!handles.particleGpuSimCS.IsValid() || !handles.particleGpuShader.IsValid()) {
        return;
    }

    const int particleCapacity = (std::max)(emitter.settings.maxParticles, 1);

    PrepareGpuParticleStorage(emitter, particleCapacity, resources);

    const bool simulateThisFrame = emitter.runtime.lastGpuSimulationFrame != context.frameCount;
    if (simulateThisFrame) {
        emitter.runtime.lastGpuSimulationFrame = context.frameCount;
        StageGpuParticleSpawns(request, particleCapacity, resources);
        input.simulation = BuildGpuSimulationConstants(request, particleCapacity, context);
        input.simulate = true;
        emitter.runtime.gpuWriteHead = (emitter.runtime.gpuWriteHead + emitter.runtime.gpuSpawnCount)
            % static_cast<uint32_t>(particleCapacity);
    }
    input.runtime.gpuParticleBuffer = emitter.runtime.gpuParticleBuffer;
    if (input.simulate) {
        input.runtime.gpuEmitterCB = emitter.runtime.gpuEmitterCB;
        input.runtime.gpuSpawnBuffer = emitter.runtime.gpuSpawnBuffer;
        input.runtime.gpuForceBuffer = emitter.runtime.gpuForceBuffer;
        input.velocityField = asset::VelocityFieldAtlas::Texture(resources);
    }
    // 予算のないビューでもシミュレーションを公開する。描画専用のソートとメッシュは用意しない。
    if (input.drawCount == 0) {
        return;
    }
    PrepareGpuParticleSort(emitter, request.sortCapacity, resources);
    const MeshRenderer* meshParticleRenderer = request.meshParticleRenderer;
    if (meshParticleRenderer && meshParticleRenderer->enabled && meshParticleRenderer->mesh && !meshParticleRenderer->mesh->isSkinned) {
        const auto& mesh = *meshParticleRenderer->mesh;
        input.meshVertices = mesh.vertexBuffer;
        input.meshIndices = mesh.indexBuffer;
        input.meshIndexCount = mesh.indexCount;
        input.meshVertexCount = mesh.vertexCount;
    }
}

} // namespace fbzz::scene::particle_extraction_detail
