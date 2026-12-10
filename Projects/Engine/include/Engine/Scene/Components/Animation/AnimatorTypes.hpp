/// @file    AnimatorTypes.hpp
/// @brief   AnimatorComponent が使うステートマシン・レイヤー・ルートモーションの値型。
/// @author  Hasegawa Jin
/// @date    2026-12-06

#pragma once
#include <Engine/Asset/Animation/Clips/AnimationClip.hpp>
#include <Engine/Asset/Animation/Controllers/AnimatorControllerDefinition.hpp>
#include <Engine/Asset/AssetHandle.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::asset { struct Model; }

namespace fbzz::scene {

/// @brief ノード 1 つの親基準のローカル姿勢。
struct AnimatorNodeLocalPose {
    math::Vector3 translation = math::Vector3::ZERO; ///< 親ノードを基準にしたこのノードの平行移動 [m]。
    math::Quaternion rotation = math::Quaternion::Identity(); ///< 親ノードを基準にしたこのノードの回転。
    math::Vector3 scale = math::Vector3::ONE; ///< 親ノードから引き継ぐ伸縮に掛ける軸別のローカル倍率。
};

/// @brief AnimatorSystem が当該フレームに通過した Event。
/// @note VFXGraph など Script 以外の購読者も利用する。
struct FiredAnimationEvent {
    std::string name; ///< クリップのイベントキーで指定したイベント識別名。
    int intParam = 0; ///< クリップのイベントキーに保存された整数の追加引数。
    float floatParam = 0.0f; ///< クリップのイベントキーに保存された浮動小数の追加引数。
    float time = 0.0f; ///< 発火したイベントキーのクリップ内時刻 [秒]。
    std::uint64_t frame = 0; ///< イベントを発火したアニメーション更新のフレーム番号。
};

/// @name ステートマシン用データ型
/// @{





/// @brief Float パラメーター1本で複数モーションを補間する。
struct BlendTree1D {
    std::string                  paramName; ///< 1 次元の補間位置を決める Animator の float パラメーター名。
    /// @note パラメーターの急変を時間補間し、Idle/Walk/Run の姿勢が瞬時に切り替わるのを防ぐ。0 は
    /// @note 平滑化なし。値は目標へ約63%近づく時定数 [秒] として扱う。
    float                        dampTime = 0.0f; ///< パラメーター入力の時間平滑化に使う時定数 [秒]。0 は平滑化なし。
    bool                         syncNormalizedTime = false; ///< 全 Motion を同じ正規化位相で評価し、Weight が再上昇した Clip の位相ジャンプを防ぐ
    std::vector<BlendTreeMotion> motions; ///< 補間のしきい値ごとに設定したクリップの候補。

    /// @name ランタイム専用 (Controller/Scene には保存しない)
    /// @{
    float                        dampedValue = 0.0f; ///< 時間平滑化を適用した 1D パラメーターの現在値。
    bool                         dampedValueInitialized = false; ///< 1D の平滑化に使う前回値を初期化済みかどうか。
    float                        normalizedPhase = 0.0f; ///< 位相同期が有効なときに全クリップへ渡す共通の正規化再生位置。
    bool                         normalizedPhaseInitialized = false; ///< 1D の共通位相を現在の再生状態に初期化したかどうか。
    /// @}
};


/// @brief Float パラメーター2本で複数モーションを2D補間する。
struct BlendTree2D {
    std::string                  paramX; ///< XY 平面で X の補間位置を決める Animator の float パラメーター名。
    std::string                  paramY; ///< XY 平面で Y の補間位置を決める Animator の float パラメーター名。
    BlendTree2DType              type = BlendTree2DType::SimpleDirectional; ///< 二次元の座標からクリップの重みを求めるブレンド方式。
    /// @note パラメーターの急変を時間補間する (1D と同じ意味・時定数)。生値のままだと入力を離した
    /// @note 瞬間に不連続へ飛び、前進から後退への切り返し1フレームで前後クリップが入れ替わり脚が跳ねる。
    float                        dampTime = 0.0f; ///< パラメーターの XY 入力を時間平滑化する時定数 [秒]。0 は平滑化なし。
    /// @note 全 Motion を同じ正規化位相で評価し、Weight が再上昇した Clip の位相ジャンプを防ぐ。歩きと
    /// @note 走りなど長さの違う輪を重ねるとブレンド中に位相がずれて足が滑るため、方向だけでなく速さの
    /// @note 輪を足す構成では必須になる。
    bool                         syncNormalizedTime = false; ///< 全モーションを共通の正規化位相で評価するかどうか。
    std::vector<BlendTreeMotion> motions; ///< 二次元補間の座標ごとに設定したクリップの候補。

