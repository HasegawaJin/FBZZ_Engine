/// @file    BoneBakeSkinning.cpp
/// @brief   種別間で共有する常駐局所 TRS の再生を、既存のスキニングバッチへ接続する。
/// @author  Hasegawa Jin
/// @date    2026-10-12
#include "BoneBakeSkinning.hpp"
#include <Engine/Scene/Animation/BoneBakeRuntime.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Graphics/Features/Geometry/Animation/BakedBoneReplay.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <map>
#include <memory>
#include <vector>

namespace fbzz::scene {
namespace {
using BoneBakeSkinPairKey = std::pair<const asset::BakedBoneAnimation*, const asset::BakedBoneAnimation*>;
struct BoneBakeSkinPairAsset {
    std::shared_ptr<const asset::BakedBoneAnimation> source, target;
    std::unique_ptr<renderer::BoneReplayGpuAsset> gpu;
    uint32_t targetOffset = 0;
};
constexpr uint64_t BONE_BAKE_GPU_CACHE_BUDGET = 256ull * 1024ull * 1024ull;

/// @brief ボーンベイク再生の GPU 資源 (クリップ対ごとのアトラス) を ResourceManager ごとに 1 つ持つ持ち主。
/// @note Reset ではフックで返してから作り直されるため、リセット世代を比べて作り直す必要がない。
/// @note アセットの世代 (AssetManager::GetAssetGeneration) が変わったときは、呼び出し側が Refresh で捨てる。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
class BoneBakeSkinOwner final : public renderer::IGpuResourceOwner {
public:
    void CreateResources(renderer::ResourceManager&) override { ResetState(); }
    void ReleaseResources(renderer::ResourceManager&) override { ResetState(); }

    /// @brief アセット世代が変わっていたらキャッシュを捨てる。
    /// @param[in] generation 現在の AssetManager::GetAssetGeneration。
    void Refresh(int generation)
    {
        if (assetGeneration != generation) {
            ResetState();
            assetGeneration = generation;
        }
    }

    std::map<BoneBakeSkinPairKey, std::shared_ptr<BoneBakeSkinPairAsset>> assets; ///< クリップ対ごとの常駐アトラス。
    std::map<std::pair<const asset::Model*, const asset::BakedBoneAnimation*>, bool> lodCompatibility; ///< モデルとクリップの互換判定。
    uint64_t residentBytes = 0; ///< 常駐アトラスの合計バイト数。
    int assetGeneration = -1; ///< キャッシュを作ったときのアセット世代。
    uint64_t resetCount = 0; ///< 捨てた回数。GPU 資源の作成中にリセットが走ったかの確認に使う。

private:
    void ResetState()
    {
        // 資源の破棄が描画実行器に入る前に、空のキャッシュを公開する。
        auto retiredAssets = std::move(assets);
        assets.clear();
        lodCompatibility.clear();
        residentBytes = 0;
        assetGeneration = -1;
        ++resetCount;
    }
};

BoneBakeSkinOwner& SkinOwner(renderer::ResourceManager& resources)
{
    return resources.Lifetime().AcquireOwnedSystem<BoneBakeSkinOwner>();
}

bool BoneBakeLodCompatible(BoneBakeSkinOwner& owner, const BoneBakeSkinRequest& request)
{
    if (!request.model || !request.model->skeleton) {
        return false;
    }
    const auto& source = *request.runtime->source;
    const auto key = std::pair{request.model, &source};
    if (const auto it = owner.lodCompatibility.find(key); it != owner.lodCompatibility.end()) {
        return it->second;
    }
    bool compatible = asset::BoneBakeSkeletonFingerprint(*request.model->skeleton) == source.skeletonFingerprint;
    for (const auto& mesh : request.model->meshes) {
        if (!mesh || mesh->cpuSkinnedVertices.empty()) {
            compatible = false;
            break;
        }
        for (const auto& vertex : mesh->cpuSkinnedVertices) {
            const auto radius = vertex.position.Length();
            if (!std::isfinite(radius) || radius > source.sourceMeshRadius) {
                compatible = false;
            }
            for (uint32_t bone : vertex.boneIndices) if (bone >= source.bones.size()) compatible = false;
            float sum = 0.0f;
            for (float weight : vertex.boneWeights) {
                if (!std::isfinite(weight) || weight < 0.0f) {
                    compatible = false;
                }
                sum += weight;
            }
            if (std::abs(sum - 1.0f) > 0.00001f) {
                compatible = false;
            }
        }
    }
    owner.lodCompatibility.emplace(key, compatible);
    return compatible;
}

std::shared_ptr<BoneBakeSkinPairAsset> GetBoneBakeSkinAsset(const RenderViewInputs& ctx, renderer::RenderPassOutputs& out, const BoneBakePoseState& runtime)
{
    auto& owner = SkinOwner(ctx.resources);
    const BoneBakeSkinPairKey key{runtime.source.get(), runtime.target.get()};
    if (const auto it = owner.assets.find(key); it != owner.assets.end()) {
        return it->second;
    }
    if (!runtime.source || asset::ValidateBakedBoneAnimation(*runtime.source) != asset::BoneBakeStatus::OK
        || (runtime.target && asset::ValidateBakedBoneAnimation(*runtime.target) != asset::BoneBakeStatus::OK)) {
        return nullptr;
    }
    const int creationGeneration = asset::AssetManager::GetAssetGeneration();
    const uint64_t creationResetCount = owner.resetCount;
    auto samples = runtime.source->samples;
    auto entry = std::make_shared<BoneBakeSkinPairAsset>();
    entry->source = runtime.source;
    entry->target = runtime.target;
    if (runtime.target) {
        if (samples.size() > UINT32_MAX || runtime.target->samples.size() > UINT32_MAX - samples.size()) {
            return nullptr;
        }
        entry->targetOffset = static_cast<uint32_t>(samples.size());
        samples.insert(samples.end(), runtime.target->samples.begin(), runtime.target->samples.end());
    }
    const renderer::BoneReplaySource upload{
        std::as_bytes(std::span(samples)), std::as_bytes(std::span(runtime.source->nodes)), std::as_bytes(std::span(runtime.source->bones)),
        static_cast<uint32_t>(runtime.source->nodes.size()), static_cast<uint32_t>(runtime.source->bones.size()), runtime.source->rootInverse};
    const uint64_t bytes = upload.samples.size() + upload.nodes.size() + upload.bindings.size();
    // クリップ対キャッシュの GPU 常駐量に上限を設け、超過時は通常の CPU パレットを使う。
    if (bytes > BONE_BAKE_GPU_CACHE_BUDGET - owner.residentBytes) {
        return nullptr;
    }
    renderer::BoneReplayStatus status;
    entry->gpu = renderer::UploadBakedBoneReplay(ctx.resources, upload, status);
    if (!entry->gpu) {
        return nullptr;
    }
    // GPU 資源の作成や再生がエディターのコールバックを起動しても、利用中の項目は破棄されない。
    if (owner.resetCount != creationResetCount || owner.assetGeneration != creationGeneration
        || creationGeneration != asset::AssetManager::GetAssetGeneration()) {
        return {};
    }
    if (const auto found = owner.assets.find(key); found != owner.assets.end()) {
        return found->second;
    }
    if (bytes > BONE_BAKE_GPU_CACHE_BUDGET - owner.residentBytes) {
        return {};
    }
    owner.residentBytes += entry->gpu->residentBytes;
    out.statsSkinningPaletteUploadBytes += entry->gpu->residentBytes;
    out.statsSkinningPaletteUploads += 3;
    owner.assets.emplace(key, entry);
    return entry;
}
renderer::BoneReplayRow MakeBoneBakeSkinRow(const BoneBakePoseState& runtime, const BoneBakeSkinPairAsset& asset)
{
    const uint32_t nodes = static_cast<uint32_t>(runtime.source->nodes.size());
    return {runtime.frame.first * nodes, runtime.frame.second * nodes, runtime.frame.alpha, 0,
        asset.targetOffset + runtime.targetFrame.first * nodes, asset.targetOffset + runtime.targetFrame.second * nodes,
        runtime.targetFrame.alpha, runtime.blendWeight};
}
}

void PrepareBakedSkinningRequests(RenderViewInputs& context, renderer::RenderPassOutputs& out, std::span<const BoneBakeSkinRequest> requests)
{
    if (requests.empty()) {
        return;
    }
    // 前提の確認: bindless が使えない環境では GPU 再生へ進めず、ランタイムごとに GPU 資源の失敗として記録する。
    if (!context.info.GetCapabilities().bindless) {
        for (const auto& request : requests)
            if (request.runtime) {
                request.runtime->fallback = BoneBakeFallback::GPU_RESOURCE;
            }
        return;
    }
    const int generation = asset::AssetManager::GetAssetGeneration();
    SkinOwner(context.resources).Refresh(generation);
    // 待機中の変化の検出: 要求時点のランタイムの姿勢を控えておく。
    // GPU 資源の操作中に Scene が編集されても、結果を書き戻す前に同じ状態かを resolve で照合する。
    struct RuntimeWitness {
        EntityID entity;
        uint64_t lifetime;
        BoneBakePoseState pose;
    };
    std::map<BoneBakeRuntime*, RuntimeWitness> witnesses;
    const auto sceneGeneration = context.scene.GetRenderSceneGeneration();
    const auto owner = context.resources.GetInstanceId();
    const auto epoch = context.resources.Lifetime().CurrentEpoch();
    const auto frame = context.resources.Lifetime().FrameStamp();
    const auto sameFrame = [](const auto& a, const auto& b) {
        return a.first == b.first && a.second == b.second && std::bit_cast<uint32_t>(a.alpha) == std::bit_cast<uint32_t>(b.alpha);
    };
    // GPU 資源の操作中に編集が走り得るため、操作をまたいでコンポーネントのアドレスを保持しない。
    const auto resolve = [&](BoneBakeRuntime* identity) -> BoneBakeRuntime* {
        const auto found = witnesses.find(identity);
        if (found == witnesses.end() || context.scene.GetRenderSceneGeneration() != sceneGeneration
            || context.resources.GetInstanceId() != owner || !epoch.IsCurrent(context.resources) || context.resources.Lifetime().FrameStamp() != frame
            || asset::AssetManager::GetAssetGeneration() != generation) {
            return nullptr;
        }
        const auto& witness = found->second;
        auto* animator = context.scene.GetComponent<AnimatorComponent>(witness.entity);
        if (!animator || context.scene.GetComponentLifetime<AnimatorComponent>(witness.entity) != witness.lifetime) {
            return nullptr;
        }
        auto& live = animator->boneBake;
        if (&live != identity || !live.active || live.generation != generation) {
            return nullptr;
        }

        // 同じ再生状態でも、待機中にクリップや補間位置が変わった結果は破棄する。
        if (live.source != witness.pose.source || live.target != witness.pose.target) {
            return nullptr;
        }
        if (!sameFrame(live.frame, witness.pose.frame) || !sameFrame(live.targetFrame, witness.pose.targetFrame)
            || std::bit_cast<uint32_t>(live.blendWeight) != std::bit_cast<uint32_t>(witness.pose.blendWeight)) {
            return nullptr;
        }
        return &live;
    };

    // 要求の絞り込み: 有効なランタイムを集め、LOD の互換性を判定する。
    // 同じランタイムの要求が複数あれば、1 つでも非互換なら非互換とする。
    struct PoseInput {
        BoneBakeRuntime* runtime;
        bool previous;
        BoneBakePoseState pose;
    };
    std::map<BoneBakeSkinPairKey, std::vector<PoseInput>> groups;
    std::map<BoneBakeRuntime*, bool> eligible;
    for (const auto& request : requests) {
        if (!request.runtime || !request.runtime->active || !request.runtime->source
            || request.runtime->generation != generation) {
            continue;
        }
        witnesses.try_emplace(request.runtime, RuntimeWitness{request.animatorEntity, request.animatorLifetime,
            {request.runtime->source, request.runtime->target, request.runtime->frame, request.runtime->targetFrame, request.runtime->blendWeight}});
        const bool compatible = BoneBakeLodCompatible(SkinOwner(context.resources), request);
        const auto [entry, inserted] = eligible.emplace(request.runtime, compatible);
        if (!inserted) {
            entry->second &= compatible;
        }
    }
    // 姿勢の分類: ランタイムの GPU パレットを初期化し、現在と前フレームの姿勢をスキンのペア (元クリップと目標クリップ) ごとにまとめる。
    // 非互換の LOD は CPU パレットへ回す。
    for (const auto& [runtime, compatible] : eligible) {
        runtime->gpuPalette = {};
        runtime->gpuPreviousPalette = {};
        runtime->gpuOwner = context.resources.GetInstanceId();
        runtime->gpuEpoch = context.resources.Lifetime().CurrentEpoch();
        runtime->gpuFrame = context.resources.Lifetime().FrameStamp();
        if (!compatible) {
            runtime->fallback = BoneBakeFallback::INCOMPATIBLE_LOD;
            continue;
        }
        const auto add = [&](bool previous, const auto& source, const auto& target,
                             const auto& frame, const auto& targetFrame, float blend) {
            PoseInput row;
            row.runtime = runtime;
            row.previous = previous;
            row.pose.source = source;
            row.pose.target = target;
            row.pose.frame = frame;
            row.pose.targetFrame = targetFrame;
            row.pose.blendWeight = blend;
            groups[{source.get(), target.get()}].push_back(std::move(row));
        };
        add(false, runtime->source, runtime->target, runtime->frame, runtime->targetFrame, runtime->blendWeight);
        if (runtime->previousPoseValid && runtime->previous.source
            && runtime->previous.source->skeletonFingerprint == runtime->source->skeletonFingerprint) {
            const auto& previous = runtime->previous;
            add(true, previous.source, previous.target, previous.frame, previous.targetFrame, previous.blendWeight);
        }
    }
    // 再生ジョブの作成: ペアごとにベイク済みアセットを用意し、同じ姿勢の行を重複排除して再生する行の列を作る。
    // アセットを作れなければ、そのペアのランタイムは GPU 資源の失敗として CPU へ回す。
    struct ReplayJob {
        std::shared_ptr<BoneBakeSkinPairAsset> asset;
        std::vector<PoseInput>* group = nullptr;
        std::vector<uint32_t> rowIndices;
        std::vector<renderer::BoneReplayRow> rows;
        renderer::BoneReplayResult result;
    };
    std::vector<ReplayJob> replayJobs;
    replayJobs.reserve(groups.size());
    for (auto& [key, group] : groups) {
        const auto asset = GetBoneBakeSkinAsset(context, out, group.front().pose);
        if (!asset) {
            for (auto& input : group) {
                if (auto* live = resolve(input.runtime)) {
                    live->fallback = BoneBakeFallback::GPU_RESOURCE;
                }
            }
            continue;
        }
        std::map<std::array<uint32_t,8>,uint32_t> poseIndices;
        std::vector<uint32_t> rowIndices;
        std::vector<renderer::BoneReplayRow> rows;
        for (const auto& input : group) {
            const auto row = MakeBoneBakeSkinRow(input.pose, *asset);
            const std::array<uint32_t,8> poseKey{row.first,row.second,std::bit_cast<uint32_t>(row.alpha),row.padding,
                row.targetFirst,row.targetSecond,std::bit_cast<uint32_t>(row.targetAlpha),std::bit_cast<uint32_t>(row.blendWeight)};
            const auto [pose, inserted] = poseIndices.emplace(poseKey, static_cast<uint32_t>(rows.size()));
            rowIndices.push_back(pose->second);
            if (inserted) {
                rows.push_back(row);
            }
        }
        // 65535 行・128 ボーンの上限で、Dispatch の Y 制限を守りながら float のオブジェクトオフセットを正確に表す。
        replayJobs.push_back({asset, &group, std::move(rowIndices), std::move(rows), {}});
    }
    // 再生は描画スレッドで不変の GPU 命令だけを扱い、シーンへの公開は呼び出し側スレッドで行う。
    if (!replayJobs.empty()) context.resourceOps.ExecuteResourceOperation([&] {
        for (auto& job : replayJobs) {
            job.result = renderer::ReplayBakedBones(context, *job.asset->gpu, job.rows);
        }
    });
    // 結果の書き戻し: 再生に失敗したペアは GPU 再生の失敗として記録する。
    // 成功したペアは、resolve で状態を照合してから各ランタイムへパレットとオフセットを公開する。
    for (const auto& job : replayJobs) {
        auto& group = *job.group;
        const auto& asset = job.asset;
        const auto& rowIndices = job.rowIndices;
        const auto& replay = job.result;
        if (replay.status != renderer::BoneReplayStatus::OK) {
            for (auto& input : group) if (auto* live = resolve(input.runtime)) live->fallback = BoneBakeFallback::GPU_DISPATCH;
            continue;
        }
        out.statsSkinningPaletteUploadBytes += replay.rowUploadBytes;
        ++out.statsSkinningPaletteUploads;
        out.statsSkinningDispatchCount += replay.dispatchCount;
        for (size_t index = 0; index < group.size(); ++index) {
            auto& input = group[index];
            auto* live = resolve(input.runtime);
            if (!live) {
                continue;
            }
            auto& runtime = *live;
            const uint32_t offset = rowIndices[index] * asset->gpu->boneCount;
            if (input.previous) {
                runtime.gpuPreviousPalette = replay.palette;
                runtime.gpuPreviousOffset = offset;
            } else {
                runtime.gpuPalette = replay.palette;
                runtime.gpuOffset = offset;
            }
        }
    }
    // GPU 再生の可否の確定: パレットがそろったランタイムを gpuReady にする。
    // そろわず CPU 側で待たせているものは、元の要求へ CPU パレットへの切り替えを知らせる。
    for (const auto& [identity, compatible] : eligible) {
        auto* runtime = resolve(identity);
        if (!runtime) {
            continue;
        }
        runtime->gpuReady = compatible && runtime->gpuPalette.IsValid()
            && (!runtime->previousPoseValid || runtime->gpuPreviousPalette.IsValid());
        if (runtime->gpuReady || !runtime->cpuDeferred) {
            continue;
        }
        const auto owner = std::find_if(requests.begin(), requests.end(),
            [&](const auto& request) { return request.runtime == runtime; });
        if (owner != requests.end()) {
            if (auto* animator = context.scene.GetComponent<AnimatorComponent>(owner->animatorEntity)) {
                MaterializeBoneBakeCpu(*animator, context.resources, true);
            }
        }
        runtime = resolve(runtime);
        if (!runtime) {
            continue;
        }
        runtime->gpuPalette = {};
        runtime->gpuPreviousPalette = {};
        // CPU のパック範囲は再生前に確定済みなので、フォールバックを既存のバッチが読む前に補正する。
        for (const auto& request : requests) {
            if (request.runtime != runtime || request.requestIndex >= context.skinningRequests.size()) {
                continue;
            }
            const auto* animator = context.scene.GetComponent<AnimatorComponent>(request.animatorEntity);
            if (!animator || context.scene.GetComponentLifetime<AnimatorComponent>(request.animatorEntity) != request.animatorLifetime) {
                continue;
            }
            const auto& input = context.skinningRequests[request.requestIndex];
            const auto& matrices = animator->boneMatrices;
            if (input.boneCount == matrices.size() && input.boneOffset <= context.skinningMatrices.size()
                && matrices.size() <= context.skinningMatrices.size() - input.boneOffset) {
                std::copy(matrices.begin(), matrices.end(), context.skinningMatrices.begin() + input.boneOffset);
            }
        }
    }
    for (const auto& request : requests) {
        const auto* runtime = resolve(request.runtime);
        if (!runtime || !runtime->gpuPalette.IsValid() || request.requestIndex >= context.skinningRequests.size()) {
            continue;
        }
        auto& input = context.skinningRequests[request.requestIndex];
        input.bonePalette = runtime->gpuPalette;
        input.boneOffset = runtime->gpuOffset;
        input.boneCount = static_cast<uint32_t>(runtime->source->bones.size());
        input.gpuBonePalette = true;
    }

    std::map<std::pair<uint32_t, uint32_t>, uint32_t> offsets;
    std::vector<std::pair<size_t, uint32_t>> rewrites;
    std::vector<math::Matrix4> remaining;
    for (size_t index = 0; index < context.skinningRequests.size(); ++index) {
        const auto& input = context.skinningRequests[index];
        if (input.gpuBonePalette || !input.boneCount) {
            continue;
        }
        const uint32_t old = input.boneOffset;
        // 圧縮する入力をすべて検証できなければ、CPU 側のオフセットを一切更新しない。
        if (old > context.skinningMatrices.size() || input.boneCount > context.skinningMatrices.size() - old) {
            return;
        }
        const auto range = std::pair{old, input.boneCount};
        if (const auto it = offsets.find(range); it != offsets.end()) {
            rewrites.emplace_back(index, it->second);
        }
        else {
            if (remaining.size() > UINT32_MAX - input.boneCount) {
                return;
            }
            const auto offset = static_cast<uint32_t>(remaining.size());
            offsets.emplace(range, offset);
            rewrites.emplace_back(index, offset);
            remaining.insert(remaining.end(), context.skinningMatrices.begin() + old, context.skinningMatrices.begin() + old + input.boneCount);
        }
    }
    for (const auto& [index, offset] : rewrites) {
        context.skinningRequests[index].boneOffset = offset;
    }
    context.skinningMatrices = std::move(remaining);
}

void ReleaseBoneBakeSkinningCaches(renderer::ResourceManager& resources)
{
    if (auto* owner = resources.Lifetime().TryGetOwnedSystem<BoneBakeSkinOwner>()) {
        owner->ReleaseResources(resources);
    }
}
}
