/// @file    PostProcessPasses.hpp
/// @brief   Post-process render pass entry points.
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/PostProcess/FroxelFogResources.hpp>
#include <Graphics/Features/PostProcess/VolumetricCloudResources.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

#include <cstdint>
#include <span>

namespace fbzz::renderer {

FBZZ_GRAPHICS_API void ExecuteCustomPostProcessPass(const RenderViewInputs&, uint32_t, uint32_t);
FBZZ_GRAPHICS_API void ExecuteCustomHdrPass(const RenderViewInputs&, uint32_t);

struct RenderViewInputs;

struct RenderPassOutputs;
struct RenderEnvironmentState;

/// @note UI を outputRT へ合成する。ポストプロセスではないが «最終出力へ載せる» 段の一員。
/// @note ctx.uiOptions が null / 無効なら何もしない。


/// @note HDR の段 (AfterOpaque / SceneHDR) のユーザーシェーダーを hdrRT へ適用する。
/// @note blendMode が OPAQUE_BLEND なら «退避 → 描き戻し»、それ以外は直接。
/// @note iterations / downscale が効くのはこちらだけ (理由は CustomPostProcessPass.cpp を参照)。

/// @note .mat をキーにした解決済みマテリアルのキャッシュを破棄する。
/// @note シーン切り替えやリソースリセットの際に呼ぶこと。



/// @note GTAO — SSAO の代替。Horizon-Based AO で接触部の陰を自然に表現する。

/// @note SSR — スクリーンスペース反射。金属・濡れた床の映り込みをリアルタイムに計算する。
/// @note フロクセル ボリューメトリック フォグ。視錐台の 3D グリッドへ霧を焼いて Z 積分する。
/// @note Shadow より後、Composite より前に走らせること (シャドウマップを読む)。
/// @note 自動露出 (眼の順応)。HDR が出揃ってから Composite より前に走らせること。
/// @note 結果は RenderViewResources::exposureResult に残り、Composite が t29 で読む。
/// @note 次のフレームで順応を飛ばして即座に露出を合わせる。シーン切り替えやカット割りで呼ぶ。
FBZZ_GRAPHICS_API void RequestAutoExposureReset();

/// @note Volumetric Cloud — 深度で遮蔽しながら雲層をレイマーチし、HDR へ合成する。

/// @note 雲パラメータ CB (b2) を現在のシーンから更新し、有効な雲があれば true を返す。
/// @note 体積光パスも同じ密度場を引いて雲の切れ間の光芒を作るため、雲パス実行の有無に
/// @note 依らず CB の内容が保証されている必要がある。
/// @param[in,out] resources 定数バッファの更新先。
/// @param[in] clouds 雲の定数バッファの持ち主。
/// @param[in] passInputs 雲の設定を持つ環境。
/// @return 雲を描くなら true。定数バッファが無い、または環境で雲が無効なら false。
FBZZ_GRAPHICS_API bool UpdateVolumetricCloudConstants(ResourceManager& resources, const VolumetricCloudResources& clouds,
    const RenderPassInputs& passInputs);




/// @note どれも Forward のプリパス経路と Deferred 経路の両方に登録される。違うのは
/// @note «実行順のどこに置くか» だけで、申告も有効条件も本体も同じ。
/// @note ラムダでなくクラスにする理由: 申告と有効条件と本体を 1 箇所へまとめ、«読んでいるのに
/// @note 申告していない» (Terrain/DeferredLighting で実際に発生) を防ぐ。
/// @note 描き先の束縛は各本体が行う。SetAutoTarget は呼ばない。

/// @brief GTAO — 水平線角度の積分で、周囲の光が届きにくい場所を SSAO より自然に暗くする。
class GTAOPass final : public RenderPassWith<GTAOPass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。
    struct Plan {
        const RenderScreenSpaceState& screenSpace; ///< ビューを組む側が決めた画面空間の計画 (gtaoActive)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・申告した資源の取得。
        const RenderViewLayout& layout; ///< ビューの内部解像度。
        const RenderPassInputs& passInputs; ///< ディザの位相に使う時刻。
        const GTAOSettings& gtao; ///< GTAO の設定。
        const GeometrySettings& geometry; ///< ジオメトリの設定 (非同期コンピュートを使うか)。
        const CommonRenderResources& common; ///< カメラの定数バッファ。
        const PostProcessResources& postProcessResources; ///< GTAO とぼかしのシェーダー・ポストプロセス定数バッファ。
        const RenderViewResources& view; ///< ビュー専用の作業テクスチャと拡張グラフィックス定数バッファ。
    };

