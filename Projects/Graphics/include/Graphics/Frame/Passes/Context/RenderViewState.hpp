/// @file    RenderViewState.hpp
/// @brief   ビューの配置・カリング・遮蔽の状態。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <array>
#include <memory>
#include <vector>

namespace fbzz::renderer {

/// @brief ビューの内部解像度・LDR チェーンの出力先・TAA ジッター・不透明パイプラインの状態・錐台。
/// @note RenderViewInputs が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderViewLayout {
    uint32_t width = 0; ///< 描画スケールを適用したビューの内部幅 [px]。
    uint32_t height = 0; ///< 描画スケールを適用したビューの内部高さ [px]。
    /// @note 出力先 (outputRT) の実寸。width/height は描画スケールを掛けた内部解像度なので、
    /// @note 両者が食い違うフレームだけ UpscalePass が最終解像へ引き伸ばす。
    uint32_t outputWidth  = 0; ///< outputRT の最終出力幅 [px]。
    uint32_t outputHeight = 0; ///< outputRT の最終出力高さ [px]。
    /// @note LDR チェーンの終着点。等倍なら outputRT そのもので、描画スケールが効いている
    /// @note フレームは内部解像度の中継 RT を指す。
    /// @note ここを噛ませないと Composite/CustomPP/SelectionOutline/FXAA のうち outputRT へ
    /// @note 直接書くパスだけが実寸で走ってしまう。全段を内部解像度に揃え、実寸で走るのは
    /// @note UpscalePass の 1 回だけにする。
    renderer::ResourceHandle<renderer::RenderTargetTag> chainOutputRT; ///< LDR チェーンの出力先。描画スケールが等倍なら outputRT。
    bool selectionOutlineEnabled = false; ///< エディター等の選択輪郭を描くビューかどうか。
    /// @note 今フレームに 1 件でも生きた輪郭要求があるか (RenderSettings::selection.objectMaskRequests)。
    bool objectMaskEnabled = false; ///< アクティブなオブジェクト輪郭要求があるかどうか。
    /// @note 選択マスクへ UI 要素の矩形を追記する。UISystemContext を握っているのは
    /// @note Viewport ごとの呼び出し元なので、パス側は「入っていれば呼ぶ」だけにする。
    /// @note TAA サブピクセルジッター (NDC 単位)。TAA が無効なフレームは 0。
    /// @note ジッターが無いと静止カメラでは同じ絵に収束してアンチエイリアスにならない。
    /// @note b0 を組む各パスが MakeCameraFrameCB へ渡す。
    float taaJitterNdcX = 0.0f; ///< TAA がこのフレームの射影へ加える X 偏移 [NDC]。
    float taaJitterNdcY = 0.0f; ///< TAA がこのフレームの射影へ加える Y 偏移 [NDC]。
    /// @note GBuffer を使う不透明パイプラインが有効かどうか。
    /// @note RenderSettings の Forward/Deferred 名ではなく、各パスが GBuffer 入力を
    /// @note 読めるかで判定する。
    bool                        isDeferred  = false; ///< 不透明描画で GBuffer の材質入力を使うかどうか。
    /// @note GBuffer の深度が「この時点で書き終わっている」か。
    /// @note Deferred では常に true、Forward では GBuffer プリパスを走らせたときだけ true。
    /// @note isDeferred は「不透明を GBuffer でライティングするか」でこちらとは別。同一視すると
    /// @note 接触影が hdrRT のまだ書かれていない深度を読む。
    bool                        gbufferDepthReady = false; ///< この時点で GBuffer の深度書き込みが完了しているかどうか。
    /// @note 前方描画のマテリアルへ渡す画面空間の遮蔽。無効ハンドルなら束縛しない。
    /// @note AO は GTAO / SSAO のうち実際に走った方が入る (シェーダーからは区別しない)。
    renderer::ResourceHandle<renderer::TextureTag> screenAoTexture; ///< 前方描画に渡す SSAO または GTAO の出力。無効なら束縛しない。
    renderer::ResourceHandle<renderer::TextureTag> screenContactShadowTexture; ///< 前方描画に渡す画面空間接触影。無効なら束縛しない。
    /// @note 拡張が足す専用の表示経路 (現状はレイトレーシングの参照パス) が結果を直接出すビューで true。dispatch 失敗でも true のまま。
    /// @note true の間、合成などの通常経路はラスターの履歴・画面空間効果・水の光学・ボリューメトリックを束縛しない。
    bool dedicatedViewActive = false; ///< ラスター履歴と画面空間効果を束縛しない専用の表示経路かどうか。
    const math::Frustum* cameraFrustum = nullptr; ///< カメラのワールド空間の視錐台を指す借用ポインター。
};

