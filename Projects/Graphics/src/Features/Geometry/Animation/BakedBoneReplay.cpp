/// @file    BakedBoneReplay.cpp
/// @brief   GPU-resident skeletal samples and independent palette replay using existing RHI pools.
/// @author  Hasegawa Jin
/// @date    2026-10-12
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Animation/BakedBoneReplay.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <cmath>
#include <limits>
#include <mutex>

namespace fbzz::renderer {
namespace {
struct ReplayProgram {
    ResourceHandle<ShaderTag> shader; ///< 再生のコンピュートシェーダー。
    ResourceHandle<ConstantBufferTag> constants; ///< 再生の定数バッファ。
};
struct ReplayConstants {
    math::Matrix4 rootInverse;  ///< ルートの逆行列。
    uint32_t nodes, bones, samples, rows;  ///< ノード数・骨数・サンプル数・行数。
};
static_assert(sizeof(ReplayConstants) == 80);

/// @brief 骨姿勢の再生が ResourceManager ごとに 1 つ持つパレット・行の貸出プールと再生プログラムの持ち主。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、Reset では ReleaseResources で返して次の再生で作り直す。
/// @note 再生と解放の直列化に mutex を持つ。解放は描画スレッドへの同期待ちに入り得るため、
/// @note       mutex を持ったまま資源を返してはならない (ReleaseResources は状態を退避してから mutex の外で返す)。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
class BoneReplaySystem final : public IGpuResourceOwner {
public:
    void CreateResources(ResourceManager&) override {}

    void ReleaseResources(ResourceManager& resources) override
    {
        DynamicRWStructuredBufferPool palettes;
        DynamicStructuredBufferPool rows;
        ReplayProgram retired;
        {
            std::lock_guard lock(mutex);
            palettes = std::move(palettePool);
            rows = std::move(rowPool);
            retired = program;
            program = {};
        }
        // 返却は描画スレッドへ同期して待つことがある。再生側が同じ mutex を待っていても止まらないよう、ここでは持たない。
        palettes.ReleaseAll(resources);
        rows.ReleaseAll(resources);
        if (retired.shader.IsValid()) {
            resources.Release(retired.shader);
        }
        if (retired.constants.IsValid()) {
            resources.Release(retired.constants);
        }
    }

