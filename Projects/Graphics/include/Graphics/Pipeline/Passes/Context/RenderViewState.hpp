/// @file    RenderViewState.hpp
/// @brief   ビューの配置・カリング・遮蔽の状態。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Renderer/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/Renderer/Geometry/SurfacePatchLod.hpp>
#include <Graphics/Pipeline/Culling/OcclusionCuller.hpp>
#include <Graphics/Renderer/Resources/ResourceEpoch.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/View/RenderSettings.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <Graphics/Effects/Animation/RenderSkinningInput.hpp>
#include <array>
#include <memory>
#include <vector>

namespace fbzz::renderer {

/// @brief ビューの内部解像度・LDR チェーンの出力先・TAA ジッター・不透明パイプラインの状態・錐台。
/// @note RenderPassContext が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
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
    /// @note Composite の書き先。後段のチェーンがあれば ldrRT、無ければ chainOutputRT。
    /// @note 以前は Composite 側が «後段があるか» を自前で判定しており、RenderSystem の
    /// @note hasPostCompositeEffects (数え方が違う) と食い違い、AfterOpaque 段のカスタム
    /// @note パスだけのシーンで «Output を誰も書かない» フレームが出た。判定は 1 か所に置く。
    renderer::ResourceHandle<renderer::RenderTargetTag> compositeOutputRT; ///< Composite の書き込み先。LDR 後処理の有無を反映する。
    bool selectionOutlineEnabled = false; ///< エディター等の選択輪郭を描くビューかどうか。
    /// @note 今フレームに 1 件でも生きた輪郭要求があるか (RenderSettings::objectMaskRequests)。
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
    bool                        ssaoEnabled = false; ///< このビューの描画で画面空間 AO が有効かどうか。
    /// @note GBuffer の深度が「この時点で書き終わっている」か。
    /// @note Deferred では常に true、Forward では GBuffer プリパスを走らせたときだけ true。
    /// @note isDeferred は「不透明を GBuffer でライティングするか」でこちらとは別。同一視すると
    /// @note 接触影が hdrRT のまだ書かれていない深度を読む。
    bool                        gbufferDepthReady = false; ///< この時点で GBuffer の深度書き込みが完了しているかどうか。
    /// @note 前方描画のマテリアルへ渡す画面空間の遮蔽。無効ハンドルなら束縛しない。
    /// @note AO は GTAO / SSAO のうち実際に走った方が入る (シェーダーからは区別しない)。
    renderer::ResourceHandle<renderer::TextureTag> screenAoTexture; ///< 前方描画に渡す SSAO または GTAO の出力。無効なら束縛しない。
    renderer::ResourceHandle<renderer::TextureTag> screenContactShadowTexture; ///< 前方描画に渡す画面空間接触影。無効なら束縛しない。
    const math::Frustum* cameraFrustum = nullptr; ///< カメラのワールド空間の視錐台を指す借用ポインター。
    /// @note 最遠カスケードの錐台 (= 影が届く範囲全体)。
    /// @note ShadowPass はカスケードごとに shadowCascades[i].frustum でカリングする。
    /// @note こちらは「影の到達範囲に入るか」を 1 回で判定したいパス向けの代表値。
    const math::Frustum* lightFrustum  = nullptr; ///< 最遠カスケードのワールド空間の視錐台を指す借用ポインター。
};

/// @brief ビューのカリング設定 (視錐台・距離・極小物) と形状パッチ選択キャッシュ。
/// @note RenderPassContext が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderCullingState {
    /// @note 呼び出し専用の形状データ。RenderSystem は上限付きのビュー領域を借用でき、直接の呼び出し元はローカル領域を保持する。
    SurfacePatchSelectionCache surfacePatchSelectionCache; ///< 形状パッチの選択結果を実行中のパス間で再利用するキャッシュ。
    /// @note カリング挙動 (CameraComponent 由来)
    /// @note パスが直接 CameraComponent を読むと、Scene View や VFX プレビューでゲームカメラの
    /// @note 設定が効いてしまい、エディタ上の見え方が編集対象と食い違う。
    bool  frustumCullingEnabled   = true; ///< 視錐台の外の描画候補を落とすかどうか。
    bool  occlusionCullingEnabled = true; ///< 深度による遮蔽判定を使うかどうか。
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

/// @brief CPU・GPU 遮蔽カリングの準備状態と、準備時の同一性照合用の記録。
/// @note RenderPassContext が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderOcclusionState {
    OcclusionCuller*      occlusionCuller = nullptr; ///< 当該ビューの遮蔽を準備する借用カリング器。
    ResourceHandle<StructuredBufferTag> occlusionGpuRows; ///< GPU の遮蔽判定へアップロードした描画候補の行バッファ。
    bool gpuOcclusionEnabled = false; ///< GPU 遮蔽に必要な資源とパス構成がそろっているかどうか。
    bool gpuOcclusionTerrain = false; ///< このビューの CPU 地形深度を遮蔽の準備で参照できるかどうか。
    bool gpuOccluderDepthReady = false; ///< 当該ビューの GPU 遮蔽深度を読み取れるかどうか。
    /// @note このスナップショットのメッシュ項目をグラフの間接引数バッファへ対応付ける。
    std::vector<uint32_t> gpuOcclusionArguments; ///< スナップショットのメッシュ項目をグラフの間接引数行へ対応付ける添字列。
    std::vector<bool> gpuOccluderItems; ///< メッシュ項目ごとに GPU 遮蔽深度へ描く候補かどうかを示す列。
    std::vector<bool> gpuOcclusionCounted; ///< RenderInputs::Objects() の添字ごとに GPU 遮蔽の統計へ計上したかどうかを示す列。
    /// @note CPU 深度と転送済みの行は、この不変の公開データと該当ビューに属する。コールバックでいずれかの入力が置き換わると照合が失効する。
    std::shared_ptr<const renderer::RenderInputs> occlusionPreparedScene; ///< CPU 深度と GPU 入力を準備したシーンの同一性を照合する共有参照。
    const OcclusionCuller* occlusionPreparedCuller = nullptr; ///< 遮蔽準備時のカリング器の同一性を確認する借用ポインター。
    uint64_t occlusionPreparedCullerVersion = 0; ///< 遮蔽準備で使ったカリング器の内容版。
    std::array<uint32_t, 96> occlusionPreparedView{}; ///< 遮蔽準備時のビュー入力を比較用に保存した語列。
    std::vector<RenderPassOverride> occlusionPreparedPassOverrides; ///< 遮蔽準備時に適用されていたパスの上書き設定。
    uint64_t occlusionPreparedSerial = 0, occlusionPreparedSceneGeneration = 0, occlusionPreparedFrame = 0;
    ResourceEpoch occlusionPreparedResourceEpoch; ///< 遮蔽準備時の ResourceManager の世代。
    uint64_t occlusionPreparedResourceFrame = 0;
};

}
