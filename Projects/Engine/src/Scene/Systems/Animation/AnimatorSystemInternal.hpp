/// @file    AnimatorSystemInternal.hpp
/// @brief   AnimatorSystem の翻訳単位が共有する型と、翻訳単位をまたいで呼ぶ関数の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note AnimatorSystem.cpp の匿名名前空間にあった定義を、役割ごとの翻訳単位から読めるよう移した。振る舞いは変えていない。
/// @note この翻訳単位群の外へは公開しない。公開する窓口は AnimatorSystem.hpp。
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include "BoneCbBatch.hpp"
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>

namespace fbzz::asset { struct Skeleton; }
namespace fbzz::renderer { class ResourceManager; }
namespace fbzz::scene {
class GameObject;
class Scene;
}

namespace fbzz::scene::animator_system_detail {

using NodeLocalPose = AnimatorNodeLocalPose;

struct SkinningCB {
    math::Matrix4 boneMatrices[asset::MAX_SKINNING_BONES];
};

inline float WrapTime(float time, float duration)
{
    if (duration <= 0.0f) {
        return 0.0f;
    }
    float wrapped = std::fmod(time, duration);
    return wrapped < 0.0f ? wrapped + duration : wrapped;
}

/// @brief あるクリップに対して確定したルートモーション設定。
/// @note 解決を 1 か所に集め、「ポーズから抜く軸」と「delta に載せる軸」を食い違わせない。
struct ResolvedRootMotion {
    uint32_t trackIndex = UINT32_MAX;
    bool applyXZ       = false; ///< apply* は delta に載せる軸。mode == None のときは全て false。
    bool applyY        = false;
    bool applyRotation = false;
    bool stripXZ       = false; ///< strip* はポーズから除去する軸。抽出軸は必ず除去する (残すと Transform とポーズで二重に進む)。
    bool stripY        = false;
    bool stripRotation = false;

    bool HasTrack() const { return trackIndex != UINT32_MAX; }
    bool ExtractsAnyAxis() const { return applyXZ || applyY || applyRotation; }
};

struct WeightedClip {
    const asset::AnimationClip* clip   = nullptr;
    const BlendTreeMotion*      motion = nullptr;
    double                      ticks  = 0.0;
    float                       weight = 0.0f;
    float                       ikWeight = 1.0f;
    ResolvedRootMotion          rootMotion{}; ///< クリップごとに持ち weight で合成する。1 本だけ見ると Walk↔Run が 0.5 を跨ぐ瞬間に移動量が飛ぶ。
    bool                        reverse = false; ///< ループ跨ぎの判定方向が反転する。
};

/// @brief 名前の値だけを保持し、借用ごとに可変クリップと骨格の対応を検証する。
/// @note 完全一致と正規化一致は元の先頭 track を優先し、アセットや前 actor への参照を残さない。
class NodeTrackBinding {
public:
    void Bind(const asset::AnimationClip* clip, const std::vector<std::string>& nodeNames,
              const std::vector<std::string>& canonicalNodeNames, uint64_t nodeNameVersion)
    {
        const size_t trackCount = clip ? clip->tracks.size() : 0;
        bool tracksChanged = m_trackNames.size() != trackCount;
        for (size_t index = 0; !tracksChanged && index < trackCount; ++index) {
            tracksChanged = m_trackNames[index] != clip->tracks[index].nodeName;
        }
        if (!tracksChanged && m_nodeNameVersion == nodeNameVersion) {
            return;
        }

        if (tracksChanged) {
            m_trackNames.resize(trackCount);
            m_canonicalTrackNames.resize(trackCount);
            m_exactOrder.resize(trackCount);
            m_canonicalOrder.resize(trackCount);
            for (size_t index = 0; index < trackCount; ++index) {
                m_trackNames[index] = clip->tracks[index].nodeName;
                m_canonicalTrackNames[index] = asset::CanonicalNodeName(m_trackNames[index]);
                m_exactOrder[index] = index;
                m_canonicalOrder[index] = index;
            }
            const auto sortByName = [](auto& order, const auto& names) {
                std::sort(order.begin(), order.end(), [&names](size_t left, size_t right) {
                    return names[left] == names[right] ? left < right : names[left] < names[right];
                });
            };
            sortByName(m_exactOrder, m_trackNames);
            sortByName(m_canonicalOrder, m_canonicalTrackNames);
        }

        m_nodeTrackIndices.resize(nodeNames.size());
        for (size_t index = 0; index < nodeNames.size(); ++index) {
            size_t track = FindIndex(m_exactOrder, m_trackNames, nodeNames[index]);
            if (track == NO_TRACK) {
                track = FindIndex(m_canonicalOrder, m_canonicalTrackNames, canonicalNodeNames[index]);
            }
            m_nodeTrackIndices[index] = track;
        }
        m_nodeNameVersion = nodeNameVersion;
    }