/// @brief ビューのカリング設定 (視錐台・距離・極小物) と形状パッチ選択キャッシュ。
/// @note RenderViewInputs が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderCullingState {
    /// @note 呼び出し専用の形状データ。RenderSystem は上限付きのビュー領域を借用でき、直接の呼び出し元はローカル領域を保持する。
    /// @note 借用ポインターなので、const の入力越しでも指す先へ Store できる (入力そのものは変わらない)。null なら選択結果を保存せず、毎回計算する。
    SurfacePatchSelectionCache* surfacePatchSelectionCache = nullptr; ///< 形状パッチの選択結果を実行中のパス間で再利用するキャッシュを指す借用ポインター。持ち主は呼び出し側。
    /// @note カリング挙動 (CameraComponent 由来)
    /// @note パスが直接 CameraComponent を読むと、Scene View や VFX プレビューでゲームカメラの
    /// @note 設定が効いてしまい、エディタ上の見え方が編集対象と食い違う。
    bool  frustumCullingEnabled   = true; ///< 視錐台の外の描画候補を落とすかどうか。
    bool  occlusionCullingEnabled = true; ///< 深度による遮蔽判定を使うかどうか。
    /// @note 比較用。遮蔽の GPU 判定に回す通常メッシュは、視錐台の判定も同じコンピュートで行い、CPU では行わない。
    /// @note GPU の遮蔽判定が動かないビューやフレーム、候補に入らない物は、有効でも CPU で判定する。
    bool  gpuFrustumCulling       = false; ///< 遮蔽の GPU 判定に回す通常メッシュの視錐台判定を、GPU で行うかどうか。
    /// @note 全バウンディング球へ加算するワールド単位の余白 [m]。
    float cullingBoundsPadding    = 0.0f; ///< 境界球のカリング判定に加えるワールド余白 [m]。
    /// @note 距離カリング。値は解決済み (負値なし)。0 は「無効」。
    float cullMaxDistance         = 0.0f; ///< このビューのカリング距離上限 [m]。0 は無効。
    float cullLayerDistances[32] = {}; ///< レイヤー番号ごとのカリング距離上限 [m]。0 の要素はレイヤー別上限を指定しない。
    /// @note レイヤー別距離が 1 つでも設定されているか。全 0 のときは 32 要素の探索ごと省く。
    bool  hasLayerCullDistances   = false; ///< 正のレイヤー別距離設定が存在するかどうか。
    bool  cullDistanceSpherical   = true; ///< 距離判定でカメラからの球面距離を使うかどうか。
    /// @note 極小オブジェクトカリングのしきい値 (画面高さ比)。0 は無効。
    float smallObjectScreenHeight = 0.0f; ///< 極小物を除く境界球の画面高さ比。0 は無効。
    /// @note 画面高さ比の算出に使う射影スケール = projection.m[1][1] = 1/tan(fovY/2)。
    /// @note Camera::GetProjectionMatrix() は毎回行列を組み直して返すため、オブジェクトごとに
    /// @note 呼ぶと判定より行列生成の方が高くつく。事前計算して持つ。
    float cullProjScaleY          = 0.0f; ///< 画面高さ比の算出に使う射影行列の Y スケール。
    /// @note 平行投影か。画面高さ比は距離で割らないので、判定式が分岐する。
    bool  cullOrthographic        = false; ///< カリングの画面高さ計算で平行投影の式を使うかどうか。
    /// @note 距離計算用のカメラ前方ベクトル (深度距離モードでのみ使う)。同じ理由で事前計算する。
    math::Vector3 cullCameraForward = { 0.0f, 0.0f, 1.0f }; ///< 深度距離によるカリング用のワールド空間のカメラ前方。
};

