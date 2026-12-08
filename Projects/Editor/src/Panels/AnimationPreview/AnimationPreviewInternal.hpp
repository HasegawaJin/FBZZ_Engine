/// @file    AnimationPreviewInternal.hpp
/// @brief   Animation Preview の翻訳単位間で共有する内部状態と補助関数。
/// @author  Hasegawa Jin
/// @date    2026-09-16

/// @note プレビューは «対象解決 → GPU 描画 → UI» の 3 段がそれぞれ数百行あり、1 ファイルに畳むと編集のたび全体を読む羽目になる。
/// @note 一方 3 段は同じ再生状態 (時刻・カメラ・トグル) を見るため、状態を跨がせる口が要る。
/// @note Editor/Panels/ 側の公開ヘッダーには出さず、この src 配下だけで閉じる。
#pragma once
#include <Editor/Panels/Animation/AnimationPreview.hpp>
#include <Editor/Animation/AnimationTrackTable.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Engine/Asset/AssetHandle.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Editor/EditorContext.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <imgui.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::editor::animpreview {

/// @note マテリアル未設定時に使うプレビュー用定数バッファ。
/// @note Animation Preview は MaterialPreview.cpp の GPU 状態を共有せず、単体で既定材質を描画する。
struct PreviewMaterialCB {
    math::Vector4 albedo{ 0.72f, 0.72f, 0.75f, 1.0f };
    uint32_t textureMask = 0; ///< テクスチャ有無のビットマスク。
    float _pad[3] = {}; ///< 16 バイト境界合わせの詰め物。
};

struct LocalPose {
    math::Vector3 translation = math::Vector3::ZERO; ///< 親ボーン空間での平行移動。
    math::Quaternion rotation = math::Quaternion::Identity(); ///< 親ボーン空間での回転。
    math::Vector3 scale = math::Vector3::ONE; ///< 親ボーン空間でのスケール。
};

struct PreviewTarget {
    enum class Mode { None, Clip, Transition };
    Mode mode = Mode::None; ///< プレビュー対象の種別。
    std::string modelPath;      ///< メッシュとスケルトンの供給元 (.fbx / .asset / .fzasset)
    std::string clipName;       ///< 空 = モデル先頭クリップ
    std::string animAssetPath;  ///< .anim 直接プレビュー時のみ。clipName より優先される
    std::string toClipName;     ///< Transition の遷移先クリップ
    std::string toSourcePath;   ///< 遷移先クリップの供給元 (from と異なる source を許容)
    std::string toAnimAssetPath; ///< 遷移先が外部 .anim の場合の直接参照
    float blendSeconds = 0.25f; ///< Transition の遷移時間 [秒]。
    float transitionStartSeconds = 0.0f; ///< Transition の開始時刻 [秒]。
    std::string label; ///< UI に表示する対象名。

    /// @note 再生時刻をリセットすべき対象変化かどうかの同一性 (パラメーター編集では維持する)
    bool SameIdentity(const PreviewTarget& other) const
    {
        return mode == other.mode && modelPath == other.modelPath &&
               clipName == other.clipName && animAssetPath == other.animAssetPath &&
               toClipName == other.toClipName && toSourcePath == other.toSourcePath &&
               toAnimAssetPath == other.toAnimAssetPath;
    }
};

/// @note Manual = プレビュー画面へ直接ドロップされた対象。選択に追従せず、次の選択操作まで維持する。
/// @note GameObject = Animator を持つシーン上のオブジェクト選択由来。
enum class TargetOrigin { None, Graph, Asset, GameObject, Manual };