    /// @name ランタイム専用 (Controller/Scene には保存しない)
    /// @{
    float                        dampedX = 0.0f; ///< 時間平滑化を適用した X パラメーターの現在値。
    float                        dampedY = 0.0f; ///< 時間平滑化を適用した Y パラメーターの現在値。
    bool                         dampedValueInitialized = false; ///< 2D の平滑化に使う前回の XY 値を初期化済みかどうか。
    float                        normalizedPhase = 0.0f; ///< 位相同期が有効なときに全クリップへ渡す共通の正規化再生位置。
    bool                         normalizedPhaseInitialized = false; ///< 2D の共通位相を現在の再生状態に初期化したかどうか。
    /// @}
};


/// @brief ステートマシンの1状態。アニメーションクリップと遷移リストを持つ。
/// @note clipName が animator.clips 内の名前と一致しない場合は clipIndex で直接指定する。
/// @note       clipIndex = -1 のときは clipName のみで探す。
struct AnimationState {
    std::string                      name; ///< 遷移元や遷移先からこの状態を識別する名前。
    AnimationStateMode               mode = AnimationStateMode::Clip; ///< 単一クリップまたはブレンドツリーのどれで姿勢を評価するか。
    std::string                      sourcePath; ///< Clip State が直接参照するアニメーションソース。BlendTree は Motion ごとに保持する
    std::string                      clipName; ///< 単一クリップモードで参照するクリップ名。
    int                              clipIndex = -1; ///< クリップ名で見つからない場合の Animator クリップ添字。-1 は名前指定だけを使う。
    float                            speed    = 1.0f; ///< このステートで経過時間に掛ける再生速度倍率。
    bool                             loop     = true; ///< ステートのモーションを末尾から先頭へ戻して再生するかどうか。
    /// @note このステートでの IK ブレンド量。0=FK のみ、1=フル IK。ステートごとに影響度を制御し、
    /// @note Run や JumpUp で地面スナップを段階的に抑える。
    float                            ikWeight = 1.0f; ///< このステートで解いた IK を混ぜる割合。0 は FK のみ、1 は全適用。
    std::vector<AnimationTransition> transitions; ///< このステートを起点として評価する遷移候補。
    BlendTree1D                      blendTree1D; ///< 1D ブレンドツリーで姿勢を求める場合の設定と実行時状態。
    BlendTree2D                      blendTree2D; ///< 2D ブレンドツリーで姿勢を求める場合の設定と実行時状態。
};








/// @brief .mask アセットへの参照と、そのロード済みキャッシュ。
/// @note Base Layer と各 AnimationLayer が同じ形を共有する。別フィールドで二重に持つと
/// @note       ロード処理・差し替え処理も二重化するため、この構造体へ集約する。
struct AnimationMaskRef {
    std::string path; ///< .mask アセットのパス。空ならマスクなし (全ボーンに効く)

    /// @name ランタイム専用 (Controller/Scene には保存しない)
    /// @{
    std::string            loadedPath; ///< このキャッシュの状態を最後に更新したアセット参照パス。
    bool                   loaded = false; ///< 現在のパスに対応するマスクをロード済みかどうか。
    /// @note loadedPath のロードが失敗した。再試行とログの抑止に使う。loaded だけでは失敗のたびに
    /// @note 毎フレーム TOML を開き直し、警告も毎フレーム出てしまう。
    bool                   failed = false; ///< loadedPath の読み込みに失敗し、同じ参照の再試行を抑えるかどうか。
    asset::AvatarMaskAsset asset; ///< パスから読み込んだ適用対象ボーンと重みの値。
    /// @}

