/// @file    BoneBakeRuntime.cpp
/// @brief   世代ごとのボーンベイク共有キャッシュと互換 CPU パレットの公開を扱う。
/// @author  Hasegawa Jin
/// @date    2026-10-12
#include <Engine/Scene/Animation/BoneBakeRuntime.hpp>
#include "../Systems/Animation/BoneBakePrepared.hpp"
#include "../Systems/Animation/AnimationWorkTrace.hpp"
#include "../Systems/Animation/BonePoseSharing.hpp"
#include "../Systems/Animation/BoneCbBatch.hpp"
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <tuple>

namespace fbzz::scene {
namespace {
struct BoneBakeCachedValue {
    asset::BoneBakeStatus status = asset::BoneBakeStatus::INVALID_DATA;
    std::shared_ptr<const asset::BakedBoneAnimation> bake;
};
/// @note ポインターは AssetManager が所有し、再インポート・再読込前に世代を進める。可変のランタイムクリップは除外する。
using BoneBakeLookupKey = std::tuple<const asset::Model*, const asset::AnimationClip*, uint32_t>;
using BoneBakeContentKey = std::tuple<uint64_t, uint64_t, uint32_t, uint32_t>;
std::map<BoneBakeLookupKey, BoneBakeCachedValue> s_boneBakeLookup;
std::map<BoneBakeContentKey, BoneBakeCachedValue> s_boneBakeContent;
std::map<std::pair<const asset::BakedBoneAnimation*, const asset::BakedBoneAnimation*>, float> s_boneBakeBlendRadii;
int s_boneBakeGeneration = -1;

std::string BoneBakeCachePath(const BoneBakeContentKey& key)
{
    const auto directory = asset::AssetManager::StreamCacheDir();
    if (directory.empty()) {
        return {};
    }
    return directory + "/BoneBakes/v" + std::to_string(asset::BakedBoneAnimation::FORMAT_VERSION) + "_"
        + std::to_string(std::get<0>(key)) + "_" + std::to_string(std::get<1>(key)) + "_"
        + std::to_string(std::get<2>(key)) + "_" + std::to_string(std::get<3>(key)) + ".bba";
}

bool LoadBoneBakeCache(const std::string& path, const asset::Skeleton& skeleton,
                       const asset::AnimationClip& clip, float rate, float radius,
                       asset::BakedBoneAnimation& output)
{
    if (path.empty()) {
        return false;
    }
    const auto file = util::path_util::FromUtf8(path);
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    // file_io が配列を確保する前に上限を確認し、不正なキャッシュは元アセットから作り直す。
    if (error || size > 257ull * 1024ull * 1024ull) {
        return false;
    }
    std::vector<uint8_t> bytes;
    if (!util::file_io::ReadBinary(file, bytes)
        || asset::DecodeBoneBake(std::as_bytes(std::span(bytes)), output) != asset::BoneBakeStatus::OK) {
        return false;
    }
    return std::bit_cast<uint32_t>(output.sampleRate) == std::bit_cast<uint32_t>(rate)
        && asset::ValidateBoneBakeSource(output, skeleton, clip, radius) == asset::BoneBakeStatus::OK;
}

void SaveBoneBakeCache(const std::string& path, const asset::BakedBoneAnimation& bake)
{
    if (path.empty()) {
        return;
    }
    std::vector<std::byte> bytes;
    if (asset::EncodeBoneBake(bake, bytes) != asset::BoneBakeStatus::OK) {
        return;
    }
    std::string payload(bytes.size(), '\0');
    for (size_t i = 0; i < bytes.size(); ++i) {
        payload[i] = std::bit_cast<char>(bytes[i]);
    }
    // 既存の原子的な書き込みは NUL を含むバイト列を保持し、自身の一時ファイルを片付ける。
    if (!util::file_io::WriteTextAtomic(path, payload))
        FBZZ_LOG_WARN("BoneBake: unable to save derived cache '%s'; using in-memory bake", path.c_str());
}

/// @brief ベイクを読み込み (キャッシュファイル) または生成し、共有キャッシュへ登録する。
/// @param[in] model ベイク対象のモデル。
/// @param[in] clip ベイク対象のクリップ。
/// @param[in] rate サンプルレート。
/// @param[in] generation 現在のアセット世代。キャッシュの世代と違えば共有キャッシュを空にする。
/// @return 登録した値。拒否されたクリップは bake が空。
/// @note ファイル I/O とベイク計算を行うので、準備段階 (PrepareBoneBakeAssets) からだけ呼ぶ。
BoneBakeCachedValue LoadBoneBake(const asset::Model& model, const asset::AnimationClip& clip, float rate, int generation)
{
    if (s_boneBakeGeneration != generation) {
        s_boneBakeBlendRadii.clear();
        s_boneBakeLookup.clear();
        s_boneBakeContent.clear();
        s_boneBakeGeneration = generation;
    }
    const BoneBakeLookupKey lookup{&model, &clip, std::bit_cast<uint32_t>(rate)};
    if (const auto it = s_boneBakeLookup.find(lookup); it != s_boneBakeLookup.end()) {
        return it->second;
    }
    // 同じインポート世代のモデルは不変なので、成功したベイクと対象外のメッシュの両方を記憶する。
    const auto reject = [&]() { const BoneBakeCachedValue invalid; s_boneBakeLookup.emplace(lookup, invalid); return invalid; };
    float radius = 0.0f;
    for (const auto& mesh : model.meshes) {
        if (!mesh || mesh->cpuSkinnedVertices.empty()) {
            return reject();
        }
        for (const auto& v : mesh->cpuSkinnedVertices) {
            const float length = v.position.Length();
            if (!std::isfinite(length)) {
                return reject();
            }
            radius = (std::max)(radius, length);
            for (uint32_t bone : v.boneIndices)
                if (bone >= model.skeleton->bones.size()) {
                    return reject();
                }
            float sum = 0.0f;
            for (float weight : v.boneWeights) {
                if (!std::isfinite(weight) || weight < 0.0f) {
                    return reject();
                }
                sum += weight;
            }
            if (std::abs(sum - 1.0f) > 0.00001f) {
                return reject();
            }
        }
    }
    const BoneBakeContentKey key{asset::BoneBakeSkeletonFingerprint(*model.skeleton), asset::BoneBakeClipFingerprint(clip),
        std::bit_cast<uint32_t>(rate), std::bit_cast<uint32_t>(radius)};
    BoneBakeCachedValue result;
    if (const auto it = s_boneBakeContent.find(key); it != s_boneBakeContent.end()) {
        result = it->second;
    }
    else {
        asset::BakedBoneAnimation bake;
        const auto cache = BoneBakeCachePath(key);
        const bool loaded = LoadBoneBakeCache(cache, *model.skeleton, clip, rate, radius, bake);
        result.status = loaded ? asset::BoneBakeStatus::OK : asset::BakeBoneAnimation(*model.skeleton, clip, {rate, radius}, bake);
        if (result.status == asset::BoneBakeStatus::OK) {
            if (!loaded) {
                SaveBoneBakeCache(cache, bake);
            }
            result.bake = std::make_shared<const asset::BakedBoneAnimation>(std::move(bake));
        } else {
            FBZZ_LOG_WARN("BoneBake: clip '%s' rejected, status=%d; continuing ordinary Animator", clip.name.c_str(), static_cast<int>(result.status));
        }
        s_boneBakeContent.emplace(key, result);
    }
    s_boneBakeLookup.emplace(lookup, result);
    return result;
}

/// @brief 準備済みのベイクを引く。読み込みも生成もしない。
/// @param[in] model ベイク対象のモデル。
/// @param[in] clip ベイク対象のクリップ。
/// @param[in] rate サンプルレート。
/// @param[in] generation 現在のアセット世代。
/// @return 準備済みなら登録された値。未準備・世代違いなら status が INVALID_DATA で bake が空の値。
BoneBakeCachedValue FindCachedBoneBake(const asset::Model& model, const asset::AnimationClip& clip, float rate, int generation)
{
    if (s_boneBakeGeneration != generation) {
        return {};
    }
    const BoneBakeLookupKey lookup{&model, &clip, std::bit_cast<uint32_t>(rate)};
    const auto it = s_boneBakeLookup.find(lookup);
    if (it == s_boneBakeLookup.end()) {
        return {};
    }
    return it->second;
}
}

const char* BoneBakeFallbackName(BoneBakeFallback reason)
{
    switch (reason) {
    case BoneBakeFallback::NONE:
        return "None";
    case BoneBakeFallback::DISABLED:
        return "Legacy mode";
    case BoneBakeFallback::NEAR_CAMERA:
        return "Near camera or no camera";
    case BoneBakeFallback::CPU_BONES_REQUIRED:
        return "CPU bone transforms required";
    case BoneBakeFallback::RIG_CONTROL:
        return "IK, spring bone, external pose or motion warp";
    case BoneBakeFallback::ROOT_MOTION:
        return "Root motion or stripping";
    case BoneBakeFallback::LAYERS_OR_MASK:
        return "Layers or mask";
    case BoneBakeFallback::MORPH:
        return "Morph weights";
    case BoneBakeFallback::MUTABLE_CLIP:
        return "Mutable runtime clip";
    case BoneBakeFallback::CLIP_COUNT:
        return "Unsupported blend or clip weights";
    case BoneBakeFallback::INVALID_SOURCE:
        return "Invalid or unsupported bake source";
    case BoneBakeFallback::INVALID_CLOCK:
        return "Invalid sample clock";
    case BoneBakeFallback::INCOMPATIBLE_LOD:
        return "LOD skeleton or vertex bounds mismatch; CPU palette used";
    case BoneBakeFallback::GPU_RESOURCE:
        return "GPU resource unavailable; CPU palette used";
    case BoneBakeFallback::GPU_DISPATCH:
        return "GPU replay failed; CPU palette used";
    }
    return "Unknown";
}

bool AreBoneBakeAssetsPrepared(const AnimatorComponent& animator, const asset::Model& model)
{
    if (!model.skeleton || model.meshes.empty() || !animator.clips.empty() || animator.sharedClips.empty()
        || s_boneBakeGeneration != asset::AssetManager::GetAssetGeneration()) {
        return false;
    }
    for (const auto& clip : animator.Clips()) {
        const BoneBakeLookupKey key{&model, &clip, std::bit_cast<uint32_t>(animator.boneBakeSampleRate)};
        if (!s_boneBakeLookup.contains(key)) {
            return false;
        }
    }
    return true;
}

void PrepareBoneBakeAssets(AnimatorComponent& animator, const asset::Model& model)
{
    // クリップをベイクするために必要なモデルとアニメーションの参照を確認する。
    if (!model.skeleton || animator.sharedClips.empty() || model.meshes.empty()) {
        return;
    }
    const bool usesBakedPose = animator.boneBakeMode == static_cast<int>(BoneBakeMode::CPU_BAKED)
        || animator.boneBakeMode == static_cast<int>(BoneBakeMode::GPU_SHARED)
        || animator.boneBakeMode == static_cast<int>(BoneBakeMode::GPU_POSE_SHARED);
    if (!usesBakedPose || animator.boneBakeRequireCpuBones) {
        return;
    }

    const int generation = asset::AssetManager::GetAssetGeneration();
    for (const auto& clip : animator.Clips()) {
        LoadBoneBake(model, clip, animator.boneBakeSampleRate, generation);
    }
}

namespace {

/// @brief input のクリップが Animator の共有クリップのどれかか。
bool IsSharedClip(const AnimatorComponent& animator, const BoneBakeClipInput& input)
{
    bool shared = false;
    for (const auto& clip : animator.Clips()) {
        shared |= &clip == input.clip;
    }
    return shared;
}

/// @brief 公開済みのベイクが現在使われており、リロードでキャッシュが失効していないか。
bool IsPublishedBakeCurrent(const AnimatorComponent& animator, int generation)
{
    const auto& runtime = animator.boneBake;
    if (!runtime.active || runtime.fallback != BoneBakeFallback::NONE || !runtime.source
        || runtime.bakeStatus != asset::BoneBakeStatus::OK) {
        return false;
    }
    return runtime.generation == generation && s_boneBakeGeneration == generation;
}

/// @brief 今回のモデルとクリップ数が、公開済みのベイクと同じ条件を満たすか。
bool MatchesPublishedBakeConditions(const AnimatorComponent& animator, const asset::Model& model, size_t clipCount)
{
    if (!model.skeleton || model.meshes.empty() || animator.sharedClips.empty() || clipCount == 0 || clipCount > 2) {
        return false;
    }
    return std::bit_cast<uint32_t>(animator.boneBake.sampleRate) == std::bit_cast<uint32_t>(animator.boneBakeSampleRate);
}

/// @brief 公開済みのベイクがキャッシュと一致し、クリップの時刻から骨のフレームを引けるか。
bool PublishedClipResolves(const AnimatorComponent& animator, const asset::Model& model,
                           const BoneBakeClipInput& input, bool isSource)
{
    const auto& runtime = animator.boneBake;
    const BoneBakeLookupKey key{&model, input.clip, std::bit_cast<uint32_t>(animator.boneBakeSampleRate)};
    const auto cached = s_boneBakeLookup.find(key);
    const auto& published = isSource ? runtime.source : runtime.target;
    if (cached == s_boneBakeLookup.end() || !published || cached->second.bake != published) {
        return false;
    }
    asset::BakedBoneFrame frame;
    return asset::ResolveBakedBoneFrame(*published, input.ticks / input.clip->ticksPerSecond,
        1.0, 0.0, false, frame) == asset::BoneBakeStatus::OK;
}

} // namespace

bool CanHoldBoneBake(const AnimatorComponent& animator, const asset::Model& model,
                     std::span<const BoneBakeClipInput> clips)
{
    const auto& runtime = animator.boneBake;
    const int generation = asset::AssetManager::GetAssetGeneration();
    // ベイクが現在使われており、リロードでキャッシュが失効していないことを確認する。
    if (!IsPublishedBakeCurrent(animator, generation)) {
        return false;
    }

    // 今回のモデルとブレンドが同じベイク条件を満たす場合にだけ、姿勢を再利用する。
    if (!MatchesPublishedBakeConditions(animator, model, clips.size())) {
        return false;
    }

    float sum = 0.0f;
    for (size_t index = 0; index < clips.size(); ++index) {
        const auto& input = clips[index];
        if (!input.clip || !std::isfinite(input.weight) || input.weight <= 0.0f) {
            return false;
        }
        sum += input.weight;
        if (!IsSharedClip(animator, input) || !PublishedClipResolves(animator, model, input, index == 0)) {
            return false;
        }
    }
    return std::isfinite(sum) && std::abs(sum - 1.0f) <= 0.0001f
        && (clips.size() == 2 || !runtime.target);
}

bool MaterializeBoneBakeCpu(AnimatorComponent& animator, renderer::ResourceManager& resources, bool current)
{
    auto& runtime = animator.boneBake;
    bool valid = true;
    const bool previousHistoryValid = animator.prevBoneMatricesValid;
    std::vector<math::Matrix4> previousMatrices, currentMatrices, globals;
    bool publishPrevious = false, publishCurrent = false;
    if (runtime.previousCpuDeferred && runtime.previousPoseValid && runtime.previous.source) {
        const auto& previous = runtime.previous;
        valid = asset::EvaluateBakedBoneAnimation(*previous.source, previous.frame, previousMatrices, globals,
            {previous.target.get(), previous.target ? &previous.targetFrame : nullptr, previous.blendWeight, &runtime.workspace})
            == asset::BoneBakeStatus::OK;
        animator.prevBoneMatricesValid = previousHistoryValid && valid;
        if (valid) {
            animator.prevBoneMatrices = previousMatrices;
            publishPrevious = true;
        }
    }
    if (current && runtime.cpuDeferred && runtime.active && runtime.source) {
        const bool evaluated = asset::EvaluateBakedBoneAnimation(*runtime.source, runtime.frame,
            currentMatrices, globals,
            {runtime.target.get(), runtime.target ? &runtime.targetFrame : nullptr, runtime.blendWeight, &runtime.workspace})
            == asset::BoneBakeStatus::OK;
        valid &= evaluated;
        if (evaluated) {
            animator.boneMatrices = currentMatrices;
            animator.nodeGlobalTransforms = globals;
            publishCurrent = true;
        }
    }
    runtime.previousCpuDeferred = false;
    if (current) {
        runtime.cpuDeferred = false;
    }
    if (!valid) {
        animator.prevBoneMatricesValid = false;
    }
    const auto currentBuffer = animator.skinningBuffer.Get(), previousBuffer = animator.prevSkinningBuffer.Get();
    // コンポーネントへの公開を資源操作より先に済ませ、操作中にシーン編集が走ってもローカルパケットを有効に保つ。
    if (publishCurrent) {
        BoneCbBatch::UpdatePalette(resources, currentBuffer, currentMatrices);
    }
    if (publishPrevious) {
        BoneCbBatch::UpdatePalette(resources, previousBuffer, previousMatrices);
    }
    return valid;
}

namespace {

/// @brief ソースとブレンド先のベイク結果。ブレンドしないとき target.bake は null。
struct BoneBakeSources {
    BoneBakeCachedValue source; ///< 1 つ目のクリップのベイク結果。
    BoneBakeCachedValue target; ///< 2 つ目のクリップのベイク結果。
};

/// @brief 1 回の評価で決まった値。成功したら Runtime へ公開する。
struct BoneBakeBlend {
    BoneBakeSources sources;          ///< ソースとブレンド先のベイク結果。
    asset::BakedBoneFrame frame;      ///< ソースの骨のフレーム。
    asset::BakedBoneFrame targetFrame; ///< ブレンド先の骨のフレーム。
    float weight = 0.0f;              ///< ブレンド先の重み。
    float radius = 0.0f;              ///< 保守的な境界半径。
    int generation = 0;               ///< 評価したときのアセット世代。
    bool deferCpu = false;            ///< CPU での FK 評価を後段へ回すか。
};

/// @brief ベイクを使える入力か (スケルトン・メッシュ・クリップが 1 つか 2 つ・重みの合計が 1) を確かめる。
/// @note 使えなければ理由を runtime.fallback に記録する。
/// @param[out] sum クリップの重みの合計。
bool ValidateBlendInputs(AnimatorComponent& animator, const asset::Model& model,
                         std::span<const BoneBakeClipInput> clips, float& sum)
{
    auto& runtime = animator.boneBake;
    if (!model.skeleton || model.meshes.empty()) {
        return false;
    }
    if (animator.sharedClips.empty()) {
        runtime.fallback = BoneBakeFallback::MUTABLE_CLIP;
        return false;
    }
    if (clips.empty() || clips.size() > 2) {
        runtime.fallback = BoneBakeFallback::CLIP_COUNT;
        return false;
    }
    // クリップの重みの合計が 1 であることを確かめる。
    sum = 0.0f;
    for (const auto& input : clips) {
        if (!input.clip || !std::isfinite(input.weight) || input.weight <= 0.0f) {
            runtime.fallback = BoneBakeFallback::CLIP_COUNT;
            return false;
        }
        sum += input.weight;
        if (!IsSharedClip(animator, input)) {
            runtime.fallback = BoneBakeFallback::MUTABLE_CLIP;
            return false;
        }
    }
    if (!std::isfinite(sum) || std::abs(sum - 1.0f) > 0.0001f) {
        runtime.fallback = BoneBakeFallback::CLIP_COUNT;
        return false;
    }
    return true;
}

/// @brief ソースのクリップのベイク結果をキャッシュから引く。ブレンド中なら 2 つ目も引く。
bool FindBlendSources(AnimatorComponent& animator, const asset::Model& model,
                      std::span<const BoneBakeClipInput> clips, int generation, BoneBakeSources& out)
{
    auto& runtime = animator.boneBake;
    out.source = FindCachedBoneBake(model, *clips[0].clip, animator.boneBakeSampleRate, generation);
    runtime.bakeStatus = out.source.status;
    if (!out.source.bake) {
        return false;
    }
    if (clips.size() == 2) {
        out.target = FindCachedBoneBake(model, *clips[1].clip, animator.boneBakeSampleRate, generation);
        runtime.bakeStatus = out.target.status;
        if (!out.target.bake) {
            return false;
        }
    }
    return true;
}

/// @brief ベイクされた骨のフレームをクリップの時刻から引く。
/// @note ループ・クランプ・速度は状態機械が適用済みのため、clip.loop や animator.speed を重ねて適用しない。
bool ResolveBlendFrames(const BoneBakeSources& sources, std::span<const BoneBakeClipInput> clips,
                        asset::BakedBoneFrame& frame, asset::BakedBoneFrame& targetFrame)
{
    if (asset::ResolveBakedBoneFrame(*sources.source.bake, clips[0].ticks / clips[0].clip->ticksPerSecond, 1.0, 0.0, false, frame) != asset::BoneBakeStatus::OK
        || (sources.target.bake && asset::ResolveBakedBoneFrame(*sources.target.bake, clips[1].ticks / clips[1].clip->ticksPerSecond, 1.0, 0.0, false, targetFrame) != asset::BoneBakeStatus::OK)) {
        return false;
    }
    return true;
}

/// @brief CPU での FK 評価を後段へ回して GPU の姿勢共有に任せるか。
bool ShouldDeferCpuEvaluation(const AnimatorComponent& animator, const BoneBakeCachedValue& source, int generation)
{
    const auto& runtime = animator.boneBake;
    return animator.boneBakeMode == static_cast<int>(BoneBakeMode::GPU_POSE_SHARED)
        && !animator.boneBakeRequireCpuBones && runtime.gpuReady && runtime.previousPoseValid
        && runtime.previous.source && runtime.generation == generation
        && runtime.previous.source->skeletonFingerprint == source.bake->skeletonFingerprint
        && animator.boneMatrices.size() == source.bake->bones.size();
}

/// @brief CPU で評価するなら、姿勢を計算して共有し、ワークの記録を残す。
asset::BoneBakeStatus EvaluateSharedPose(AnimatorComponent& animator, BoneBakeBlend& blend)
{
    AnimationWorkScope bakedWork(AnimationWorkPart::BAKED_FK);
    thread_local BonePoseSharing sharing;
    bool cacheHit = false;
    const auto status = sharing.Evaluate({ Time::frameCount, blend.generation, AnimationPoseShareRate() },
                              { blend.sources.source.bake, blend.frame }, { blend.sources.target.bake, blend.targetFrame }, blend.weight,
                              { animator.boneMatrices, animator.nodeGlobalTransforms, animator.boneBake.workspace }, cacheHit);
    if (auto* row = CurrentAnimationWorkRow()) {
        if (cacheHit) {
            ++row->poseCacheHits;
        } else ++row->poseCacheMisses;
    }
    return status;
}

/// @brief ブレンドの保守的な境界半径を求める。組の結果はキャッシュする。
/// @param[in,out] radius ソースの半径を渡すと、ブレンド時はブレンドの半径で置き換わる。
bool ResolveBlendRadius(const BoneBakeSources& sources, float& radius)
{
    if (!sources.target.bake) {
        return true;
    }
    const auto key = std::pair{sources.source.bake.get(), sources.target.bake.get()};
    if (const auto it = s_boneBakeBlendRadii.find(key); it != s_boneBakeBlendRadii.end()) {
        radius = it->second;
    }
    else {
        if (asset::BoneBakeBlendRadius(*sources.source.bake, *sources.target.bake, radius) != asset::BoneBakeStatus::OK) {
            return false;
        }
        s_boneBakeBlendRadii.emplace(key, radius);
    }
    return true;
}

/// @brief 評価結果を Runtime へ公開し、スキンのバウンドを更新する。
void PublishBoneBakeRuntime(AnimatorComponent& animator, const BoneBakeBlend& blend)
{
    auto& runtime = animator.boneBake;
    runtime.source = blend.sources.source.bake;
    runtime.target = blend.sources.target.bake;
    runtime.frame = blend.frame;
    runtime.targetFrame = blend.targetFrame;
    runtime.blendWeight = blend.weight;
    runtime.radius = blend.radius;
    runtime.generation = blend.generation;
    runtime.sampleRate = animator.boneBakeSampleRate;
    runtime.active = true;
    runtime.cpuDeferred = blend.deferCpu;
    runtime.fallback = BoneBakeFallback::NONE;
    animator.skinnedBoundsCenter = math::Vector3::ZERO;
    animator.skinnedBoundsRadius = blend.radius;
}

} // namespace

bool TryEvaluateBoneBake(AnimatorComponent& animator, const asset::Model& model,
                         std::span<const BoneBakeClipInput> clips)
{
    auto& runtime = animator.boneBake;
    runtime.active = false;
    runtime.fallback = BoneBakeFallback::INVALID_SOURCE;
    // ベイクを使える入力か確かめる。使えなければ理由を記録して通常の経路へ戻す。
    float sum = 0.0f;
    if (!ValidateBlendInputs(animator, model, clips, sum)) {
        return false;
    }
    BoneBakeBlend blend;
    blend.generation = asset::AssetManager::GetAssetGeneration();
    if (!FindBlendSources(animator, model, clips, blend.generation, blend.sources)) {
        return false;
    }
    const auto& source = blend.sources.source;
    if (!ResolveBlendFrames(blend.sources, clips, blend.frame, blend.targetFrame)) {
        runtime.fallback = BoneBakeFallback::INVALID_CLOCK;
        return false;
    }
    blend.weight = blend.sources.target.bake ? clips[1].weight / sum : 0.0f;
    if (runtime.source && (runtime.generation != blend.generation
        || runtime.source->skeletonFingerprint != source.bake->skeletonFingerprint)) {
        animator.prevBoneMatricesValid = false;
    }
    // CPU で FK を評価するか、GPU へ任せるかを決める。CPU で評価するときは姿勢の共有を経由する。
    blend.deferCpu = ShouldDeferCpuEvaluation(animator, source, blend.generation);
    asset::BoneBakeStatus status = asset::BoneBakeStatus::OK;
    if (!blend.deferCpu) {
        status = EvaluateSharedPose(animator, blend);
    }
    runtime.bakeStatus = status;
    if (status != asset::BoneBakeStatus::OK) {
        return false;
    }
    blend.radius = source.bake->conservativeRadius;
    if (!ResolveBlendRadius(blend.sources, blend.radius)) {
        return false;
    }
    PublishBoneBakeRuntime(animator, blend);
    return true;
}
}