    std::string_view Name() const override { return "GTAO"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(GTAOPass, FBZZ_GRAPHICS_API);

/// @brief コンタクトシャドウ — スクリーンスペースで小物直下の接触影を高精度に生成する。
/// @note RenderPassWith で書いたパス。読む部品は Plan (計画) と Inputs (記録) の宣言に並ぶものだけ。
class ContactShadowsPass final : public RenderPassWith<ContactShadowsPass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。中身が前回と同じなら計画を省ける。
    struct Plan {
        const ContactShadowSettings& contactShadow; ///< 接触影の設定 (有効かどうか)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・申告した資源の取得。
        const RenderViewLayout& layout; ///< ビューの解像度。
        const RenderScreenSpaceState& screenSpace; ///< GBuffer の深度が書き終わっているか (gbufferDepthReady)。
        const ContactShadowSettings& contactShadow; ///< 接触影の設定。
        const CommonRenderResources& common; ///< フレーム・ライトの定数バッファ。
        const PostProcessResources& postProcessResources; ///< 接触影のコンピュートシェーダー。
        const RenderViewResources& view; ///< ビュー専用の拡張グラフィックス定数バッファ。
    };

    std::string_view Name() const override { return "ContactShadows"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(ContactShadowsPass, FBZZ_GRAPHICS_API);

/// @brief SSAO — GBuffer の法線と深度から、周囲の光が届きにくい場所を暗くする (スクリーンスペース AO)。
class SSAOPass final : public RenderPassWith<SSAOPass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。
    struct Plan {
        const RenderScreenSpaceState& screenSpace; ///< ビューを組む側が決めた画面空間の計画 (ssaoEnabled)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・申告した資源の取得。
        const RenderViewLayout& layout; ///< ビューの解像度。
        const PostProcessSettings& postProcess; ///< ポストプロセスの設定 (AO の強さ)。
        const GeometrySettings& geometry; ///< ジオメトリの設定 (非同期コンピュートを使うか)。
        const CommonRenderResources& common; ///< フレームの定数バッファ。
        const PostProcessResources& postProcessResources; ///< AO とぼかしのシェーダー・ポストプロセス定数バッファ。
        const RenderViewResources& view; ///< ビュー専用の AO 作業用テクスチャ。
    };

    std::string_view Name() const override { return "SSAO"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(SSAOPass, FBZZ_GRAPHICS_API);

/// @brief SSR — 画面に映っている表面だけを使い、レイマーチで反射色を求める。
/// @note RenderPassWith で書いたパス。申告の形 (計算と合成を 1 つにまとめるか・水の媒質を読むか) は、ビューを組む側が決めた状態から読む。
class SSRPass final : public RenderPassWith<SSRPass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。中身が前回と同じなら計画を省ける。
    struct Plan {
        const RenderScreenSpaceState& screenSpace; ///< ビューを組む側が決めた画面空間の計画 (ssrPassPlanned・externalReflectionResolvePlanned・ssrQueueComposite)。
        const RenderWaterState& water; ///< 水の計画 (waterMediumPlanned)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・申告した資源の取得。
        const RenderViewLayout& layout; ///< ビューの内部解像度。
        const RenderScreenSpaceState& screenSpace; ///< 外部反射の計画と、計算と合成を 1 つにまとめるか。
        const RenderWaterState& water; ///< 水の媒質を使う見込みか。
        const RenderPassResourceAccess& access; ///< 水の媒質の失敗の記録を読む経路。
        const RenderEnvironmentState& environment; ///< IBL とライトプローブのテクスチャ。
        const SSRSettings& ssr; ///< SSR の設定 (有効かどうか)。
        const CommonRenderResources& common; ///< カメラの定数バッファと、全画面描画のパイプライン状態。
        const PostProcessResources& postProcessResources; ///< SSR と合成のシェーダー・ポストプロセス定数バッファ。
        const SkyResources& sky; ///< IBL の BRDF 積分テーブル。
        const RenderViewResources& view; ///< ビュー専用の SSR の結果テクスチャと拡張グラフィックス定数バッファ。
    };

    std::string_view Name() const override { return "SSR"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(SSRPass, FBZZ_GRAPHICS_API);

/// @brief SSR の結果を HDR へ足す。不透明 HDR の環境鏡面だけを SSR 差分で置き換え、透明合成と Bloom より前に実行する。
/// @note SSR の計算と合成をまとめる構成 (ssrQueueComposite) のときは登録されても実行されない。
class SSRResolvePass final : public RenderPassWith<SSRResolvePass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。
    struct Plan {
        const RenderScreenSpaceState& screenSpace; ///< ビューを組む側が決めた画面空間の計画 (ssrPassPlanned・externalReflectionResolvePlanned・ssrQueueComposite)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新。
        const CommonRenderResources& common; ///< 全画面描画のパイプライン状態。
        const PostProcessResources& postProcessResources; ///< 合成のシェーダー。
        const RenderViewResources& view; ///< ビュー専用の SSR の結果テクスチャと拡張グラフィックス定数バッファ。
    };

    std::string_view Name() const override { return "SSRResolve"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(SSRResolvePass, FBZZ_GRAPHICS_API);

/// @brief 体積雲 — 3D の密度をレイマーチして、立体的な雲を HDR へ重ねる。
/// @note 雲が無効なときは Run が何もしない。Plan を持たず毎フレーム Setup が呼ばれる。
class VolumetricCloudPass final : public RenderPassWith<VolumetricCloudPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新。
        const RenderViewLayout& layout; ///< ビューの内部解像度。
        const RenderPassInputs& passInputs; ///< 雲の設定を持つ環境。
        const CommonRenderResources& common; ///< カメラ・ライトの定数バッファとポストプロセス用のパイプライン状態。
        const VolumetricCloudResources& cloudResources; ///< 雲のシェーダー・ノイズテクスチャ・定数バッファ。
        RenderViewResources& view; ///< ビュー専用の雲の作業用描画先 (Ensure で作り直すため非 const)。
    };

    std::string_view Name() const override { return "VolumetricCloud"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(VolumetricCloudPass, FBZZ_GRAPHICS_API);

/// @note 512x512 の BRDF 積分テーブルを 1 度だけ焼く。
/// @note 出力は論理リソースではない外部 ComputeTexture。書き先を申告できない以上
/// @note «誰も読まない» と判定されるので、カリングを禁止しないと必ず刈られる。
/// @note RenderPassWith で書いたパス。Setup は何も宣言しないので計画 (Plan) は持たない。
class IBLBrdfBakePass final : public RenderPassWith<IBLBrdfBakePass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新。
        const SkyResources& sky; ///< BRDF LUT・焼き用シェーダーと、焼き済みの記録。
    };

    std::string_view Name() const override { return "IBLBrdfBake"; }
    void Setup(PassBuilder&) const {}
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(IBLBrdfBakePass, FBZZ_GRAPHICS_API);

/// @brief 体積光 — レイマーチで体積光 (ゴッドレイ・光柱) を生成する。空気中の光は HDR へ加算し、水中の光は Composite が使う。
/// @note RenderPassWith で書いたパス。有効かどうかは水の媒質・シーンの水域・水中の状態に依り、申告はグラフの資源の登録簿に依るので、
/// @note Plan を持たず (計画は省かれず) 毎フレーム IsEnabled と Setup が呼ばれる。どちらも Inputs の部品だけを読む。
class VolumetricLightPass final : public RenderPassWith<VolumetricLightPass> {
public:
    /// @brief 有効かどうかの判定・申告 (IsEnabled・Setup) と記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・申告した資源の取得。
        const RenderViewLayout& layout; ///< ビューの内部解像度と、専用の表示経路 (dedicatedViewActive) か。
        const RenderPassInputs& passInputs; ///< 照明の供給方式・環境 (水中の状態)・シーンの水域・時刻。
        const RenderPassResourceAccess& access; ///< グラフの資源の登録簿 (申告の可否) と、水の媒質の失敗の記録を読む経路。
        const RenderWaterState& water; ///< 水の媒質・界面を使う見込みか。
        const ShadowSettings& shadow; ///< 影の設定 (空気中の光に影が使えるか)。
        const VolumetricLightSettings& volumetricLight; ///< 体積光の設定。
        const RenderGraphSettings& graph; ///< パスの上書き (Shadow・VolumetricLight が無効にされていないか)。
        const CommonRenderResources& common; ///< カメラ・ライトの定数バッファ。
        const PostProcessResources& postProcessResources; ///< 体積光のシェーダー・ポストプロセス定数バッファ。
        const VolumetricCloudResources& cloudResources; ///< 雲の定数バッファ・形のテクスチャ (雲の切れ間の光芒用)。
        const ClusterLightResources& clusterLightResources; ///< クラスタライティングの定数バッファとライト番号表。
        const ShadowResources& shadowResources; ///< 影の定数バッファ。
        const RenderViewResources& view; ///< ビュー専用の体積光の結果テクスチャ・ライト配列・水の媒質の表。
    };

    std::string_view Name() const override { return "VolumetricLight"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Inputs& in) const;
    FBZZ_GRAPHICS_API bool IsEnabled(const Inputs& in) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(VolumetricLightPass, FBZZ_GRAPHICS_API);

/// @note フロクセル霧。
/// @note 出力はボリュームテクスチャなので書き先を申告できない。Particle が同じフレームの
/// @note 霧を読んで «自分の奥行きの霧» を逆算する (ApplyParticleFog) ため、登録順で先に置く。
/// @note 設定が無効なときも毎フレーム走り、霧を切った状態 (gridZ = 0) を定数バッファへ書く。Plan を持たず毎フレーム Setup が呼ばれる。
class FroxelFogPass final : public RenderPassWith<FroxelFogPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・カメラ。
        const RenderPassInputs& passInputs; ///< 水中の判定とライト供給方式。
        const RenderEnvironmentState& environment; ///< ビューが所有する体積霧の履歴状態。
        const FroxelFogSettings& froxelFog; ///< 体積霧の設定。
        const CommonRenderResources& common; ///< カメラ・ライトの定数バッファ。
        const FroxelFogResources& froxelFogResources; ///< 霧のコンピュートシェーダーと定数バッファ。
        const ShadowResources& shadowResources; ///< 影の定数バッファ。
        const ClusterLightResources& clusterLightResources; ///< クラスタライティングの定数バッファとライト番号表。
        const RenderViewResources& view; ///< ビュー専用の散乱ボリュームとライト配列。
    };

    std::string_view Name() const override { return "FroxelFog"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(FroxelFogPass, FBZZ_GRAPHICS_API);

/// @note HDR を読むだけで書かない。出力は StructuredBuffer (Composite が t29 で読む) で
/// @note グラフの論理リソースに乗らないため、FroxelFog と同じ理由でカリングを禁止する。
class AutoExposurePass final : public RenderPassWith<AutoExposurePass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。
    struct Plan {
        const AutoExposureSettings& autoExposure; ///< 自動露出の設定 (有効かどうか)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新。
        const RenderViewLayout& layout; ///< ビューの内部解像度。
        const RenderPassInputs& passInputs; ///< 順応の速さに使う、ポーズの影響を受けない経過時間。
        const AutoExposureSettings& autoExposure; ///< 自動露出の設定。
        const PostProcessResources& postProcessResources; ///< 露出のコンピュートシェーダーと定数バッファ。
        RenderViewResources& view; ///< ビュー専用の露出バッファ。リセット世代をここへ書き戻す。
    };

    std::string_view Name() const override { return "AutoExposure"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(AutoExposurePass, FBZZ_GRAPHICS_API);

/// @note bloomHalf を光源抽出の作業バッファとして上書きするので、Bloom より前に走る前提。
class LensFlarePass final : public RenderPassWith<LensFlarePass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。
    struct Plan {
        const LensFlareSettings& lensFlare; ///< レンズフレアの設定 (有効かどうか)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新。
        const RenderViewLayout& layout; ///< ビューの内部解像度。
        const LensFlareSettings& lensFlare; ///< レンズフレアの設定 (強さ)。
        const PostProcessSettings& postProcess; ///< 輝点抽出に使うブルームの閾値。
        const PostProcessResources& postProcessResources; ///< レンズフレアと輝点抽出のシェーダー・ポストプロセス定数バッファ。
        const RenderViewResources& view; ///< ビュー専用の作業テクスチャ (bloomHalf) と拡張グラフィックス定数バッファ。
    };

    std::string_view Name() const override { return "LensFlare"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(LensFlarePass, FBZZ_GRAPHICS_API);

/// @brief Bloom — HDR の明るい部分をミップ連鎖でぼかし、広いにじみの画像を作る。
/// @note 設定 (postProcess.bloom.enabled) が無効なときは、パスを登録する側がグラフへ載せない。
///       PostProcessSettings は trivially copyable でないため Plan に置けず、IsEnabled を持たない。
class BloomPass final : public RenderPassWith<BloomPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新。
        const RenderViewLayout& layout; ///< ビューの内部解像度。
        const PostProcessSettings& postProcess; ///< ブルームの閾値・強さ。
        const PostProcessResources& postProcessResources; ///< ブルームのシェーダーとポストプロセス定数バッファ。
        const RenderViewResources& view; ///< ビュー専用のブルームのミップ連鎖。
    };

    std::string_view Name() const override { return "Bloom"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(BloomPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer

