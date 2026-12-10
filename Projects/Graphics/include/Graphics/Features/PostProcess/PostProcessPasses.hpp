/// @file    PostProcessPasses.hpp
/// @brief   Post-process render pass entry points.
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Graphics/Api.hpp>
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

FBZZ_GRAPHICS_API void ExecuteBloomPass(const RenderViewInputs& ctx);
/// @brief Composite を記録する。
/// @param[in,out] ctx 当該ビューの文脈。
/// @param[in] output Composite の書き込み先。LDR 後処理があれば LDR、無ければチェーンの終端。
FBZZ_GRAPHICS_API void ExecuteCompositePass(const RenderViewInputs& ctx, renderer::ResourceHandle<renderer::RenderTargetTag> output);
FBZZ_GRAPHICS_API void ExecuteFxaaPass(const RenderViewInputs& context);
/// @note 内部解像度で仕上がった ctx.chainOutputRT を ctx.outputRT の実寸へ解像する。
/// @note 等倍のフレームでは登録されない (チェーンが outputRT へ直接書き終えている)。
FBZZ_GRAPHICS_API void ExecuteUpscalePass(const RenderViewInputs& ctx);
/// @note UI を outputRT へ合成する。ポストプロセスではないが «最終出力へ載せる» 段の一員。
/// @note ctx.uiOptions が null / 無効なら何もしない。


/// @note HDR の段 (AfterOpaque / SceneHDR) のユーザーシェーダーを hdrRT へ適用する。
/// @note blendMode が OPAQUE_BLEND なら «退避 → 描き戻し»、それ以外は直接。
/// @note iterations / downscale が効くのはこちらだけ (理由は CustomPostProcessPass.cpp を参照)。

/// @note .mat をキーにした解決済みマテリアルのキャッシュを破棄する。
/// @note シーン切り替えやリソースリセットの際に呼ぶこと。



/// @note IBL BRDF LUT をスタートアップ時に一度だけ焼く Compute パス。
/// @note 512x512 の積分テーブルは全シーン共通で変わらないため、初回フレームのみ実行する。
FBZZ_GRAPHICS_API void ExecuteIBLBakeBrdfLutPass(const RenderViewInputs& ctx);

/// @note GTAO — SSAO の代替。Horizon-Based AO で接触部の陰を自然に表現する。
FBZZ_GRAPHICS_API void ExecuteGTAOPass(const RenderViewInputs& ctx);

/// @note SSR — スクリーンスペース反射。金属・濡れた床の映り込みをリアルタイムに計算する。
FBZZ_GRAPHICS_API void ExecuteSSRPass(const RenderViewInputs& ctx);

/// @note Volumetric Lighting — レイマーチで体積光（ゴッドレイ・光柱）を生成する。
FBZZ_GRAPHICS_API void ExecuteVolumetricLightPass(const RenderViewInputs& ctx);
/// @note フロクセル ボリューメトリック フォグ。視錐台の 3D グリッドへ霧を焼いて Z 積分する。
/// @note Shadow より後、Composite より前に走らせること (シャドウマップを読む)。
FBZZ_GRAPHICS_API void ExecuteFroxelFogPass(const RenderViewInputs& ctx);
/// @note 自動露出 (眼の順応)。HDR が出揃ってから Composite より前に走らせること。
/// @note 結果は handles.exposureResult に残り、Composite が t29 で読む。
FBZZ_GRAPHICS_API void ExecuteAutoExposurePass(const RenderViewInputs& ctx);
/// @note 次のフレームで順応を飛ばして即座に露出を合わせる。シーン切り替えやカット割りで呼ぶ。
FBZZ_GRAPHICS_API void RequestAutoExposureReset();

/// @note Volumetric Cloud — 深度で遮蔽しながら雲層をレイマーチし、HDR へ合成する。
FBZZ_GRAPHICS_API void ExecuteVolumetricCloudPass(const RenderViewInputs& ctx);

/// @note 雲パラメータ CB (b2) を現在のシーンから更新し、有効な雲があれば true を返す。
/// @note 体積光パスも同じ密度場を引いて雲の切れ間の光芒を作るため、雲パス実行の有無に
/// @note 依らず CB の内容が保証されている必要がある。
FBZZ_GRAPHICS_API bool UpdateVolumetricCloudConstants(const RenderViewInputs& ctx);