    /// @brief path を書き換えたあと、次フレームに読み直させる。
    void Invalidate()
    {
        loaded = false;
        failed = false;
        loadedPath.clear();
    }
};

/// @brief ステートマシンのランタイム状態。Base Layer と追加 Layer が同じ形を共有する。
/// @note AnimatorComponent 直下のフィールドは既存 Script/Editor/MCP の参照を壊さないため
/// @note       Base Layer 用として残し、追加レイヤーはこの構造体を各自1つ持つ。
struct AnimatorStateMachineRuntime {
    std::string currentStateName; ///< 現在の再生元ステートの名前。
    float       stateTime     = 0.0f; ///< 現在の再生元ステート内で進んだ時間 [秒]。
    std::string blendToState; ///< クロスフェード先のステート名。空なら遷移中ではない。
    float       blendToTime   = 0.0f; ///< クロスフェード先ステート内で進んだ時間 [秒]。
    float       blendWeight   = 0.0f; ///< クロスフェード先を合成する割合。0 は再生元、1 は遷移先。
    float       blendDuration = 0.25f; ///< 現在のクロスフェードの所要時間 [秒]。
};


/// @brief スロット再生 (PlaySlot) のオプション。引数の数を抑えるため、再生のしかたをまとめる。
struct AnimationSlotPlayOptions {
    float fadeIn  = 0.15f; ///< フェードインの秒数 [s]。負なら 0 に丸める。
    float fadeOut = 0.15f; ///< フェードアウトの秒数 [s]。負なら 0 に丸める。
    float speed   = 1.0f; ///< 再生速度の倍率。
    bool  loop    = false; ///< true ならクリップをループ再生する。
};

/// @brief レイヤーへ一時的に差し込むワンショット再生 (ステートマシンの外から差し込むスロット再生)。
/// @note ステートマシンに専用ステートと復帰遷移を足さずに、スクリプトから1行で
/// @note       差し込み・復帰を済ませるための機構。
struct AnimationSlotPlayback {
    std::string sourcePath; ///< スロットに差し込むアニメーションの参照パス。
    std::string clipName; ///< 参照ソース内のスロット再生対象のクリップ名。
    float speed           = 1.0f; ///< スロットのクリップ内時刻の進行倍率。
    bool  loop            = false; ///< スロットのクリップを末尾から先頭へ戻して再生するかどうか。
    float fadeInDuration  = 0.15f; ///< スロットを通常のレイヤー出力に混ぜ始めるときのフェード時間 [秒]。
    float fadeOutDuration = 0.15f; ///< スロットから通常のレイヤー出力へ戻すときのフェード時間 [秒]。

    /// @name ランタイム専用 (Controller/Scene には保存しない)
    /// @{
    bool  active   = false; ///< 現在スロットのモーションをレイヤー出力へ混ぜているかどうか。
    bool  stopping = false; ///< フェードアウト中
    float time     = 0.0f; ///< クリップ内の再生秒数
    float weight   = 0.0f; ///< 0..1。ステートマシン出力に対するこの Slot の被せ量
    bool  driven   = false; ///< SequenceSystem が時刻を握っている間 true。AnimatorSystem は自前で time を進めない
    /// @}
};

/// @brief ベースレイヤーの上に重ねる追加レイヤー。名前・重み・合成方式を持つ。
struct AnimationLayer {
    std::string name = "Layer"; ///< スロットやステート制御 API がこの追加レイヤーを特定する名前。
    float weight = 1.0f; ///< 既に合成したレイヤーへこのレイヤーを重ねる割合。
    AnimationLayerMode mode = AnimationLayerMode::Override; ///< 姿勢を置き換えるか、基準姿勢からの差分を加算するか。
    bool enabled = true; ///< この追加レイヤーを姿勢評価と合成の対象にするかどうか。

    AnimationMaskRef mask; ///< マスク: .mask アセットへの参照。空でなければこちらを優先する。

    AdditiveReferencePose additiveReference; ///< 加算レイヤーの基準ポーズ設定。

    /// @name レイヤー独自ステートマシン
    /// @{
    std::string defaultStateName; ///< この追加レイヤーを評価し始めるときの初期ステート名。
    std::vector<AnimationState> states; ///< この追加レイヤーが独自に評価するステートの一覧。
    std::vector<AnimationTransition> anyStateTransitions; ///< このレイヤーの現在ステートを問わず評価する割り込み遷移。
    /// @}

    std::vector<RetargetBoneMapping> retargetMappings; ///< このレイヤーのモーションのボーンを対象リグへ対応付ける設定。

    AnimationSlotPlayback slot; ///< ワンショット再生スロット。