/// @brief 遮蔽の準備 (PrepareViewOcclusion) をしたときの条件の記録。IsViewOcclusionCurrent が今の条件と照合する。
/// @note 書き手は PrepareViewOcclusion だけで、読み手は IsViewOcclusionCurrent と InstancePassExecutor の公開照合だけ。
/// @note CPU 深度と転送済みの行は、この不変の公開データと該当ビューに属する。コールバックでいずれかの入力が置き換わると照合が失効する。
/// @see Docs/design/graphics-library.md
struct OcclusionPreparationStamp {
    std::shared_ptr<const renderer::RenderInputs> scene; ///< CPU 深度と GPU 入力を準備したシーンの同一性を照合する共有参照。
    const OcclusionCuller* culler = nullptr; ///< 遮蔽準備時のカリング器の同一性を確認する借用ポインター。
    uint64_t cullerVersion = 0; ///< 遮蔽準備で使ったカリング器の内容版。
    std::array<uint32_t, 96> view{}; ///< 遮蔽準備時のビュー入力を比較用に保存した語列。
    std::vector<RenderPassOverride> passOverrides; ///< 遮蔽準備時に適用されていたパスの上書き設定。
    uint64_t serial = 0; ///< 遮蔽を準備したスナップショットの通し番号。
    uint64_t sceneGeneration = 0; ///< 遮蔽を準備したシーンの世代。
    uint64_t frame = 0; ///< 遮蔽を準備したスナップショットのフレーム番号。
    ResourceEpoch resourceEpoch; ///< 遮蔽準備時の ResourceManager の世代。
    uint64_t resourceFrame = 0; ///< 遮蔽を準備した資源のフレーム番号。
};

/// @brief GPU 遮蔽を使う見込みの計画。パスの計画 (IsEnabled・Setup) が読めるよう、値だけの小さな型に分けた。
/// @note RenderOcclusionState の基底。RenderPipeline (CollectEnabledSetups) だけが書く。
struct RenderGpuOcclusionPlan {
    bool gpuOcclusionEnabled = false; ///< GPU 遮蔽に必要な資源とパス構成がそろっているかどうか。
};

/// @brief CPU・GPU 遮蔽カリングの準備状態と、準備時の同一性照合用の記録。
/// @note RenderViewInputs が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ (準備の記録だけ OcclusionPreparationStamp にまとめた)。
/// @note 計画が読む gpuOcclusionEnabled は基底の RenderGpuOcclusionPlan にある (この型は shared_ptr・vector を持ち、計画の部品にできないため)。
/// @see Docs/design/graphics-library.md
struct RenderOcclusionState : RenderGpuOcclusionPlan {
    OcclusionCuller*      occlusionCuller = nullptr; ///< 当該ビューの遮蔽を準備する借用カリング器。
    /// @note 検証用。遮蔽の判定 (CPU の深度と GPU の Hi-Z) を、描くカメラではなくこのカメラから見た隠れ方で行う。
    /// @note Scene View を上から見ながら、ゲームカメラから隠れる物が描画から外れる様子を確かめるために使う。null なら camera。
    const Camera* occlusionCamera = nullptr; ///< 遮蔽判定に使うカメラを指す借用ポインター。null なら描くカメラ (camera) を使う。
    bool gpuOcclusionTerrain = false; ///< このビューの CPU 地形深度を遮蔽の準備で参照できるかどうか。
    /// @note 遮蔽深度の準備完了と、メッシュ項目ごとの作業領域 (間接引数への対応・遮蔽物の候補・統計の計上済み) は Execute の結果なので、ブラックボード (OcclusionBlackboardKeys.hpp) が持つ。
    OcclusionPreparationStamp occlusionPrepared; ///< 遮蔽を準備したときの条件の記録。PrepareViewOcclusion だけが書く。
};

}
