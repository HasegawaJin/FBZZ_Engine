/// @file    AnimatorComponent.hpp
/// @brief   スケルタルアニメーション再生状態コンポーネント。
/// @author  Hasegawa Jin
/// @date    2026-05-24

/// @note Model の AnimationClip を参照し、現在時刻や再生速度を保持する。骨行列の計算と GPU 転送、
/// @note State/BlendTree を統一したステートマシンの評価は AnimatorSystem が行う。
#pragma once
#include <Engine/Scene/Components/Rendering/TransientGpuState.hpp>
#include <Engine/Api.hpp>

#include <Engine/Asset/Animation/Clips/AnimationClip.hpp>
#include <Engine/Asset/Animation/Controllers/AnimatorControllerDefinition.hpp>
#include <Engine/Scene/Components/Animation/AnimatorTypes.hpp>
#include <Engine/Asset/AssetHandle.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Engine/Scene/Components/Animation/BoneBakeTypes.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::asset { struct Model; }

namespace fbzz::scene {


/// @brief 存在しないレイヤー名で命令系 API を叩いたことを報告する。同じ (API, 名前) の組は最初の 1 回だけ出す。
/// @note PlaySlot/StopSlot/PlayLayerState/SetLayerWeight は名前不一致だと無言で戻るため、原因切り分けにこの報告が要る。
/// @note 定義は src/Scene/Components/AnimatorComponent.cpp に置く。Logger 依存を広く include されるこのヘッダーへ持ち込まないため。
/// @note 一致に失敗したときしか呼ばれない。成功経路には何も足さない。
FBZZ_ENGINE_API void ReportUnknownAnimationLayer(const char* api,
                                 std::string_view layerName,
                                 const std::vector<AnimationLayer>& available);

/// @brief アニメーション再生・ステートマシン・ルートモーションを統括する主コンポーネント。
/// @note GPU 所有権と再確保用キャッシュは Component の値コピーへ含めない。
struct AnimatorComponentGpuState {
    renderer::OwnedResource<renderer::ConstantBufferTag> skinningBuffer; ///< 現フレームのスキニング行列をシェーダーへ渡す定数バッファの所有ハンドル。
    renderer::OwnedResource<renderer::ConstantBufferTag> prevSkinningBuffer; ///< 速度を求めるために、前フレームのスキニング行列を渡す定数バッファの所有ハンドル。
};

/// @brief アニメーションクリップとステートマシンを持ち、スケルトンの姿勢を決めるコンポーネント。
struct AnimatorComponent : TransientGpuState<AnimatorComponentGpuState> {
    /// @name 後方互換フィールド (states が空のとき使用)
    /// @{
    bool        enabled    = true; ///< この Animator の時刻と姿勢の評価を行うかどうか。
    std::string controllerPath; ///< 共有 Animator Controller アセットへの参照。空なら Component 内蔵定義を使う
    std::string loadedControllerPath; ///< ランタイム専用。参照変更時だけ Controller を再読み込みする
    float       speed      = 1.0f; ///< この Animator のアニメーション再生速度の倍率。
    float       localTimeScale = 1.0f; ///< speed による凍結と独立した時計倍率。ランタイム専用。
    bool        playing    = true; ///< 再生時刻を進めるかどうか。停止しても姿勢評価は有効にできる。
    /// @brief クリップの代わりに Script が骨のローカルを書く構成であることを示す。
    /// @note オフだと «評価できるクリップが無い» フレームで骨がバインドポーズへ戻り、Script の
    /// @note       姿勢が毎フレーム消える。かといって Animator を外すとスキニングパレットを
    /// @note       埋める者がいなくなる (Skinning/GeometryPass は親を辿って Animator を探す)。
    /// @note enabled=false は Animator の評価自体を止めパレットが作られない。playing は
    /// @note       再生位置を止めるだけでバインドポーズへ戻す経路は残る。externalPose はどちらとも別軸。
    bool        externalPose = false; ///< スクリプトなどの外部処理から骨のローカル姿勢を与えるかどうか。
    bool poseLodEnabled = false; ///< 任意で姿勢サンプリングの LOD を使う。状態時間とイベントは毎フレーム更新し、距離はワールド空間の [m]、間隔は [s] で指定する。
    int boneBakeMode = static_cast<int>(BoneBakeMode::LEGACY); ///< 0 は通常の Animator、1 は CPU のベイク済みサンプリング、2 は GPU 共有再生。既定値は従来の FBX 再生を維持する。
    float boneBakeSampleRate = 60.0f; ///< ベイク済みボーンアニメーションを生成するサンプルの頻度 [Hz]。
    float boneBakeMinDistance = 20.0f; ///< カメラからこの距離 [m] 以上であればベイク姿勢を使える。
    bool boneBakeRequireCpuBones = true; ///< CPU でボーンやソケットを参照する処理がなければ false にできる。カメラ付近とリグ制御下では通常の順運動学を維持する。
    BoneBakeRuntime boneBake; ///< 実行時のみ。Velocity、専用シェーダーと GPU 再生の失敗に備え、現在と前回の CPU パレットを保持する。
    float poseLodNearDistance = 20.0f; ///< 姿勢を毎フレーム評価する近距離領域の外端までのカメラ距離 [m]。
    float poseLodFarDistance = 60.0f; ///< 遠距離用の評価間隔へ切り替わるカメラ距離 [m]。
    float poseLodMidInterval = 1.0f / 30.0f; ///< 中距離の姿勢サンプリングの間隔 [秒]。
    float poseLodFarInterval = 1.0f / 15.0f; ///< 遠距離の姿勢サンプリングの間隔 [秒]。
    float poseUpdateElapsed = 0.0f; ///< 最後の姿勢評価から蓄積した再評価判定用の時間 [秒]。
    bool poseEvaluatedThisFrame = false; ///< このフレームで新しい姿勢を評価したかどうか。
    std::uint64_t poseEvaluationCount = 0; ///< 診断用に数える姿勢評価の累計回数。
    std::string poseStateName; ///< 最後の姿勢評価時に参照したステートの名前。
    const asset::Skeleton* poseSkeleton = nullptr; ///< 最後の姿勢評価に使ったスケルトンの非所有参照。差し替えの照合に使う。
    /// @brief カメラからの距離に応じて姿勢を更新する間隔を設定する。
    /// @param[in] enabledValue 距離による姿勢更新 LOD を有効にする場合は true。
    /// @param[in] nearDistance 毎フレーム更新する範囲の上限 [ワールド m]。
    /// @param[in] farDistance 中距離の更新間隔を使う範囲の上限 [ワールド m]。
    /// @param[in] midInterval 中距離の姿勢更新間隔 [s]。
    /// @param[in] farInterval 遠距離の姿勢更新間隔 [s]。
    /// @return 距離や間隔が非有限、逆順、負数の場合、または遠距離の間隔が 1 秒を超える場合は false を返し設定を維持する。
    FBZZ_ENGINE_API bool SetUpdateLod(bool enabledValue, float nearDistance, float farDistance, float midInterval, float farInterval);
    /// @note ルートモーションの適用先・解決方法・軸マスク。VFX の決定論的 Preview は mode = None を
    /// @note 使い、姿勢だけを評価して Transform を動かさない。
    RootMotionSettings rootMotion; ///< ルートモーションの抽出元、適用先、抽出する軸の設定。

    /// @note ステートから参照されないクリップ (演出専用) のソース。LoadClips はステートと Additive
    /// @note 基準からしか集めないため、ここに宣言が無いと Slot へ差し込んでも参照が解決できず黙って畳まれる。
    std::vector<std::string> externalClipSources; ///< ステートから参照しない、スロットや演出専用クリップのソース。

    std::vector<asset::AnimationClip> clips; ///< ランタイム専用。初回更新時にステート参照から再構築する。
    /// @note 不変キーは AssetManager が所有し、リロードやアンロード後は世代付きハンドルを解決し直す。
    using ClipReference = AnimatorClipReference; ///< 値型は AnimatorTypes.hpp。従来の AnimatorComponent::ClipReference の名前を残す別名。
    std::vector<ClipReference> sharedClips; ///< 独立したアセットまたはモデルが所有するクリップへの参照一覧。
    /// @brief クリップ数を返す。個別に持たなければ共有クリップの数。
    [[nodiscard]] std::size_t ClipCount() const { return clips.empty() ? sharedClips.size() : clips.size(); }
    /// @return 無効なハンドルは空のクリップを返す。手動で渡したクリップは値の配列として扱う。
    [[nodiscard]] FBZZ_ENGINE_API const asset::AnimationClip& ClipAt(std::size_t index) const;
    /// @brief 登録したクリップを範囲 for で列挙するための範囲。
    struct ClipRange {
        const AnimatorComponent* owner; ///< この範囲がクリップを列挙する Animator の非所有参照。
        /// @brief クリップを添字で進む走査子。
        struct Iterator {
            const AnimatorComponent* owner; ///< 反復中にクリップを解決する Animator の非所有参照。
            std::size_t index; ///< 現在のクリップを ClipAt で取得するための添字。
            /// @brief 現在のクリップを返す。
            const asset::AnimationClip& operator*() const { return owner->ClipAt(index); }
            /// @brief 次のクリップへ進む。
            /// @return 自身への参照。
            Iterator& operator++()
            {
                ++index;
                return *this;
            }
            /// @brief 同じ Animator の同じ位置か比べる。
            bool operator==(const Iterator&) const = default;
        };
        /// @brief 先頭のクリップの位置を返す。
        Iterator begin() const { return {owner, 0}; }
        /// @brief 末尾の次の位置を返す。
        Iterator end() const { return {owner, owner->ClipCount()}; }
    };
    /// @brief クリップの範囲を返す。
    [[nodiscard]] ClipRange Clips() const { return {this}; }
    std::vector<std::string> clipSourcePaths; ///< clips と同じ添字でロード元を保持し、同名クリップを Source Path で識別する。
    bool clipsLoaded          = false; ///< 現在の設定からクリップ参照を構築済みかどうか。
    int  clipsAttemptGeneration = -1; ///< 最後に LoadClips を試行したときの FlushGeneration。
    /// @note 最後に Controller/クリップ/マスクを取り込んだときのアセット世代。AssetManager の現在値と
    /// @note 食い違う間は派生キャッシュが古い。
    int  appliedAssetGeneration = -1; ///< クリップなどを最後に取り込んだ AssetManager の世代。-1 は未適用。