    /// @note ランタイム専用。Controller/Scene には保存しない。
    AnimatorStateMachineRuntime runtime; ///< states を使うときのステートマシン状態
};

/// @}

/// @name ルートモーション
/// @{

/// @note 単一の適用可否フラグでは「抽出のみ」「RigidBody 速度として消費」「ポーズへ残したまま
/// @note       抽出停止」を表現できないため、適用先 (Mode) / 解決方法 (Source) / 軸マスクを直交分解する。

/// @brief 抽出したルートモーションを誰が消費するか。
enum class RootMotionMode : int {
    None             = 0, ///< @note 抽出しない。poseMode に従いクリップのルート移動を残す/除去する
    ApplyToTransform = 1, ///< @note エンジンが適用先 Transform を直接動かす (従来の applyRootMotion = true)
    ExtractOnly      = 2, ///< @note Transform には触れず delta 公開と OnAnimatorMove 発火のみ行う。適用は Script/CharacterController の責任
    ApplyToRigidBody = 3, ///< @note 適用先 RigidBody の水平速度へ反映する。Transform 直書きは押し戻しのないテレポートになり壁を抜けるため、落下と衝突解決は物理側に任せる
};

/// @brief ルートモーショントラックをどう特定するか。
enum class RootMotionSource : int {
    ClipDefined = 0, ///< @note .anim が指定したトラックのみを使う (既定・従来動作)
    AutoDetect  = 1, ///< @note 候補名→スケルトンのルートノード名の順に自動解決する。旧 .anim (rootmotion 完全一致のみ) でも再インポートなしで Hips/Armature 等から抽出できる
    NodeName    = 2, ///< @note rootMotionNodeName で明示指定する
};

/// @brief クリップ側の軸フラグを Animator から上書きするための三値。
enum class RootMotionAxisOverride : int {
    UseClip  = 0, ///< @note .anim に焼かれた値を使う
    Disabled = 1, ///< @note この軸は抽出しない
    Enabled  = 2, ///< @note この軸を抽出する
};

/// @brief mode == None のときにポーズのルート移動をどう扱うか。
enum class RootMotionPoseMode : int {
    Strip = 0, ///< @note ルート移動をポーズから除去する (その場再生)
    Keep  = 1, ///< @note クリップのまま残す。旧実装は抽出オフで除去だけが残り前進成分が消滅したため、DCC そのままの見た目を選べるようにする
};

/// @brief ルートモーションの抽出と適用の設定。
struct RootMotionSettings {
    RootMotionMode         mode        = RootMotionMode::ApplyToTransform; ///< ルートモーションを抽出するか、抽出した値をどこへ適用するか。
    RootMotionSource       source      = RootMotionSource::ClipDefined; ///< ルートモーションとして評価するトラックの解決方式。
    RootMotionPoseMode     poseMode    = RootMotionPoseMode::Strip; ///< 抽出しない場合に、ポーズのルート移動を残すか除去するか。
    std::string            nodeName; ///< source == NodeName のときに参照するトラック名。正規化一致で解決する
    /// @note 適用先 GameObject への相対パス。空なら Animator 自身。".." を先頭に並べると親を遡れる
    /// @note (例: Animator が子メッシュ、RigidBody が親のとき "..")。
    std::string            targetPath; ///< ルートモーションを適用するエンティティへの相対パス。空なら Animator 自身。
    RootMotionAxisOverride applyXZ       = RootMotionAxisOverride::UseClip; ///< XZ 平面の移動を抽出するかについて、クリップの設定を上書きする。
    RootMotionAxisOverride applyY        = RootMotionAxisOverride::UseClip; ///< Y 方向の移動を抽出するかについて、クリップの設定を上書きする。
    RootMotionAxisOverride applyRotation = RootMotionAxisOverride::UseClip; ///< 回転を抽出するかについて、クリップの設定を上書きする。
    float                  positionScale = 1.0f; ///< 抽出した移動量へ掛ける倍率。アニメの歩幅とゲームの移動速度を合わせる
    float                  rotationScale = 1.0f; ///< 抽出した回転量へ掛ける倍率

    /// @brief 抽出そのものを行うか。
    /// @note None 以外なら常に抽出し、ポーズからのルート成分除去は強制になる (残すと Transform
    /// @note       とポーズで二重に進む)。軸ごとの確定は AnimatorSystem::ResolveRootMotion が行う。
    bool Extracts() const { return mode != RootMotionMode::None; }
};

/// @brief AnimatorSystem がクリップごとに保持する前フレームのサンプル。
/// @note 支配クリップ1本の前後差分では BlendTree 切替や遷移のたびに移動が飛んだため、
/// @note       クリップ単位で前回サンプル位置を持ち、delta を連続させる。
struct RootMotionClipSample {
    const asset::AnimationClip* clip = nullptr; ///< 同一性キー。LoadClips でクリップ配列を作り直すとキャッシュごと破棄する
    double           ticks    = 0.0; ///< 前回サンプルした tick
    math::Vector3    position = math::Vector3::ZERO; ///< 前回サンプルしたルートモーショントラックの位置 [m]。
    math::Quaternion rotation = math::Quaternion::Identity(); ///< 前回サンプルしたルートモーショントラックの姿勢。
    std::uint64_t    frame    = 0; ///< 前回サンプルしたフレーム番号
};

/// @}

/// @note 不変キーは AssetManager が所有し、リロードやアンロード後は世代付きハンドルを解決し直す。
struct AnimatorClipReference {
    asset::AssetHandle<asset::AnimationClip> clip; ///< 独立したアニメーションクリップを解決する世代付きアセットハンドル。
    asset::AssetHandle<asset::Model> model; ///< モデル内のクリップを使う場合に所有モデルを解決する世代付きアセットハンドル。
    std::uint32_t modelClipIndex = 0; ///< model が指すモデル内のアニメーションクリップの添字。
};

}
