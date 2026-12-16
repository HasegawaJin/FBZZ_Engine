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
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <map>
#include <memory>
#include <utility>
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
    out.stats.skinningPaletteUploadBytes += entry->gpu->residentBytes;
    out.stats.skinningPaletteUploads += 3;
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

/// @brief 再生の待機中に Scene や資源が変わっていないかを照合するための、要求時点のランタイムの控え。
struct RuntimeWitness {
    EntityID entity;
    uint64_t lifetime;
    BoneBakePoseState pose;
};

/// @brief 1 つの姿勢 (現在または前フレーム) を再生する入力。
struct PoseInput {
    BoneBakeRuntime* runtime;
    bool previous;
    BoneBakePoseState pose;
};

/// @brief 1 つのクリップ対について、アセットと重複排除した再生行をまとめた再生ジョブ。
struct ReplayJob {
    std::shared_ptr<BoneBakeSkinPairAsset> asset;
    std::vector<PoseInput>* group = nullptr;
    std::vector<uint32_t> rowIndices;
    std::vector<renderer::BoneReplayRow> rows;
    renderer::BoneReplayResult result;
};

/// @brief 2 つのサンプルフレームが、補間位置のビットまで同じか。
bool SameBakedFrame(const asset::BakedBoneFrame& a, const asset::BakedBoneFrame& b)
{
    return a.first == b.first && a.second == b.second && std::bit_cast<uint32_t>(a.alpha) == std::bit_cast<uint32_t>(b.alpha);
}

/// @brief 姿勢の入力群を、同じ姿勢の行を重複排除した再生ジョブにまとめる。
ReplayJob MakeReplayJob(const std::shared_ptr<BoneBakeSkinPairAsset>& asset, std::vector<PoseInput>& group)
{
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
    return {asset, &group, std::move(rowIndices), std::move(rows), {}};
}

/// @brief CPU パレットを保持したまま、成功したペアだけ GPU 再生へ切り替えるための 1 回分の処理。
/// @note 再生の待機中に Scene が編集されても、Resolve で状態を照合してから書き戻す。
class BakedSkinningBatch {
public:
    BakedSkinningBatch(RenderViewInputs& context, renderer::RenderPassOutputs& out, std::span<const BoneBakeSkinRequest> requests)
        : m_context(context), m_out(out), m_requests(requests)
    {
    }

    /// @brief 要求を絞り込み、再生して結果を各ランタイムと要求へ書き戻し、不要になった CPU 行列を除く。
    void Run()
    {
        if (m_requests.empty()) {
            return;
        }
        // 前提の確認: bindless が使えない環境では GPU 再生へ進めず、ランタイムごとに GPU 資源の失敗として記録する。
        if (!m_context.info.GetCapabilities().bindless) {
            for (const auto& request : m_requests)
                if (request.runtime) {
                    request.runtime->fallback = BoneBakeFallback::GPU_RESOURCE;
                }
            return;
        }
        m_generation = asset::AssetManager::GetAssetGeneration();
        SkinOwner(m_context.resources).Refresh(m_generation);
        CaptureIdentity();
        SelectEligibleRuntimes();
        ClassifyPoses();
        BuildReplayJobs();
        ReplayJobs();
        WriteBackResults();
        ConfirmGpuReady();
        PublishGpuPalettes();
        CompactCpuMatrices();
    }

private:
    using SceneGeneration = decltype(std::declval<Scene&>().GetRenderSceneGeneration());
    using ResourceOwnerId = decltype(std::declval<renderer::ResourceManager&>().GetInstanceId());
    using ResourceEpochValue = decltype(std::declval<renderer::ResourceManager&>().Lifetime().CurrentEpoch());
    using ResourceFrameStamp = decltype(std::declval<renderer::ResourceManager&>().Lifetime().FrameStamp());

    /// @brief 待機中の変化の検出に使う、Scene と資源の世代を控える。
    void CaptureIdentity()
    {
        m_sceneGeneration = m_context.scene.GetRenderSceneGeneration();
        m_owner = m_context.resources.GetInstanceId();
        m_epoch = m_context.resources.Lifetime().CurrentEpoch();
        m_frame = m_context.resources.Lifetime().FrameStamp();
    }

    /// @brief 控えた世代がいまも有効か (Scene・資源・フレーム・アセットの世代が変わっていないか)。
    bool IsIdentityCurrent() const
    {
        return m_context.scene.GetRenderSceneGeneration() == m_sceneGeneration
            && m_context.resources.GetInstanceId() == m_owner && m_epoch.IsCurrent(m_context.resources)
            && m_context.resources.Lifetime().FrameStamp() == m_frame
            && asset::AssetManager::GetAssetGeneration() == m_generation;
    }

    /// @brief 同じ再生状態でも、待機中にクリップや補間位置が変わっていないか。
    static bool IsPoseUnchanged(const BoneBakeRuntime& live, const BoneBakePoseState& pose)
    {
        if (live.source != pose.source || live.target != pose.target) {
            return false;
        }
        return SameBakedFrame(live.frame, pose.frame) && SameBakedFrame(live.targetFrame, pose.targetFrame)
            && std::bit_cast<uint32_t>(live.blendWeight) == std::bit_cast<uint32_t>(pose.blendWeight);
    }

    /// @brief 要求時点の控えと照合し、同じ状態のままなら生きているランタイムを返す。違えば nullptr。
    /// @note GPU 資源の操作中に編集が走り得るため、操作をまたいでコンポーネントのアドレスを保持しない。
    BoneBakeRuntime* Resolve(BoneBakeRuntime* identity) const
    {
        const auto found = m_witnesses.find(identity);
        if (found == m_witnesses.end() || !IsIdentityCurrent()) {
            return nullptr;
        }
        const auto& witness = found->second;
        auto* animator = m_context.scene.GetComponent<AnimatorComponent>(witness.entity);
        if (!animator || m_context.scene.GetComponentLifetime<AnimatorComponent>(witness.entity) != witness.lifetime) {
            return nullptr;
        }
        auto& live = animator->boneBake;
        if (&live != identity || !live.active || live.generation != m_generation) {
            return nullptr;
        }
        // 同じ再生状態でも、待機中にクリップや補間位置が変わった結果は破棄する。
        return IsPoseUnchanged(live, witness.pose) ? &live : nullptr;
    }

    /// @brief 要求の絞り込み: 有効なランタイムを集め、LOD の互換性を判定する。
    /// @note 同じランタイムの要求が複数あれば、1 つでも非互換なら非互換とする。
    void SelectEligibleRuntimes()
    {
        for (const auto& request : m_requests) {
            if (!request.runtime || !request.runtime->active || !request.runtime->source
                || request.runtime->generation != m_generation) {
                continue;
            }
            m_witnesses.try_emplace(request.runtime, RuntimeWitness{request.animatorEntity, request.animatorLifetime,
                {request.runtime->source, request.runtime->target, request.runtime->frame, request.runtime->targetFrame, request.runtime->blendWeight}});
            const bool compatible = BoneBakeLodCompatible(SkinOwner(m_context.resources), request);
            const auto [entry, inserted] = m_eligible.emplace(request.runtime, compatible);
            if (!inserted) {
                entry->second &= compatible;
            }
        }
    }

    /// @brief 姿勢を、スキンのペア (元クリップと目標クリップ) ごとの再生入力へ追加する。
    void AddPose(BoneBakeRuntime* runtime, bool previous, const BoneBakePoseState& pose)
    {
        m_groups[{pose.source.get(), pose.target.get()}].push_back({runtime, previous, pose});
    }

    /// @brief 姿勢の分類: ランタイムの GPU パレットを初期化し、現在と前フレームの姿勢をペアごとにまとめる。
    /// @note 非互換の LOD は CPU パレットへ回す。
    void ClassifyPoses()
    {
        for (const auto& [runtime, compatible] : m_eligible) {
            runtime->gpuPalette = {};
            runtime->gpuPreviousPalette = {};
            runtime->gpuOwner = m_context.resources.GetInstanceId();
            runtime->gpuEpoch = m_context.resources.Lifetime().CurrentEpoch();
            runtime->gpuFrame = m_context.resources.Lifetime().FrameStamp();
            if (!compatible) {
                runtime->fallback = BoneBakeFallback::INCOMPATIBLE_LOD;
                continue;
            }
            AddPose(runtime, false, {runtime->source, runtime->target, runtime->frame, runtime->targetFrame, runtime->blendWeight});
            if (runtime->previousPoseValid && runtime->previous.source
                && runtime->previous.source->skeletonFingerprint == runtime->source->skeletonFingerprint) {
                AddPose(runtime, true, runtime->previous);
            }
        }
    }

    /// @brief グループの全ランタイムのうち、まだ有効なものへフォールバック理由を記録する。
    void MarkGroupFallback(std::vector<PoseInput>& group, BoneBakeFallback reason) const
    {
        for (auto& input : group) {
            if (auto* live = Resolve(input.runtime)) {
                live->fallback = reason;
            }
        }
    }

    /// @brief 再生ジョブの作成: ペアごとにベイク済みアセットを用意し、同じ姿勢の行を重複排除して再生する行の列を作る。
    /// @note アセットを作れなければ、そのペアのランタイムは GPU 資源の失敗として CPU へ回す。
    void BuildReplayJobs()
    {
        m_jobs.reserve(m_groups.size());
        for (auto& [key, group] : m_groups) {
            const auto asset = GetBoneBakeSkinAsset(m_context, m_out, group.front().pose);
            if (!asset) {
                MarkGroupFallback(group, BoneBakeFallback::GPU_RESOURCE);
                continue;
            }
            m_jobs.push_back(MakeReplayJob(asset, group));
        }
    }

    /// @brief 再生は描画スレッドで不変の GPU 命令だけを扱い、シーンへの公開は呼び出し側スレッドで行う。
    void ReplayJobs()
    {
        if (m_jobs.empty()) {
            return;
        }
        m_context.resourceOps.ExecuteResourceOperation([&] {
            // 再生は共通部分 (資源・能力・コンピュートの記録) だけを読む。
            const renderer::ViewCore core{m_context};
            for (auto& job : m_jobs) {
                job.result = renderer::ReplayBakedBones(core, *job.asset->gpu, job.rows);
            }
        });
    }

    /// @brief 成功したペアの結果を、状態を照合してから各ランタイムへパレットとオフセットとして公開する。
    void PublishJobResult(const ReplayJob& job) const
    {
        auto& group = *job.group;
        const auto& replay = job.result;
        for (size_t index = 0; index < group.size(); ++index) {
            auto& input = group[index];
            auto* live = Resolve(input.runtime);
            if (!live) {
                continue;
            }
            auto& runtime = *live;
            const uint32_t offset = job.rowIndices[index] * job.asset->gpu->boneCount;
            if (input.previous) {
                runtime.gpuPreviousPalette = replay.palette;
                runtime.gpuPreviousOffset = offset;
            } else {
                runtime.gpuPalette = replay.palette;
                runtime.gpuOffset = offset;
            }
        }
    }

    /// @brief 結果の書き戻し: 再生に失敗したペアは GPU 再生の失敗として記録し、成功したペアは公開する。
    void WriteBackResults()
    {
        for (const auto& job : m_jobs) {
            const auto& replay = job.result;
            if (replay.status != renderer::BoneReplayStatus::OK) {
                MarkGroupFallback(*job.group, BoneBakeFallback::GPU_DISPATCH);
                continue;
            }
            m_out.stats.skinningPaletteUploadBytes += replay.rowUploadBytes;
            ++m_out.stats.skinningPaletteUploads;
            m_out.stats.skinningDispatchCount += replay.dispatchCount;
            PublishJobResult(job);
        }
    }

    /// @brief CPU のパック範囲は再生前に確定済みなので、フォールバックを既存のバッチが読む前に CPU 行列を戻す。
    void RestoreCpuMatrices(const BoneBakeRuntime* runtime)
    {
        for (const auto& request : m_requests) {
            if (request.runtime != runtime || request.requestIndex >= m_context.skinningRequests.size()) {
                continue;
            }
            const auto* animator = m_context.scene.GetComponent<AnimatorComponent>(request.animatorEntity);
            if (!animator || m_context.scene.GetComponentLifetime<AnimatorComponent>(request.animatorEntity) != request.animatorLifetime) {
                continue;
            }
            const auto& input = m_context.skinningRequests[request.requestIndex];
            const auto& matrices = animator->boneMatrices;
            if (input.boneCount == matrices.size() && input.boneOffset <= m_context.skinningMatrices.size()
                && matrices.size() <= m_context.skinningMatrices.size() - input.boneOffset) {
                std::copy(matrices.begin(), matrices.end(), m_context.skinningMatrices.begin() + input.boneOffset);
            }
        }
    }

    /// @brief GPU パレットがそろわず CPU 側で待たせているランタイムを、CPU パレットへ切り替える。
    void FallBackToCpuPalette(BoneBakeRuntime* runtime)
    {
        const auto owner = std::find_if(m_requests.begin(), m_requests.end(),
            [&](const auto& request) { return request.runtime == runtime; });
        if (owner != m_requests.end()) {
            if (auto* animator = m_context.scene.GetComponent<AnimatorComponent>(owner->animatorEntity)) {
                MaterializeBoneBakeCpu(*animator, m_context.resources, true);
            }
        }
        runtime = Resolve(runtime);
        if (!runtime) {
            return;
        }
        runtime->gpuPalette = {};
        runtime->gpuPreviousPalette = {};
        RestoreCpuMatrices(runtime);
    }