    /// @brief スキニング後の骨が実際にいる位置 (owner のローカル空間)。
    /// @note カリング球はバインドポーズの submesh バウンズをそのまま運んでいたため、Script が
    /// @note       骨を大きく動かす構成では球と実体がずれ、部位ごとに独立して視錐台外/遮蔽物中へ消える。
    /// @note 半径 0 は「未計算」を意味する。スケルトン未所持や停止中は骨姿勢が確定しないため、
    /// @note       カリング側はこの場合バインドポーズ球へフォールバックする。
    math::Vector3 skinnedBoundsCenter{}; ///< 確定した骨を包むカリング球の中心。オーナーのローカル座標 [m]。
    float         skinnedBoundsRadius = 0.0f; ///< 確定した骨姿勢を囲むカリング球の半径 [m]。0 は未計算。

    std::vector<math::Matrix4> boneMatrices; ///< スキニングで頂点を変形するための、ボーン番号ごとの確定行列。
    std::vector<math::Matrix4> nodeGlobalTransforms; ///< ノード番号ごとの、親階層を積み上げたオーナーのローカル空間での姿勢行列。

    /// @brief 前フレームの確定ボーンパレット。VelocityPass が VS で前フレーム頂点位置を組み直す
    /// @note        際に使う (b2 = CB_PREV_SKINNING へ束縛)。
    /// @note コンピュートスキニング出力は GPU 書き込み頂点バッファで VS の SRV として読めず、
    /// @note       DrawCall::vsBuffers も StructuredBufferTag しか受けないため、パレット2本を VS へ渡し
    /// @note       2回スキニングする形にしている。
    /// @note boneMatrices の最終書き込み者は SpringBoneSystem。AnimatorSystem が上書きする直前に
    /// @note       スナップショットを取ることで「前フレームの最終ポーズ」になる (フレーム末ではなく次フレーム頭)。
    std::vector<math::Matrix4> prevBoneMatrices; ///< 速度計算に使用する前フレームの確定ボーンパレット。
    bool prevBoneMatricesValid = false; ///< prevBoneMatrices が有効か。初回フレームは前フレームが存在しないため速度 0 にする。
    /// @}