struct PreviewGpu {
    renderer::ResourceHandle<renderer::ShaderTag>         skinnedShader; ///< スキンメッシュ用シェーダー。
    renderer::ResourceHandle<renderer::ShaderTag>         surfaceShader; ///< 非スキンメッシュ用シェーダー。
    renderer::ResourceHandle<renderer::PipelineStateTag>  pso; ///< ソリッド描画の PSO。
    /// @note ワイヤーフレーム表示用。スキニング結果のシルエットとエッジ流れを同時に見るため。
    renderer::ResourceHandle<renderer::PipelineStateTag>  wireframePso; ///< ワイヤーフレーム描画の PSO。
    renderer::ResourceHandle<renderer::ConstantBufferTag> frameCB; ///< フレーム共通の定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> objectCB; ///< オブジェクト単位の定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> materialCB; ///< マテリアルの定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> lightCB; ///< ライトの定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> shadowCB; ///< シャドウの定数バッファ。
    /// @note Spot / Point シャドウ (b12) の無効化用。中身は 0 のまま使う。
    /// @note 定数バッファの束縛はドローをまたいで残るが SRV は毎回クリアされるので、
    /// @note シーン描画の b12 が残るとアトラス未束縛のまま「完全な影」を引いて黒くなる。
    renderer::ResourceHandle<renderer::ConstantBufferTag> punctualShadowCB; ///< Spot / Point シャドウ (b12) の無効化用定数バッファ。
    /// @note ライト供給モード (b9) の無効化用。中身は 0 = FBZZ_LIGHT_MODE_LEGACY のまま使う。
    /// @note シーン描画は Forward でも LINEAR (統合配列) を使うため b9 の束縛は残るが、ライト配列 (t29) は毎回クリアされる。0 のまま渡すとレガシー経路 (b3) へ倒れて安全に無効化される。
    renderer::ResourceHandle<renderer::ConstantBufferTag> clusterCB; ///< ライト供給モード (b9) の無効化用定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> skinningCB; ///< ボーン行列の定数バッファ。
    renderer::ResourceHandle<renderer::RenderTargetTag>   renderTarget; ///< プレビュー描画先のレンダーターゲット。
};

/// @note 床グリッド / 接地リング用の線分描画リソース。
/// @note 頂点カラーだけの Unlit 経路でライト・スキニング・マテリアルは不要。同じ PreviewGpu へ混ぜると «この CB はどちらのドローのものか» が読めなくなるため分離する。
/// @note ResourceManager ごとに 1 つの持ち主 (LineGpu で得る)。Reset ではハンドルとプールを返して空に戻し、次の描画で作り直す。
struct PreviewLineGpu final : renderer::IGpuResourceOwner {
    renderer::ResourceHandle<renderer::ShaderTag>         shader; ///< 線分描画のシェーダー。
    renderer::ResourceHandle<renderer::ConstantBufferTag> cameraCB; ///< 線分描画のカメラ定数バッファ。
    renderer::ResourceHandle<renderer::PipelineStateTag>  pso; ///< 線分描画のパイプライン状態。
    renderer::DynamicVertexBufferPool                     pool{ 256 }; ///< 線分の頂点バッファの貸出元。

    void CreateResources(renderer::ResourceManager&) override {}

    void ReleaseResources(renderer::ResourceManager& resources) override
    {
        pool.ReleaseAll(resources);
        resources.Release(cameraCB);
        resources.Release(pso);
        shader   = {};
        cameraCB = {};
        pso      = {};
    }
};

/// @brief 線分描画リソースの持ち主を返す。無ければ ResourceManager が作って登録する。
/// @param[in,out] resources 持ち主の登録先。
[[nodiscard]] inline PreviewLineGpu& LineGpu(renderer::ResourceManager& resources)
{
    return resources.Lifetime().AcquireOwnedSystem<PreviewLineGpu>();
}

/// @note DebugDraw.hlsl の頂点入力と同じ並び。
struct PreviewLineVertex {
    math::Vector3 position; ///< 頂点位置。
    math::Vector4 color; ///< 頂点色。
};

struct PreviewSkinningCB {
    math::Matrix4 boneMatrices[asset::MAX_SKINNING_BONES]; ///< スキニング用ボーン行列。添字はボーン index。
};

/// @note 見た目まわりの設定。再生対象が変わっても保たれ、EditorSettings へ往復する。
struct PreviewViewSettings {
    bool  showGrid       = true;  ///< 床グリッド
    bool  showGroundRing = true;  ///< 接地リング + ルート垂線 (足の高さを読む)
    bool  wireframe      = false; ///< true でワイヤーフレーム表示。
    bool  showAxisGizmo  = true;  ///< 右下の XYZ トライアド
    int   background     = 0;     ///< kPreviewBackgrounds の添字
    float fovY           = 40.0f; ///< 垂直視野角 [度]。
    float lightYaw       = 0.0f;  ///< キーライトの水平回転オフセット (rad)
};