    /// @brief GPU 再生の可否の確定: パレットがそろったランタイムを gpuReady にし、そろわず CPU で待たせているものは CPU へ切り替える。
    void ConfirmGpuReady()
    {
        for (const auto& [identity, compatible] : m_eligible) {
            auto* runtime = Resolve(identity);
            if (!runtime) {
                continue;
            }
            runtime->gpuReady = compatible && runtime->gpuPalette.IsValid()
                && (!runtime->previousPoseValid || runtime->gpuPreviousPalette.IsValid());
            if (runtime->gpuReady || !runtime->cpuDeferred) {
                continue;
            }
            FallBackToCpuPalette(runtime);
        }
    }

    /// @brief GPU パレットが有効なランタイムの要求へ、パレットとオフセットを書き込む。
    void PublishGpuPalettes()
    {
        for (const auto& request : m_requests) {
            const auto* runtime = Resolve(request.runtime);
            if (!runtime || !runtime->gpuPalette.IsValid() || request.requestIndex >= m_context.skinningRequests.size()) {
                continue;
            }
            auto& input = m_context.skinningRequests[request.requestIndex];
            input.bonePalette = runtime->gpuPalette;
            input.boneOffset = runtime->gpuOffset;
            input.boneCount = static_cast<uint32_t>(runtime->source->bones.size());
            input.gpuBonePalette = true;
        }
    }

    /// @brief GPU パレットを使わない要求の CPU 行列だけを詰め直し、オフセットを更新する。
    /// @note 圧縮する入力をすべて検証できなければ、CPU 側のオフセットを一切更新しない。
    void CompactCpuMatrices()
    {
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> offsets;
        std::vector<std::pair<size_t, uint32_t>> rewrites;
        std::vector<math::Matrix4> remaining;
        for (size_t index = 0; index < m_context.skinningRequests.size(); ++index) {
            const auto& input = m_context.skinningRequests[index];
            if (input.gpuBonePalette || !input.boneCount) {
                continue;
            }
            const uint32_t old = input.boneOffset;
            if (old > m_context.skinningMatrices.size() || input.boneCount > m_context.skinningMatrices.size() - old) {
                return;
            }
            const auto range = std::pair{old, input.boneCount};
            if (const auto it = offsets.find(range); it != offsets.end()) {
                rewrites.emplace_back(index, it->second);
                continue;
            }
            if (remaining.size() > UINT32_MAX - input.boneCount) {
                return;
            }
            const auto offset = static_cast<uint32_t>(remaining.size());
            offsets.emplace(range, offset);
            rewrites.emplace_back(index, offset);
            remaining.insert(remaining.end(), m_context.skinningMatrices.begin() + old, m_context.skinningMatrices.begin() + old + input.boneCount);
        }
        for (const auto& [index, offset] : rewrites) {
            m_context.skinningRequests[index].boneOffset = offset;
        }
        m_context.skinningMatrices = std::move(remaining);
    }

    RenderViewInputs& m_context;                         ///< 描画入力 (スキニング要求と行列の書き込み先)
    renderer::RenderPassOutputs& m_out;                  ///< 統計の書き込み先
    std::span<const BoneBakeSkinRequest> m_requests;     ///< 呼び出し側の要求
    int m_generation = 0;                                ///< 要求時点のアセット世代
    SceneGeneration m_sceneGeneration{};                 ///< 要求時点の Scene の描画世代
    ResourceOwnerId m_owner{};                           ///< 要求時点の ResourceManager の識別値
    ResourceEpochValue m_epoch{};                        ///< 要求時点の資源の世代
    ResourceFrameStamp m_frame{};                        ///< 要求時点のフレーム番号
    std::map<BoneBakeRuntime*, RuntimeWitness> m_witnesses;              ///< 要求時点のランタイムの姿勢の控え
    std::map<BoneBakeRuntime*, bool> m_eligible;                         ///< 再生を試みるランタイムと LOD 互換性
    std::map<BoneBakeSkinPairKey, std::vector<PoseInput>> m_groups;      ///< クリップ対ごとの再生入力
    std::vector<ReplayJob> m_jobs;                                       ///< クリップ対ごとの再生ジョブ
};
}

void PrepareBakedSkinningRequests(RenderViewInputs& context, renderer::RenderPassOutputs& out, std::span<const BoneBakeSkinRequest> requests)
{
    BakedSkinningBatch(context, out, requests).Run();
}

void ReleaseBoneBakeSkinningCaches(renderer::ResourceManager& resources)
{
    if (auto* owner = resources.Lifetime().TryGetOwnedSystem<BoneBakeSkinOwner>()) {
        owner->ReleaseResources(resources);
    }
}
}