    /// @name ステートマシン定義 (シリアライズ対象)
    /// @{
    std::string                    defaultStateName; ///< 初期ステート名。空なら states[0]
    std::vector<AnimationState>    states; ///< ベースレイヤーが評価するステートの一覧。
    std::vector<AnimationTransition> anyStateTransitions; ///< 現在ステートを問わず評価する割り込み遷移。通常遷移より後に評価する。
    std::vector<AnimatorParameter> parameters; ///< 遷移条件とブレンドツリーで評価する名前付きの入力値。
    std::vector<AnimationLayer> layers; ///< index 0 の Base Layer は既存 state machine が担い、この配列は追加 Layer のみを保持する。
    /// @note Base Layer 自身のマスク。空なら全身に効く (従来動作)。マスク外のボーンはバインドポーズの
    /// @note まま残り、上のレイヤーだけが動かす形になる。
    AnimationMaskRef baseLayerMask; ///< ベースレイヤーの姿勢を反映するボーンのマスク。空なら全身。
    std::vector<std::pair<std::string, float>> currentBlendWeights; ///< 現在の BlendTree 評価結果。Script/Editor のデバッグ表示に使用する。
    float currentBlendDuration = 0.0f; ///< 現在のブレンド結果の実効クリップ長 [秒]。
    float currentIKWeight = 1.0f; ///< 現在の姿勢にブレンドした IK の影響度。0 は FK のみ、1 は全適用。
    /// @}

    /// @name ランタイム専用 (シリアライズしない)
    /// @{
    /// @note 現在再生中のステート名。
    std::string currentStateName; ///< ベースレイヤーで現在再生しているステートの名前。
    float       stateTime     = 0.0f; ///< 現ステートの再生秒数

    std::string blendToState; ///< 遷移中クロスフェード管理。blendToState が空でなければ遷移中。
    float       blendToTime   = 0.0f; ///< 遷移先ステートの再生秒数
    float       blendWeight   = 0.0f; ///< 0=現ステート, 1=遷移先
    float       blendDuration = 0.25f; ///< 今回の遷移のクロスフェード時間キャッシュ
    /// @note 割り込み時のベース姿勢。IK や追加レイヤー適用前のローカル TRS を保持する。
    struct InterruptedPose {
        const asset::Skeleton* skeleton = nullptr; ///< 割り込み前のポーズの保存に用いたスケルトンの非所有参照。
        std::vector<AnimatorNodeLocalPose> nodes; ///< 割り込みで保存したノードごとのローカル姿勢。IK と追加レイヤーの適用前。
        std::vector<std::pair<std::string, float>> clipWeights; ///< 割り込みの瞬間のクリップ名とブレンド重みの組。
        float ikWeight = 1.0f; ///< 割り込みで保存したポーズに対応する IK の影響度。
    } interruptedPose;
    float       previousEventTime = 0.0f; ///< Animation Event の区間評価に使う前フレーム時刻。
    std::string previousEventClipName; ///< 時刻の差分からイベントを探すために保持する前回のクリップ名。
    /// @}

    /// @name Root Motion 出力 (ランタイム専用)
    /// @{
    /// @note 適用先 GameObject のローカル空間での1フレーム移動量/回転量。
    math::Vector3    rootMotionDeltaPosition = math::Vector3::ZERO; ///< 適用先のローカル空間での 1 フレーム分のルート移動量 [m]。
    math::Quaternion rootMotionDeltaRotation = math::Quaternion::Identity(); ///< 1 フレームで抽出した、適用先のローカル空間での回転差分。
    /// @note deltaPosition をワールド空間へ変換した値と、それを dt で割った速度。Script 側で
    /// @note Time::deltaTime を掛け直すと Animator が実際に進めた時間とずれるため、速度制御へ
    /// @note そのまま渡せる形で公開する。
    math::Vector3    rootMotionWorldDelta    = math::Vector3::ZERO; ///< 1 フレームのルート移動量をワールド空間へ変換した変位 [m]。
    math::Vector3    rootMotionWorldVelocity = math::Vector3::ZERO; ///< ワールド空間へ変換したルート移動量を実際の更新時間で割った速度 [m/s]。
    float            rootMotionDeltaTime     = 0.0f; ///< ルート移動量と速度の換算に使ったアニメーション更新時間 [秒]。
    bool             rootMotionAppliedByEngine = false; ///< エンジンが Transform/RigidBody へ適用したフレームは true。ExtractOnly では false。
    std::vector<RootMotionClipSample> rootMotionSamples; ///< クリップごとの前フレームサンプル。BlendTree/遷移をまたいでも delta を連続させる。
    /// @note 当該フレームの Skeleton ルートノード名。AutoDetect のフォールバック解決に使う。トラック
    /// @note 解決は Skeleton を持たない BuildStateClips からも呼ばれるため、AnimatorSystem::Update が
    /// @note 毎フレーム先頭でここへ焼いておく。
    std::string skeletonRootNodeName; ///< 現在のスケルトンのルートノード名。トラックの自動解決に使う。
    /// @}