/// @note ルートモーション解析の結果。クリップが変わったときだけ組み直す。
/// @note 軌跡のポリラインは «どう動いたか» までしか見せない。ロコモーションに要るのは «1 ループで何 m 進み平均何 m/s か» (Blend Tree の閾値) と «ループ端で飛ぶか»・«接地中に足が滑るか» の判定。
struct RootMotionAnalysis {
    bool  valid = false; ///< 解析結果が有効なら true。
    int   rootNode = -1;       ///< 解析に使った代表ボーン (根元から最初の変形ボーン = 通常 Hips)
    float duration = 0.0f; ///< クリップ長 [秒]。
    float bodyHeight = 1.0f;   ///< 全ボーンの Y 範囲。しきい値を «身長比» で決めるため

    /// @note 移動量
    float pathLength = 0.0f;   ///< 水平の経路長 (曲がりも含む実移動)
    float netDistance = 0.0f;  ///< 始点 → 終点の直線距離 (水平)
    math::Vector3 netDelta = math::Vector3::ZERO; ///< 始点から終点への移動ベクトル。
    float netTurnDegrees = 0.0f; ///< ルートの向きが 1 ループで回る角度
    float averageSpeed = 0.0f; ///< 平均水平速度 [m/s]。
    float maxSpeed = 0.0f; ///< 最大水平速度 [m/s]。
    float verticalRange = 0.0f;  ///< 上下動の振れ幅 (bob)
    bool  inPlace = false;       ///< ルートがほぼ動かない = その場再生用クリップ

    std::vector<float> speedSamples;    ///< 水平速度 (m/s)
    std::vector<float> verticalSamples; ///< 垂直速度 (符号付き)

    /// @note ループ整合。ルートボーンは «進む・回る» のが正しいので、この 2 つからは除く。
    float loopPositionGap = 0.0f;  ///< 全ボーンのローカル位置差の RMS
    float loopRotationGap = 0.0f;  ///< 最大の回転差 (degrees)
    std::string loopWorstBone; ///< ループ端のずれが最大のボーン名。
    float loopSpeedGap = 0.0f;     ///< 先頭と末尾の速度差 (m/s)

    /// @note 接地と足滑り
    int   footNodes[2] = { -1, -1 }; ///< 左右の足ノード index。見つからなければ -1。
    std::string footNames[2]; ///< 左右の足ボーン名。
    float plantedSlide = 0.0f;      ///< 接地判定中に足が水平移動した合計距離
    float plantedSeconds = 0.0f;    ///< 接地判定だったサンプル時間の合計 (両足ぶん)
    float requiredRootSpeed = 0.0f; ///< 滑りを打ち消すのに要るルート速度
};

struct PreviewState {
    PreviewTarget target; ///< 現在のプレビュー対象。
    TargetOrigin origin = TargetOrigin::None; ///< 対象の指定元。

    /// @note ユーザーが明示的に指定したジオメトリ (プレビューへ D&D / 選択したモデル)。
    /// @note FBZZ は「1 クリップ = 1 FBX」規約のため .anim の隣にスキンメッシュを持つモデルが無い。Unity の .anim プレビューと同じく、一度指定したジオメトリはセッション中覚えておき以降すべてのクリップに使い回す。
    std::string attachedModelPath; ///< 明示指定されたジオメトリのパス。未指定なら空。

    /// @note Animator 付き GameObject の選択変化検出用
    scene::EntityID lastSelectedEntity = scene::EntityID::INVALID; ///< 前フレームで選択していた Animator 付きエンティティ。

    /// @note 直前フレームの選択スナップショット。「後から変わった方」をプレビュー対象にする。
    EditorContext::AnimationGraphSelection::Type lastGraphType =
        EditorContext::AnimationGraphSelection::Type::None; ///< 前フレームのグラフ選択種別。
    int lastGraphState = -1; ///< 前フレームのグラフ選択ステート index。
    int lastGraphTransition = -1; ///< 前フレームのグラフ選択遷移 index。
    std::string lastGraphAssetPath; ///< 前フレームのグラフ編集アセットパス。
    std::string lastGraphLayerName; ///< 前フレームのグラフ選択レイヤー名。
    scene::EntityID lastGraphEntity = scene::EntityID::INVALID; ///< 前フレームのグラフ編集エンティティ。
    std::string lastSelectedAssetPath; ///< 前フレームで選択していたアセットパス。