    /// @note 編集のポンプからの解放は、描画スレッドの再生と重なり得る。再生は全体をこの mutex の下で行う。
    std::recursive_mutex mutex; ///< 再生と状態の退避を直列化する。
    DynamicRWStructuredBufferPool palettePool; ///< 骨パレットの貸出元。
    DynamicStructuredBufferPool rowPool; ///< 再生行の貸出元。
    ReplayProgram program; ///< 再生プログラム。使う時に作る。
};

bool BoneReplayValidBuffer(ResourceManager& resources, ResourceHandle<StructuredBufferTag> h, uint32_t count, uint32_t stride)
{
    const auto* b = resources.Get(h);
    return b && b->GetStride() == stride && b->GetElementCount() >= count && b->GetSize() / stride >= count;
}
bool BoneReplayValidOffset(uint32_t offset, uint32_t nodes, uint32_t samples)
{
    return samples >= nodes && offset <= samples - nodes && offset % nodes == 0;
}
}

BoneReplayGpuAsset::~BoneReplayGpuAsset()
{
    auto* resources = ResourceLifetime::FindOwner(owner);
    if (!resources || !epoch.IsCurrent(*resources)) {
        return;
    }
    if (samples.IsValid()) {
        resources->Release(samples);
    }
    if (nodes.IsValid()) {
        resources->Release(nodes);
    }
    if (bindings.IsValid()) {
        resources->Release(bindings);
    }
}

std::unique_ptr<BoneReplayGpuAsset> UploadBakedBoneReplay(ResourceManager& resources,
    const BoneReplaySource& source, BoneReplayStatus& status)
{
    status = BoneReplayStatus::INVALID_SOURCE;
    // サンプル数をノード数で割る前に、GPU の骨格上限内であることを確認する。
    if (!source.nodeCount || source.nodeCount > 1024 || !source.boneCount || source.boneCount > 128) {
        return {};
    }
    const size_t sampleCount = source.samples.size() / 48;
    const bool wholeFrames = !source.samples.empty() && source.samples.size() % 48 == 0
        && sampleCount <= UINT32_MAX && sampleCount % source.nodeCount == 0;
    if (!wholeFrames) {
        return {};
    }
    if (source.nodes.size() != static_cast<uint64_t>(source.nodeCount) * 16
        || source.bindings.size() != static_cast<uint64_t>(source.boneCount) * 80) {
        return {};
    }

    // 三つの表を受け渡す所有元と世代を記録し、すべてのアップロード後に照合する。
    auto asset = std::make_unique<BoneReplayGpuAsset>();
    asset->owner = resources.GetInstanceId();
    asset->epoch = resources.Lifetime().CurrentEpoch();
    asset->nodeCount = source.nodeCount;
    asset->boneCount = source.boneCount;
    asset->sampleCount = static_cast<uint32_t>(sampleCount);
    asset->rootInverse = source.rootInverse;
    asset->samples = resources.Buffers().CreateGpuLocalStructured(source.samples.data(), asset->sampleCount, 48);
    asset->nodes = resources.Buffers().CreateGpuLocalStructured(source.nodes.data(), asset->nodeCount, 16);
    asset->bindings = resources.Buffers().CreateGpuLocalStructured(source.bindings.data(), asset->boneCount, 80);
    const auto matchesResourceEpoch = [&] {
        return asset->owner == resources.GetInstanceId() && asset->epoch.IsCurrent(resources);
    };
    const bool readyInSameEpoch = matchesResourceEpoch()
        && BoneReplayValidBuffer(resources, asset->samples, asset->sampleCount, 48)
        && BoneReplayValidBuffer(resources, asset->nodes, asset->nodeCount, 16)
        && BoneReplayValidBuffer(resources, asset->bindings, asset->boneCount, 80)
        && matchesResourceEpoch();
    if (!readyInSameEpoch) {
        // 生成中にリセットされると新世代の表も混ざり得るため、返されたハンドルを個別に解放する。
        resources.Release(asset->samples);
        resources.Release(asset->nodes);
        resources.Release(asset->bindings);
        asset->samples = {};
        asset->nodes = {};
        asset->bindings = {};
        status = BoneReplayStatus::RESOURCE_FAILED;
        return {};
    }
    asset->residentBytes = source.samples.size() + source.nodes.size() + source.bindings.size();
    status = BoneReplayStatus::OK;
    return asset;
}

BoneReplayResult ReplayBakedBones(RenderPassContext& ctx, const BoneReplayGpuAsset& asset,
                                 std::span<const BoneReplayRow> rows, ResourceHandle<ShaderTag> shaderOverride)
{
    BoneReplaySystem& system = ctx.resources.Lifetime().AcquireOwnedSystem<BoneReplaySystem>();
    std::lock_guard lock(system.mutex);
    BoneReplayResult result;
    if (!ctx.info.GetCapabilities().bindless) {
        return result;
    }
    result.status = BoneReplayStatus::INVALID_SOURCE;
    if (asset.owner != ctx.resources.GetInstanceId() || !asset.epoch.IsCurrent(ctx.resources)) {
        return result;
    }
    if (!asset.nodeCount || asset.nodeCount > 1024 || !asset.boneCount || asset.boneCount > 128) {
        return result;
    }
    if (!BoneReplayValidBuffer(ctx.resources, asset.samples, asset.sampleCount, 48)
        || !BoneReplayValidBuffer(ctx.resources, asset.nodes, asset.nodeCount, 16)
        || !BoneReplayValidBuffer(ctx.resources, asset.bindings, asset.boneCount, 80)) {
        return result;
    }

    // 各行で参照するフレームと補間係数を検証してから、GPU の出力を用意する。
    result.status = BoneReplayStatus::INVALID_ROW;
    if (rows.empty() || rows.size() > 65535 || rows.size() > UINT32_MAX / asset.boneCount) {
        return result;
    }
    const auto isUnitWeight = [](float value) {
        return std::isfinite(value) && value >= 0.0f && value <= 1.0f;
    };
    for (const auto& row : rows) {
        const bool validSourceFrames = BoneReplayValidOffset(row.first, asset.nodeCount, asset.sampleCount)
            && BoneReplayValidOffset(row.second, asset.nodeCount, asset.sampleCount);
        if (!validSourceFrames) {
            return result;
        }
        const bool validTargetFrames = BoneReplayValidOffset(row.targetFirst, asset.nodeCount, asset.sampleCount)
            && BoneReplayValidOffset(row.targetSecond, asset.nodeCount, asset.sampleCount);
        if (!validTargetFrames) {
            return result;
        }
        if (row.padding || !isUnitWeight(row.alpha) || !isUnitWeight(row.targetAlpha) || !isUnitWeight(row.blendWeight)) {
            return result;
        }
    }
    ReplayProgram& program = system.program;
    if (!shaderOverride.IsValid() && !ctx.resources.Get(program.shader)) {
        program.shader = ctx.resources.Shaders().Load("Assets/Shaders/Pipeline/Skinning/BakedBoneReplay.cs.hlsl");
    }
    const auto shader = shaderOverride.IsValid() ? shaderOverride : program.shader;
    if (!ctx.resources.Get(program.constants)) {
        program.constants = ctx.resources.Buffers().CreateConstant(sizeof(ReplayConstants));
    }
    const auto palette = system.palettePool.Acquire(ctx.resources, rows.size() * asset.boneCount, sizeof(math::Matrix4));
    const auto rowBuffer = system.rowPool.Acquire(ctx.resources, rows.size(), sizeof(BoneReplayRow));
    result.status = BoneReplayStatus::RESOURCE_FAILED;
    const auto* output = ctx.resources.Get(palette);
    if (!ctx.resources.Get(shader) || !ctx.resources.Get(program.constants) || !rowBuffer.IsValid()
        || !output || output->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX) {
        return result;
    }
    const ReplayConstants constants{asset.rootInverse, asset.nodeCount, asset.boneCount, asset.sampleCount, static_cast<uint32_t>(rows.size())};
    ctx.resources.Update(program.constants, &constants, sizeof(constants));
    ctx.resources.Update(rowBuffer, rows.data(), rows.size_bytes());
    ComputeCall call;
    call.shader = shader;
    call.constantBuffers[cb::BAKE_REPLAY] = program.constants;
    call.srvBuffers[srv::BAKE_SAMPLES] = asset.samples;
    call.srvBuffers[srv::BAKE_NODES] = asset.nodes;
    call.srvBuffers[srv::BAKE_BINDINGS] = asset.bindings;
    call.srvBuffers[srv::BAKE_ROWS] = rowBuffer;
    call.uavBuffers[StructuredUavIndex(uav::BAKE_PALETTE)] = palette;
    call.dispatchX = (asset.boneCount - 1) / 64 + 1;
    call.dispatchY = static_cast<uint32_t>(rows.size());
    result.status = BoneReplayStatus::DISPATCH_FAILED;
    if (!ctx.commands.TryDispatch(call, ctx.resources)) {
        return result;
    }
    result.status = BoneReplayStatus::OK;
    result.palette = palette;
    result.rowUploadBytes = rows.size_bytes() + sizeof(constants);
    result.dispatchCount = 1;
    return result;
}

void ReleaseBakedBoneReplayCaches(ResourceManager& resources)
{
    // 持ち主が無ければ何も借りていない。解放のために作らない。
    if (auto* system = resources.Lifetime().TryGetOwnedSystem<BoneReplaySystem>()) {
        system->ReleaseResources(resources);
    }
}
}