    std::vector<FiredAnimationEvent> firedEvents; ///< このアニメーション更新で発火したイベントの一覧。購読処理へ渡す。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Animator"; }

    /// @note states/parameters は vector のため SceneSerializer が直接変換する。
    FBZZ_ENGINE_API void Reflect(IReflector& r);

    /// @name スクリプト向け API
    /// @{

    /// @note AnimatorSystem が毎フレーム更新するため、Set* はフィールド書き換えのみで十分。

    /// @brief float パラメーターを設定する。
    /// @param[in] name パラメーター名。
    /// @param[in] v 設定する値。
    FBZZ_ENGINE_API void SetFloat(std::string_view name, float v);

    /// @brief int パラメーターを設定する。
    /// @param[in] name パラメーター名。
    /// @param[in] v 設定する値。
    FBZZ_ENGINE_API void SetInt(std::string_view name, int v);

    /// @brief bool パラメーターを設定する。
    /// @param[in] name パラメーター名。
    /// @param[in] v 設定する値。
    FBZZ_ENGINE_API void SetBool(std::string_view name, bool v);

    /// @brief Trigger は true にセットする。消費は AnimatorSystem::ConsumeTriggers() が行う。
    FBZZ_ENGINE_API void SetTrigger(std::string_view name);

    /// @brief float パラメーターを返す。
    /// @param[in] name パラメーター名。
    [[nodiscard]] FBZZ_ENGINE_API float GetFloat(std::string_view name) const;

    /// @brief int パラメーターを返す。
    /// @param[in] name パラメーター名。
    [[nodiscard]] FBZZ_ENGINE_API int GetInt(std::string_view name) const;

    /// @brief bool パラメーターを返す。
    /// @param[in] name パラメーター名。
    [[nodiscard]] FBZZ_ENGINE_API bool GetBool(std::string_view name) const;

    /// @brief 現在ステートの名前を確認する。ステートマシン未使用時は常に false。
    [[nodiscard]] bool IsInState(std::string_view stateName) const
    {
        return currentStateName == stateName;
    }

    /// @}

    /// @name レイヤー API
    /// @{

    /// @note 上半身/下半身の出し分けはレイヤー操作が入口になる。名前引きの重複実装を避けるためここに集約する。

    [[nodiscard]] AnimationLayer* FindLayer(std::string_view layerName)
    {
        for (auto& l : layers)
            if (l.name == layerName) {
                return &l;
            }
        return nullptr;
    }

    /// @brief 名前でレイヤーを探す。
    /// @param[in] layerName レイヤー名。
    /// @return 見つかったレイヤー。無ければ nullptr。
    [[nodiscard]] const AnimationLayer* FindLayer(std::string_view layerName) const
    {
        for (const auto& l : layers)
            if (l.name == layerName) {
                return &l;
            }
        return nullptr;
    }

    /// @brief レイヤーの重みを設定する。
    /// @param[in] layerName レイヤー名。
    /// @param[in] w 重み。
    FBZZ_ENGINE_API void SetLayerWeight(std::string_view layerName, float w);

    /// @brief レイヤーの重みを返す。
    /// @param[in] layerName レイヤー名。
    /// @return 重み (0..1)。レイヤーが無ければ 0。
    [[nodiscard]] float GetLayerWeight(std::string_view layerName) const
    {
        const AnimationLayer* l = FindLayer(layerName);
        return l ? l->weight : 0.0f;
    }