/// @note TAA — テンポラルアンチエイリアシング。前フレームバッファと現フレームをブレンドする。
/// @param[in] staticView 前回と同じ非ジッター射影・幾何・被覆がホスト側で証明できる場合だけ true。
/// @return 色・深度の同じ履歴世代へ描画を提出したら true。必須資源が無ければ false。
FBZZ_GRAPHICS_API bool ExecuteTAAPass(const RenderViewInputs& ctx, bool staticView = false);

/// @note TAA_Blit — TAA 出力 (ブラックボードの FXAA_INPUT = taaHistoryA/B) を OutputRT に転送する。
/// @note TAA は ping-pong 履歴バッファにのみ書き OutputRT には書かない。
/// @note FXAA が後続にない場合、この blit なしでは viewport が黒になる。
FBZZ_GRAPHICS_API void ExecuteTAABlitPass(const RenderViewInputs& context);

/// @note Motion Blur — カメラモーションブラー。深度再投影でモーションベクトルを生成して適用する。
FBZZ_GRAPHICS_API void ExecuteMotionBlurPass(const RenderViewInputs& ctx);

/// @note Lens Flare — スクリーンスペースレンズフレア。加算合成で HDR バッファに合成する。
/// @note 光源抽出のため bloomHalf を作業バッファとして上書きする (Bloom より前に走る前提)。
FBZZ_GRAPHICS_API void ExecuteLensFlarePass(const RenderViewInputs& ctx);

/// @note どれも Forward のプリパス経路と Deferred 経路の両方に登録される。違うのは
/// @note «実行順のどこに置くか» だけで、申告も有効条件も本体も同じ。
/// @note ラムダでなくクラスにする理由: 申告と有効条件と本体を 1 箇所へまとめ、«読んでいるのに
/// @note 申告していない» (Terrain/DeferredLighting で実際に発生) を防ぐ。
/// @note 描き先の束縛は各本体が行う。SetAutoTarget は呼ばない。

class GTAOPass final : public IRenderPass {
public:
    FBZZ_GRAPHICS_API std::string_view Name() const override;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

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
        const RenderViewLayout& layout; ///< ビューの解像度と、GBuffer の深度が書き終わっているか。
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

class SSRPass final : public IRenderPass {
public:
    FBZZ_GRAPHICS_API std::string_view Name() const override;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

/// @note 不透明 HDR の環境鏡面だけを SSR 差分で置き換え、透明合成と Bloom より前に実行する。
class SSRResolvePass final : public IRenderPass {
public:
    FBZZ_GRAPHICS_API std::string_view Name() const override;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

class VolumetricCloudPass final : public IRenderPass {
public:
    FBZZ_GRAPHICS_API std::string_view Name() const override;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

/// @note 512x512 の BRDF 積分テーブルを 1 度だけ焼く。
/// @note 出力は論理リソースではない外部 ComputeTexture。書き先を申告できない以上
/// @note «誰も読まない» と判定されるので、カリングを禁止しないと必ず刈られる。
class IBLBrdfBakePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "IBLBrdfBake"; }
    void Setup(PassBuilder&, const RenderViewInputs&) const override {}
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

class VolumetricLightPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "VolumetricLight"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

/// @note フロクセル霧。
/// @note 出力はボリュームテクスチャなので書き先を申告できない。Particle が同じフレームの
/// @note 霧を読んで «自分の奥行きの霧» を逆算する (ApplyParticleFog) ため、登録順で先に置く。
class FroxelFogPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "FroxelFog"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

/// @note HDR を読むだけで書かない。出力は StructuredBuffer (Composite が t29 で読む) で
/// @note グラフの論理リソースに乗らないため、FroxelFog と同じ理由でカリングを禁止する。
class AutoExposurePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "AutoExposure"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

/// @note bloomHalf を光源抽出の作業バッファとして上書きするので、Bloom より前に走る前提。
class LensFlarePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "LensFlare"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

class BloomPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "Bloom"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};

} // namespace fbzz::renderer