    const asset::NodeAnimationTrack* Resolve(const asset::AnimationClip& clip, size_t nodeIndex) const
    {
        const size_t index = m_nodeTrackIndices[nodeIndex];
        return index < clip.tracks.size() ? &clip.tracks[index] : nullptr;
    }

private:
    static constexpr size_t NO_TRACK = (std::numeric_limits<size_t>::max)();
    static size_t FindIndex(const std::vector<size_t>& order, const std::vector<std::string>& names,
                            const std::string& name)
    {
        const auto found = std::lower_bound(order.begin(), order.end(), name,
            [&names](size_t index, const std::string& target) { return names[index] < target; });
        return found != order.end() && names[*found] == name ? *found : NO_TRACK;
    }
    std::vector<std::string> m_trackNames;
    std::vector<std::string> m_canonicalTrackNames;
    std::vector<size_t> m_exactOrder;
    std::vector<size_t> m_canonicalOrder;
    std::vector<size_t> m_nodeTrackIndices;
    uint64_t m_nodeNameVersion = (std::numeric_limits<uint64_t>::max)();
};

/// @brief 加重クリップ集合からノード 1 つのローカル姿勢を合成する。位置・スケールは線形、回転は逐次 Slerp。
/// @return 有効なクリップが無ければバインド姿勢。
NodeLocalPose BlendNodePose(const asset::SkeletonNode& node,
                            const std::vector<WeightedClip>& clips,
                            const std::vector<NodeTrackBinding>* bindings = nullptr, size_t nodeIndex = 0);

/// @brief 1 actor の連続した FK と Bone 適用だけで合成済みローカル姿勢を共有する。
/// @note 入力参照は保存せず、次 actor には名前・対応添字・作業配列の容量だけを再利用する。
/// @note マスク IO のログ sink が再入しても、外側の保存域を移動・上書きしない。
class BlendedLocalPoseWorkspace {
public:
    BlendedLocalPoseWorkspace(const asset::Skeleton& skeleton, const std::vector<WeightedClip>& clips,
                              std::span<const NodeLocalPose> source = {}, float targetWeight = 1.0f)
        : m_source(source), m_targetWeight(targetWeight)
    {
        auto& pool = GetPool();
        if (pool.depth == pool.entries.size()) {
            pool.entries.push_back(std::make_unique<Storage>());
        }
        m_storage = pool.entries[pool.depth].get();
        const size_t nodeCount = skeleton.nodes.size();
        bool nodesChanged = m_storage->nodeNames.size() != nodeCount;
        for (size_t index = 0; !nodesChanged && index < nodeCount; ++index) {
            nodesChanged = m_storage->nodeNames[index] != skeleton.nodes[index].name;
        }
        if (nodesChanged) {
            ++m_storage->nodeNameVersion;
            m_storage->nodeNames.resize(nodeCount);
            m_storage->canonicalNodeNames.resize(nodeCount);
            for (size_t index = 0; index < nodeCount; ++index) {
                m_storage->nodeNames[index] = skeleton.nodes[index].name;
                m_storage->canonicalNodeNames[index] = asset::CanonicalNodeName(skeleton.nodes[index].name);
            }
        }
        if (m_storage->trackBindings.size() < clips.size()) {
            m_storage->trackBindings.resize(clips.size());
        }
        for (size_t index = 0; index < clips.size(); ++index) {
            m_storage->trackBindings[index].Bind(clips[index].clip, m_storage->nodeNames,
                                                 m_storage->canonicalNodeNames, m_storage->nodeNameVersion);
        }
        m_storage->poses.resize(nodeCount);
        m_storage->resolved.assign(nodeCount, 0);
        m_storage->evaluationVisited.assign(nodeCount, 0);
        m_storage->propagationVisited.assign(nodeCount, 0);
        ++pool.depth;
    }
    ~BlendedLocalPoseWorkspace()
    {
        m_storage->poses.clear();
        m_storage->resolved.clear();
        --GetPool().depth;
    }
    BlendedLocalPoseWorkspace(const BlendedLocalPoseWorkspace&) = delete;
    BlendedLocalPoseWorkspace& operator=(const BlendedLocalPoseWorkspace&) = delete;