    /// @note 再生
    float time = 0.0f; ///< 再生時刻 [秒]。
    bool  playing = true; ///< 再生中なら true。
    bool  loop = true; ///< ループ再生するなら true。
    float speed = 1.0f; ///< 再生速度の倍率。1 で等速。
    float timelineLength = 1.0f; ///< タイムライン全長 [秒]。
    float currentBlendWeight = 0.0f; ///< Transition の現在ブレンド率 (UI 表示用)
    /// @note タイムラインをドラッグ中か。再生ヘッドのつまみを太くするためだけに持つ。
    bool  scrubbing = false; ///< タイムラインをドラッグ中なら true。

    /// @note カメラ (対象が変わっても維持し、Unity と同じく視点を保つ)
    float yaw = 2.55f; ///< カメラの水平回転 [rad]。
    float pitch = 0.30f; ///< カメラの仰角 [rad]。
    float distance = -1.0f; ///< <0 = 未フレーミング (バウンディングから自動決定)
    math::Vector3 focus = math::Vector3::ZERO; ///< カメラが注視するワールド座標。
    bool needsFraming = true; ///< true なら次フレームでモデル全体が収まる距離へ合わせる。
    /// @note 次フレームでこの位置へ寄る (ボーンフォーカス)。未指定なら bounds 中心。
    bool  hasPendingFocus = false; ///< pendingFocus と pendingDistance が有効なら true。
    math::Vector3 pendingFocus = math::Vector3::ZERO; ///< 次フレームで寄る注視点のワールド座標。
    float pendingDistance = 0.0f; ///< 次フレームで寄るカメラ距離。

    PreviewViewSettings view; ///< 表示設定。

    /// @note 1 フレーム 1 回だけ時間更新 + 描画するためのガード
    int lastAdvanceFrame = -1; ///< 最後に時間を進めたアプリケーションフレーム番号。
    int lastRenderFrame = -1; ///< 最後に描画したアプリケーションフレーム番号。
    std::string lastRenderIdentity; ///< 最後に描画した対象の識別文字列。
    bool lastRenderOk = false; ///< 最後の描画が成功したなら true。

    bool showMesh = true;       ///< Off でスケルトンのみ表示
    bool showBones = false;     ///< ボーンオーバーレイ
    bool showBoneNames = false; ///< ボーン名ラベル
    bool showTrail = false;     ///< 代表ボーンの移動軌跡 (ルートモーション確認)
    bool showGhost = false;     ///< オニオンスキン (前後フレームの残像スケルトン)
    bool showInfo = false;      ///< 時刻 / フレーム / トラック情報オーバーレイ
    bool showCurves = false;    ///< 選択ボーンの位置/回転カーブミニグラフ
    bool showRootMotion = false; ///< 移動量 / 速度グラフ / ループ整合 / 足滑り
    int  selectedBoneNode = -1; ///< クリックで選択中のスケルトンノード index

    int labelMode = 1; ///< ボーン名の表示範囲。0 は選択・ホバー中のみ、1 はアニメーション対象、2 は全ボーン。
    /// @note オニオンスキンの前後フレームオフセット (秒)。0 = タイムライン長依存の自動。
    float ghostOffsetSeconds = 0.0f; ///< 残像の前後オフセット [秒]。

    /// @note RenderPreviewFrame が毎フレーム更新するオーバーレイ用データ
    std::vector<math::Vector3> jointPositions;      ///< 現在ポーズの各ノード位置 (ワールド)
    std::vector<math::Vector3> ghostPrevPositions;  ///< オニオンスキン (過去側)
    std::vector<math::Vector3> ghostNextPositions;  ///< オニオンスキン (未来側)
    /// @note 剛体メッシュの描画姿勢をヒットテストでも再利用する。
    /// @note 描画だけをアニメーション後の位置へ移すと、クリック判定がバインド姿勢に残り、Hierarchy と Preview の連動が部位によって外れる。
    std::vector<math::Matrix4> meshPreviewWorlds; ///< メッシュごとの描画ワールド行列。
    math::Matrix4 debugViewProjection = math::Matrix4::Identity(); ///< オーバーレイ描画に使うビュー射影行列。
    bool debugPoseValid = false; ///< オーバーレイ用のポーズ情報が有効なら true。
    /// @note 接地リングと垂線の基準面 (モデル最下端の Y)。オーバーレイの高さ表示にも使う。
    float groundY = 0.0f; ///< 接地基準面のワールド Y。
    float boundsRadius = 1.0f; ///< モデル境界の外接球半径。
    float footprintRadius = 1.0f; ///< 水平方向の広がり。接地リング半径。

    /// @note クリップが変わったときだけ再計算するキャッシュ
    AnimationTrackTable tracksA; ///< 主クリップのトラック表。
    AnimationTrackTable tracksB; ///< 遷移先クリップのトラック表。
    std::string debugCacheIdentity; ///< トラック表と軌跡を作った対象の識別文字列。
    std::vector<uint8_t> nodeHasTrack; ///< クリップが実際に動かすノードか (トラック有無)
    std::vector<math::Vector3> trailPoints; ///< 代表ボーンの軌跡点列。
    /// @note 軌跡・接地リングの基準にしている代表ボーン (通常 Hips)。
    int trailNodeIndex = -1; ///< 軌跡の代表ボーンのノード index。なければ -1。
    int animatedNodeCount = 0; ///< アニメーション対象ノード数。
    int boneNodeCount = 0; ///< スケルトンのボーンノード数。

    /// @note 選択中ボーンのライブ情報 (RenderPreviewFrame がサンプル)
    LocalPose selectedBonePose; ///< 選択ボーンのローカルポーズ。
    bool selectedBoneValid = false; ///< selectedBonePose が有効なら true。
    int selectedBoneKeyCounts[3] = { 0, 0, 0 }; ///< P / R / S キー数

    /// @note 選択ボーンのカーブグラフ用キャッシュ。ボーンかクリップが変わったときだけ再サンプルする。
    /// @note 毎フレーム全キーを再サンプルするとカーブ描画のためだけに CPU を無駄遣いする。
    /// @note ルートモーション解析。全ノードを全長サンプルするため、クリップ単位でキャッシュする。
    std::string rootMotionCacheKey; ///< rootMotion を作った対象の識別キー。
    RootMotionAnalysis rootMotion; ///< ルートモーション解析結果のキャッシュ。

    std::string curveCacheKey;          ///< "modelPath|clipName|nodeIndex" で識別
    std::vector<float> curvePosX, curvePosY, curvePosZ;   ///< 正規化前の生値
    std::vector<float> curveRotX, curveRotY, curveRotZ;   ///< オイラー角 (degrees)
    float curvePosMin = 0.0f, curvePosMax = 0.0f; ///< 位置カーブの最小値。
    float curveRotMin = 0.0f, curveRotMax = 0.0f; ///< 回転カーブの最小値。
};

/// @note インポーターが書き出した .mat から組んだ描画用マテリアル。添字は model->meshes と同じ。
/// @note `Load<Model>` が返す materials は既定値の空 Material でシェーダーを持たず、それだけではプレビューが常にグレーになる。AssetBrowser のサムネイルやシーン配置と同じ .mat を引いて描く。
struct PreviewMaterialSlot {
    std::string materialPath; ///< スロットのマテリアルアセットパス。
    /// @note 型を fbzz:: から完全修飾するのは、同じクラス内で `asset` が
    /// @note メンバー名と名前空間名の 2 通りに読めてしまうのを避けるため。
    fbzz::asset::AssetHandle<fbzz::asset::MaterialAsset> asset; ///< 読み込んだマテリアルアセット。
    uint64_t revision = 0; ///< 組み立て時のアセット版数。変化したら作り直す。
    bool built = false; ///< material を組み立て済みなら true。
    std::unique_ptr<renderer::Material> material; ///< 描画用に組んだマテリアル。
};