    /// @brief レイヤーの現在ステート名。
    [[nodiscard]] FBZZ_ENGINE_API std::string GetLayerState(std::string_view layerName) const;

    /// @brief レイヤーが指定のステートにいるかを返す。
    /// @param[in] layerName レイヤー名。
    /// @param[in] stateName ステート名。
    [[nodiscard]] bool IsLayerInState(std::string_view layerName, std::string_view stateName) const
    {
        return GetLayerState(layerName) == stateName;
    }

    /// @brief レイヤーのステートマシンを指定ステートへ即座に飛ばす (クロスフェードなし)。
    FBZZ_ENGINE_API void PlayLayerState(std::string_view layerName, std::string_view stateName);

    /// @}

    /// @name スロット操作
    /// @{

    /// @brief 指定レイヤーへワンショットのクリップを差し込む。既に再生中なら差し替える。
    /// @note 「上半身だけ攻撃を割り込ませて終わったら元に戻す」を1呼び出しで済ませるための API。
    /// @note weight は 0 から立ち上げない。差し替え時は現在の被せ量から続けるため保持する。
    /// @param[in] layerName 差し込み先のレイヤー名。
    /// @param[in] sourcePath クリップの参照パス。
    /// @param[in] clipName クリップ名。
    /// @param[in] options フェード・速度・ループの指定。
    FBZZ_ENGINE_API void PlaySlot(std::string_view layerName,
                                  std::string_view sourcePath,
                                  std::string_view clipName,
                                  const AnimationSlotPlayOptions& options = {});

    /// @brief Slot をフェードアウトさせる。
    /// @param[in] fadeOut 負値なら登録済みの値を使う。
    FBZZ_ENGINE_API void StopSlot(std::string_view layerName, float fadeOut = -1.0f);

    /// @brief スロット (単発再生用のレイヤー) が再生中かを返す。
    /// @param[in] layerName スロットのレイヤー名。
    [[nodiscard]] bool IsSlotPlaying(std::string_view layerName) const
    {
        const AnimationLayer* l = FindLayer(layerName);
        return l && l->slot.active && !l->slot.stopping;
    }

    /// @brief Slot の被せ量 0..1。フェードの進行を Script から見たいときに使う。
    [[nodiscard]] float GetSlotWeight(std::string_view layerName) const
    {
        const AnimationLayer* l = FindLayer(layerName);
        return l ? l->slot.weight : 0.0f;
    }

    /// @}

    /// @brief 現在ステート (遷移中はブレンド込み) の IK Weight を返す。
    /// @note Run/JumpUp などステートごとに IK 影響度が変わるため、クロスフェード中も滑らかに補間する。
    [[nodiscard]] float GetCurrentIKWeight() const
    {
        return currentIKWeight;
    }

    /// @brief 現在ステートの再生位置を 0..1 で返す。
    /// @return クリップ情報が取れない場合は 0。
    [[nodiscard]] FBZZ_ENGINE_API float GetNormalizedTime() const;

    /// @brief クロスフェード遷移先 (blendToState) の再生位置を 0..1 で返す。
    /// @return 遷移中でなければ 0。
    /// @note コンボのクロスフェード中は currentState が前段のままのため、次段の進行度確認に必要。
    [[nodiscard]] FBZZ_ENGINE_API float GetBlendToNormalizedTime() const;

    /// @brief クロスフェード遷移先のステート名を返す。
    [[nodiscard]] const std::string& GetBlendToState() const { return blendToState; }

private:
    /// @brief 指定ステート名・再生秒数から正規化時間 0..1 を求める。
    /// @note GetNormalizedTime/GetBlendToNormalizedTime が現ステート・遷移先それぞれに使う。
    [[nodiscard]] float NormalizedTimeForState(const std::string& stateName, float time) const;

    /// @brief ステートが再生するクリップを、再生側と同じ順 (参照パス+名前 → 名前一致 → 大文字小文字無視の部分一致 → index) で解決する。
    /// @param[in] st 解決するステート。
    /// @return 見つかったクリップ。無ければ nullptr。
    [[nodiscard]] const asset::AnimationClip* FindClipForState(const AnimationState& st) const;
};

}