    /// @pre 共有が有効な間、nodeIndex は借用開始時の skeleton.nodes の有効添字。
    /// @note FK 未到達ノードは Bone の実体確認後に初めて評価し、従来の欠損ノード fallback を保つ。
    NodeLocalPose Sample(size_t nodeIndex, const asset::SkeletonNode& node,
                         const std::vector<WeightedClip>& clips)
    {
        if (!m_reuse) {
            return BlendSource(nodeIndex, BlendNodePose(node, clips));
        }
        if (m_storage->resolved[nodeIndex] == 0) {
            m_storage->poses[nodeIndex] = BlendSource(
                nodeIndex, BlendNodePose(node, clips, &m_storage->trackBindings, nodeIndex));
            m_storage->resolved[nodeIndex] = 1;
        }
        return m_storage->poses[nodeIndex];
    }
    void Invalidate()
    {
        m_reuse = false;
    }
    std::vector<uint8_t>& EvaluationVisited() { return m_storage->evaluationVisited; }
    std::vector<uint8_t>& PropagationVisited() { return m_storage->propagationVisited; }

private:
    NodeLocalPose BlendSource(size_t index, const NodeLocalPose& target) const
    {
        if (m_source.empty()) {
            return target;
        }
        const auto& source = m_source[index];
        if (m_targetWeight == 0.0f) {
            return source;
        }
        return {
            math::Vector3::Lerp(source.translation, target.translation, m_targetWeight),
            math::Quaternion::Slerp(source.rotation, target.rotation, m_targetWeight).Normalized(),
            math::Vector3::Lerp(source.scale, target.scale, m_targetWeight),
        };
    }

    struct Storage {
        std::vector<NodeLocalPose> poses;
        std::vector<uint8_t> resolved;
        std::vector<uint8_t> evaluationVisited;
        std::vector<uint8_t> propagationVisited;
        std::vector<std::string> nodeNames;
        std::vector<std::string> canonicalNodeNames;
        std::vector<NodeTrackBinding> trackBindings;
        uint64_t nodeNameVersion = 0;
    };
    struct Pool {
        std::vector<std::unique_ptr<Storage>> entries;
        size_t depth = 0;
    };
    static Pool& GetPool()
    {
        static thread_local Pool pool;
        return pool;
    }
    Storage* m_storage = nullptr;
    bool m_reuse = true;
    std::span<const NodeLocalPose> m_source;
    float m_targetWeight;
};

/// @brief ステートマシン 1 本ぶんの states とランタイム変数を参照で束ねたビュー。
/// @note Base Layer の状態は AnimatorComponent 直下にあり外部が直接読むので、構造体へ畳まずビューで共通化する。
struct StateMachineScope {
    std::vector<AnimationState>&            states;
    const std::vector<AnimationTransition>& anyStateTransitions;
    const std::string&                      defaultStateName;
    std::string&                            currentStateName;
    float&                                  stateTime;
    std::string&                            blendToState;
    float&                                  blendToTime;
    float&                                  blendWeight;
    float&                                  blendDuration;
};

/// @brief 名前でステートを探す。見つからなければ nullptr。
/// @note const / 非 const どちらのリストも同じ呼び出しで受けるので template にしている。
template<class StateList>
auto* FindState(StateList& states, const std::string& stateName)
{
    const auto found = std::find_if(states.begin(), states.end(),
        [&stateName](const AnimationState& state) { return state.name == stateName; });
    return found == states.end() ? nullptr : &*found;
}

/// @brief 現在の骨位置から、カリング用の球を owner ローカル空間で組み直す。
/// @note バインドポーズ由来の球だと、骨を大きく動かす構成で球だけ取り残されて明滅する。
/// @note 肉の厚みは Renderer ごとに違うので足さない。読む側 (ComputeSkinnedWorldBounds) が足す。
void UpdateSkinnedBounds(AnimatorComponent& animator, const asset::Skeleton& skeleton);

/// @brief スケルトンのリファレンスポーズを boneMatrices と定数バッファへ送る。
/// @param[in] skeleton nullptr (スケルトン未解決) のときだけ単位行列を送る。
/// @note 単位行列は正しい無アニメ状態ではない。Blender 製 FBX はアーマチュアが -90°X を担うので 90° 倒れる。
/// @note boneMatrices は IKSystem / MeshTrailRenderPass / ParticlePass / AnimatorDebugPass も読むので CPU 側も揃える。
void UploadBindPose(AnimatorComponent& animator,
                    renderer::ResourceManager& resources,
                    const asset::Skeleton* skeleton = nullptr);

/// @brief 現在の boneMatrices を前フレームのパレットとして確定させる。
/// @pre ポーズを上書きする直前に、1 フレーム 1 回だけ呼ぶ。
void SnapshotPreviousBonePalette(AnimatorComponent& animator,
                                 renderer::ResourceManager& resources);

/// @brief EvaluateNBlendedNodeRecursive が全ノードで共有する入力と出力。
struct NBlendedEvaluation {
    const asset::Skeleton& skeleton;         ///< 評価するスケルトン。
    const std::vector<WeightedClip>& clips;  ///< 合成する重み付きクリップ列。
    std::vector<math::Matrix4>& palette;     ///< スキニングパレットの書き込み先。
    std::vector<math::Matrix4>& nodeGlobals; ///< ノードのグローバル行列の書き込み先。
    std::vector<uint8_t>& visited;           ///< ノードごとの処理済みフラグ。skeleton.nodes と同じ長さで 0 初期化済み。
    BlendedLocalPoseWorkspace& localPoses;   ///< 合成済みローカル姿勢の共有。
    AnimationWorkRow* observation;           ///< 計測先。nullptr なら数えない。
};

/// @brief ノードを親から再帰でたどり、重み付きクリップ列を合成して palette と nodeGlobals を埋める。
/// @note visited で各ノードを 1 回だけ処理する。壊れたキャッシュの循環参照でフレームが返らなくなるのを防ぐ。
void EvaluateNBlendedNodeRecursive(const NBlendedEvaluation& eval,
                                   int nodeIndex,
                                   const math::Matrix4& parentGlobal);

/// @brief 重み付きクリップ列を合成した姿勢を、各ボーン GameObject の Transform へ書き戻す。
/// @param[in] baseMask 非 nullptr のとき、マスク重みが 1 未満のボーンはバインド姿勢へ寄せる。
void ApplyNBlendedPoseToBones(Scene& scene,
                              const asset::Skeleton& skeleton,
                              const std::vector<WeightedClip>& clips,
                              SkinnedMeshRenderer& smr,
                              const asset::AvatarMaskAsset* baseMask,
                              BlendedLocalPoseWorkspace& localPoses);

/// @brief Animator の設定とクリップから、そのクリップのルートモーション構成を確定する。
/// @note 抽出と除去は必ずここで一緒に決める。片方だけクリップ側フラグを読むと前進成分が消える。
ResolvedRootMotion ResolveRootMotion(const AnimatorComponent& animator,
                                     const asset::AnimationClip& clip);

/// @brief ルートモーションの抽出・適用・Script 通知をまとめて行う。
/// @pre ポーズ評価より前に呼ぶ。
/// @param[in] frameCount 現在のフレーム番号 (SystemContext::frameCount)。ルートモーションの履歴をフレームで識別する。
void ProcessRootMotion(Scene& scene,
                       AnimatorComponent& animator,
                       GameObject& owner,
                       const std::vector<WeightedClip>& clips,
                       float dt,
                       std::uint64_t frameCount);

/// @brief ルートモーションの delta・速度・エンジン適用済みフラグを初期値へ戻す。
void ClearRootMotionDelta(AnimatorComponent& animator);

/// @brief モーフウェイトが前回から変わったときだけ、モーフ適用済みの頂点バッファを作り直して GPU へ送る。
void UpdateMorphVertexBuffers(SkinnedMeshRenderer& smr,
                              renderer::ResourceManager& resources);

/// @brief 全レイヤーのステート・BlendTree・Additive 基準・外部参照が指すクリップを animator.clips へ読み込む。
/// @note clips を作り直すと clip ポインタが無効になるので、それをキーにする rootMotionSamples も捨てる。
void LoadClips(AnimatorComponent& animator);

/// @brief .mask をパスが変わったときだけ読み込む。Base Layer と各 AnimationLayer で共用する。
/// @note 毎フレーム TOML をパースすると数十体で破綻する。
/// @note 作り直しの根拠: ref.path が前回読んだ ref.loadedPath と変わったとき。空になったら読んだ結果を捨てる。
/// @note 読み込みに失敗したパスは、path が変わるまで再試行しない。
void SyncAvatarMask(AnimationMaskRef& ref);

/// @brief コントローラーのパスが変わったとき、またはアセットがディスクで書き換わったときに、コントローラーを読み直して派生キャッシュを捨てる。
void RefreshAnimatorAssets(AnimatorComponent& animator);

/// @brief クリップ名で探す。完全一致を優先し、無ければ大文字小文字を無視した部分一致。
/// @note エクスポーターによっては "Walk" が "Armature|Walk" のようにプレフィックス付きになる。
const asset::AnimationClip* FindClipByName(const AnimatorComponent& animator,
                                           const std::string& clipName);

/// @brief ステートのクリップを Source → 名前 → clipIndex の順で解決する。
/// @note Mixamo はクリップ名が "mixamo.com" になり名前検索が効かないので clipIndex へ落とす。
const asset::AnimationClip* FindClipForState(const AnimatorComponent& animator,
                                             const AnimationState& state);

/// @brief ステートが再生するクリップ列を、重み・ルートモーション設定・逆再生の有無つきで作る。
/// @param[in] stateTime ステートに入ってからの経過秒。
std::vector<WeightedClip> BuildStateClips(const AnimatorComponent& animator,
                                          const AnimationState& state,
                                          float stateTime);

/// @brief ステートの周期 [s] を返す。Clip はクリップ長、BlendTree は全 Motion の最大実効長。
/// @note BlendTree の周期は Weight に依存させない。依存させると Damping 中に位相が飛ぶ。
float GetStateDuration(const AnimatorComponent& animator, const AnimationState& state);

/// @brief BlendTree の入力値を時定数 dampTime [s] の指数補間で平滑化する。
/// @note Script が離散的に値を入れても Weight を連続させる。2D は入力を離した瞬間の方向の飛びも抑える。
void UpdateBlendTreeDampingIn(AnimatorComponent& animator,
                              std::vector<AnimationState>& states,
                              float dt);

/// @brief Base Layer のステートに UpdateBlendTreeDampingIn を適用する。
void UpdateBlendTreeDamping(AnimatorComponent& animator, float dt);

/// @brief 現在の Weight でサイクル周波数を加重平均し、共通の正規化位相を積分する。
/// @note 最長クリップへ引き伸ばす同期だと本来の速度が失われる。単独 Motion は元速度、ブレンド中は中間テンポになる。
void AdvanceBlendTreePhase(AnimatorComponent& animator,
                           AnimationState& state,
                           float stateTime,
                           float dt);

/// @brief AnimationLayer のステートマシンを StateMachineScope として束ねる。
StateMachineScope LayerScope(AnimationLayer& layer);

/// @brief defaultStateName (無ければ states[0]) で初期化する。currentStateName が設定済みなら何もしない。
void InitStateMachineScoped(StateMachineScope scope);

/// @brief Base Layer のステートマシンを初期化する。
void InitStateMachine(AnimatorComponent& animator);

/// @brief ステートマシンを 1 フレーム進める。クロスフェード中は新たな遷移を評価しない。
void UpdateStateMachineScoped(AnimatorComponent& animator, StateMachineScope scope, float dt);

/// @brief Base Layer のステートマシンを 1 フレーム進める。
void UpdateStateMachine(AnimatorComponent& animator, float dt);

/// @brief source の重みを (1 - targetWeight) 倍、target の重みを targetWeight 倍して、target を source の末尾へ連結する。
/// @note 結果は source に入る。target の要素は連結後も残るが、重みは書き換わる。
void AppendBlendedClips(std::vector<WeightedClip>& source, std::vector<WeightedClip>& target,
                        float targetWeight);

/// @brief クロスフェード中に遷移先ステートからの次の遷移が成立したら、その時点のポーズを interruptedPose へ保存して新しい遷移を始める。
/// @return 割り込んだら true。ルートモーション抽出中・外部ポーズ・割り込み非対応のステートが絡むときは false。
bool TryInterruptPoseBlend(AnimatorComponent& animator, const asset::Skeleton& skeleton);

/// @brief Base Layer の全身ポーズの上へ、追加レイヤーをボーン単位の weight で Override / Additive 合成する。
/// @pre RunStateMachineAnimatorPath の後に呼ぶ。
void ApplyAnimationLayers(AnimatorComponent& animator,
                          const asset::Skeleton& skeleton,
                          Scene& scene,
                          GameObject& owner,
                          SkinnedMeshRenderer& smr,
                          float dt);

} // namespace fbzz::scene::animator_system_detail