struct PreviewMaterialCache {
    std::string modelPath; ///< キャッシュ元のモデルパス。
    std::vector<PreviewMaterialSlot> slots; ///< メッシュ添字ごとのマテリアルスロット。
};

/// @note Avatar Mask Preview は通常の Animation Preview と同じ GPU / カメラを使うが、
/// @note メッシュをマスクウェイト色で描くための対象だけを別状態で保持する。
struct MaskPreviewState {
    bool active = false; ///< Mask Preview が有効なら true。
    bool loaded = false; ///< mask とモデルの読み込みが済んでいれば true。
    std::string modelPath; ///< 表示するモデルのパス。
    std::string maskPath; ///< 表示する .mask のパス。
    std::string selectedNodePath; ///< 選択中ノードのパス。
    std::string pendingSelectionPath; ///< 次フレームで選択するノードのパス。
    asset::AvatarMaskAsset mask; ///< 読み込んだアバターマスク。
};

/// @note パネルの外から「この .mask を見せろ」と指定された 1 ショット。
struct MaskPreviewRequest {
    bool        pending = false; ///< 未処理の要求なら true。
    std::string maskPath; ///< 表示する .mask のパス。
    std::string modelPath; ///< 表示に使うモデルのパス。
};

inline constexpr int PREVIEW_RT_SIZE = 512;

/// @note 背景プリセット。暗すぎる既定だけだと、黒い衣装のモデルがシルエットごと沈む。
inline constexpr const char* kPreviewBackgroundNames[] = {
    "Charcoal", "Graphite", "Studio", "Black"
};
inline constexpr float kPreviewBackgrounds[][4] = {
    { 0.09f, 0.10f, 0.12f, 1.0f },
    { 0.17f, 0.18f, 0.21f, 1.0f },
    { 0.29f, 0.31f, 0.35f, 1.0f },
    { 0.02f, 0.02f, 0.03f, 1.0f },
};
inline constexpr int kPreviewBackgroundCount =
    static_cast<int>(sizeof(kPreviewBackgrounds) / sizeof(kPreviewBackgrounds[0]));

/// @brief Animation Preview のセッション状態を 1 か所に束ねた持ち主。
/// @note EditorApp が 1 つ作り、EditorContext::animationPreview で各パネル・Operator・Inspector へ渡す。Editor が終了すれば状態も一緒に消えるので、プロセス全体の静的状態は持たない。
/// @note 再生・カメラ・トグルは対象が変わっても保たれる。GPU ハンドルとアタッチ FBX は ShutdownAnimationPreview で初期化する。
struct AnimationPreviewContext {
    PreviewState         state;                ///< 再生・カメラ・対象・オーバーレイ用キャッシュ。
    PreviewGpu           gpu;                  ///< 描画用のシェーダー・PSO・定数バッファ・レンダーターゲット。
    PreviewMaterialCache materialCache;        ///< モデルの .mat から組んだ描画用マテリアル。
    MaskPreviewState     maskPreview;          ///< Avatar Mask Preview の対象と選択。
    MaskPreviewRequest   maskPreviewRequest;   ///< パネルの外から指定された .mask 表示の 1 ショット要求。

    /// @note CollectPackageAnims の走査結果キャッシュ。モデルパスをキーに保ち、毎フレームのディレクトリ走査を避ける。
    std::string              packageAnimsKey;  ///< packageAnims を集めたモデルパス。
    std::vector<std::string> packageAnims;     ///< packageAnimsKey のパッケージ配下にある .anim。
    std::vector<std::string> noPackageAnims;   ///< モデル未指定時に返す空の一覧。書き換えない。

    /// @note Animation Mask Preview Panel が最後に開いた対象。Operator が応答に載せる。
    std::string panelModelPath;                ///< パネルが見ているモデル。
    std::string panelMaskPath;                 ///< パネルが見ている .mask。
    std::string panelLastSelectedAsset;        ///< Operator が開く直前の選択アセット。
};

/// @note クリップ / ポーズ (AnimationPreviewCore.cpp)
double ClipTicksPerSecond(const asset::AnimationClip& clip);
float  ClipDurationSeconds(const asset::AnimationClip* clip, float fallback);
float  WrapTime(float time, float duration);
/// @note クリップの表示フレームレート。未設定のクリップは 30fps とみなす。
float  ClipFrameRate(const asset::AnimationClip* clip);

math::Vector3 MatrixTranslation(const math::Matrix4& m);
math::Vector3 QuaternionToEulerDegrees(const math::Quaternion& q);
std::string   ShortBoneName(const std::string& name);

/// @note 代表ボーン (根元から最初に見つかる変形ボーン) の軌跡をクリップ全長でサンプルする。
/// @param[out] outTrailNode 採用した代表ボーンのノード index。見つからなければ -1。
void BuildTrailPoints(const asset::Skeleton& skeleton,
                      const asset::AnimationClip& clip,
                      const AnimationTrackTable& tracks,
                      std::vector<math::Vector3>& outPoints,
                      int& outTrailNode);
/// @note クリップ全長からルートの移動量・速度・ループ整合・足滑りを求める。
/// @note 全ノードを 64 分割でサンプルするので、呼び出し側でクリップ単位にキャッシュすること。
void AnalyzeRootMotion(const asset::Skeleton& skeleton,
                       const asset::AnimationClip& clip,
                       const AnimationTrackTable& tracks,
                       RootMotionAnalysis& out);

void BuildBoneCurves(const asset::Skeleton& skeleton,
                     const asset::AnimationClip& clip,
                     const AnimationTrackTable& tracks,
                     int nodeIndex,
                     std::vector<float>& posX, std::vector<float>& posY, std::vector<float>& posZ,
                     std::vector<float>& rotX, std::vector<float>& rotY, std::vector<float>& rotZ,
                     float& posMin, float& posMax, float& rotMin, float& rotMax);

const asset::AnimationClip* FindModelClip(const asset::Model* model, const std::string& clipName);
const asset::AnimationClip* ResolveClip(const asset::Model* model,
                                        const std::string& clipName,
                                        const std::string& animAssetPath);

/// @note 対象解決 (AnimationPreviewCore.cpp)
bool        IsPreviewableGeometry(const asset::Model* model);
bool        LoadsAsPreviewableGeometry(const std::string& path);
std::string FindGeometryForAnim(const std::string& animPath);
const std::vector<std::string>& CollectPackageAnims(AnimationPreviewContext& pv, const std::string& modelPath);
bool ResolvePathTarget(AnimationPreviewContext& pv, const std::string& path, PreviewTarget& out);
void AdoptManualTarget(AnimationPreviewContext& pv, const PreviewTarget& target, bool attachModel);
void SwapPreviewGeometry(AnimationPreviewContext& pv, const std::string& modelPath);
bool AcceptPreviewAssetDrop(AnimationPreviewContext& pv);
void UpdatePreviewTarget(EditorContext& ctx);

/// @note 描画 (AnimationPreviewCore.cpp)
struct PreviewBounds {
    math::Vector3 center = math::Vector3::ZERO;
    float radius   = 1.0f; ///< 外接球半径 (フレーミング用)
    float minY     = 0.0f; ///< 最下端。床グリッドと接地リングを置く高さ
    float radiusXZ = 1.0f; ///< 水平方向の広がり。接地リングの半径
};

bool RenderPreviewFrame(EditorContext& ctx, float displayAspect);
void AdvancePlayback(AnimationPreviewContext& pv);
void ComputeModelBounds(const asset::Model& model, PreviewBounds& out);

/// @note アバターマスクの編集は AnimationPreviewCore.cpp に実装する。
std::string MaskPathForModelNode(const asset::Model& model, int nodeIndex);
ImVec4 MaskWeightColor(float weight);
ImU32  MaskWeightColorU32(float weight, int alpha = 235);
std::string MaskPreviewRevision(const asset::AvatarMaskAsset& mask);

/// @note カメラ操作 (AnimationPreviewCore.cpp)
/// @note 現在の yaw / pitch から、画面右方向と上方向のワールドベクトルを求める。
/// @note パン操作・コーナーの軸ギズモ・ライト回転が同じ基底を見るための唯一の実装。
void PreviewCameraBasis(AnimationPreviewContext& pv, math::Vector3& outRight, math::Vector3& outUp, math::Vector3& outForward);

}
