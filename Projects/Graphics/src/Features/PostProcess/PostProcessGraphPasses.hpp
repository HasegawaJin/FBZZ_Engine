/// @file    PostProcessGraphPasses.hpp
/// @brief   ビューのポスト処理チェーンを RenderGraph に登録する型付きパス。
/// @author  Hasegawa Jin
/// @date    2026-11-28
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <cstdint>
#include <string>

namespace fbzz::renderer {

struct RenderViewResources;

/// @return 指定した TAA サンプル位相の履歴を登録・参照する論理名。
[[nodiscard]] inline std::string TaaRawHistoryName(uint32_t phase)
{
    return "TaaRawHistory" + std::to_string(phase);
}

/// @brief モーションブラー — 速度 (なければ深度の再投影) の向きに画像を流し、動きをなめらかに見せる。
/// @note 設定 (motionBlur.enabled) が無効なときは、登録する側がグラフへ載せない。Plan を持たず毎フレーム Setup が呼ばれる。
class MotionBlurPass final : public RenderPassWith<MotionBlurPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録。
        const RenderViewLayout& layout; ///< ビューの内部解像度。
        const CommonRenderResources& common; ///< カメラの定数バッファ。
        const PostProcessResources& postProcessResources; ///< モーションブラーのシェーダー。
        const RenderViewResources& view; ///< ビュー専用の結果テクスチャと拡張グラフィックス定数バッファ。
    };

    explicit MotionBlurPass(bool readsVelocity) : m_readsVelocity(readsVelocity) {}

    std::string_view Name() const override { return "MotionBlur"; }
    void Setup(PassBuilder& builder) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    bool m_readsVelocity; ///< このビューに速度バッファを書くパスが登録されるか。
};
FBZZ_DECLARE_PASS_WITH(MotionBlurPass, FBZZ_GRAPHICS_API);

/// @brief 最終画面の合成 — HDR をトーンマップし、ブルーム・フォグ・色調整・水中表現などを 1 回の全画面描画で仕上げる。
/// @note RenderPassWith で書いたパス。出力の論理名をコンストラクターの引数に持ち、申告 (Setup) がシーンの水域・登録簿・水中の状態も読むので、
/// @note Plan を持たず (計画は省かれず) 毎フレーム Setup が呼ばれる。Setup は Inputs の部品だけを読む。
class CompositePass final : public RenderPassWith<CompositePass> {
public:
    /// @brief 申告 (Setup) と記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・カメラ。
        const RenderViewLayout& layout; ///< 内部解像度・TAA のジッター・専用の表示経路 (dedicatedViewActive) か。
        const RenderPassInputs& passInputs; ///< 照明・環境 (水中・空)・シーンの水域・時刻。
        const RenderPassResourceAccess& access; ///< グラフの資源の登録簿と、水の媒質の失敗の記録を読む経路。
        const RenderScreenSpaceState& screenSpace; ///< 外部反射の計画。
        const RenderWaterState& water; ///< 水の媒質・界面の計画と、光学処理を省略できるタイル。
        const PostProcessSettings& postProcess; ///< ポストプロセスの設定。
        const DisplaySettings& display; ///< 表示設定 (明るさ・発光の強さ)。
        const AutoExposureSettings& autoExposure; ///< 自動露出の設定 (結果を束縛するか)。
        const MotionBlurSettings& motionBlur; ///< モーションブラーの設定 (結果を読むか)。
        const LUTColorGradingSettings& lutColorGrading; ///< LUT カラーグレーディングの設定。
        const VolumetricLightSettings& volumetricLight; ///< 体積光の設定 (水中の光を読むか)。
        const RenderGraphSettings& graph; ///< パスの上書き (体積光が無効にされていないか)。
        const CommonRenderResources& common; ///< カメラ・ライトの定数バッファと全画面描画のパイプライン状態。
        const PostProcessResources& postProcessResources; ///< 合成のシェーダー・ポストプロセス定数バッファ・LUT。
        const SkyResources& skyResources; ///< 大気フォグ用の大気の定数バッファ。
        const FroxelFogResources& froxelFogResources; ///< フロクセル霧の定数バッファ。
        const RenderViewResources& view; ///< ビュー専用のモーションブラー・体積光・霧・水の媒質の資源。
    };

    explicit CompositePass(std::string_view output) : m_output(output) {}

    std::string_view Name() const override { return passname::COMPOSITE; }
    void Setup(PassBuilder& builder, const Inputs& in) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    std::string m_output; ///< 合成後のカラーを書き込む描画ターゲットの論理名。
};
FBZZ_DECLARE_PASS_WITH(CompositePass, FBZZ_GRAPHICS_API);

/// @brief TAA — 毎フレーム小さくずらして描いた画像を、過去の履歴と混ぜて輪郭のちらつきを抑える。
/// @note RenderPassWith で書いたパス。速度バッファ・位相履歴をグラフが持つかをコンストラクターの引数に持つので、Plan を持たず (計画は省かれず) 毎フレーム Setup が呼ばれる。
/// @note ビューごとの TAA の履歴は Inputs の `RenderViewResources& view` から読み書きする (パスは別に借用を持たない)。
class FBZZ_GRAPHICS_API TaaPass final : public RenderPassWith<TaaPass> {
public:
    /// @brief 申告 (Setup) と記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・カメラ・申告した資源の取得。
        const RenderViewLayout& layout; ///< 内部解像度とジッター量。
        const RenderPassInputs& passInputs; ///< フレーム番号 (履歴の位相) とシーンの入力 (静止の証明)。
        const RenderCullingState& culling; ///< カリング設定 (静止の証明の照合キー)。
        const RenderScreenSpaceState& screenSpace; ///< TAA を使うか (taaActive)・外部の反射解決の計画。
        const RenderPlanSettings& plan; ///< 描画パイプラインと表示モード (GBuffer を読むか・静止の証明)。
        const GeometrySettings& geometry; ///< 描画方式 (静止の証明の照合キー)。
        const TAASettings& taa; ///< TAA の設定 (feedback)。
        const LUTColorGradingSettings& lutColorGrading; ///< LUT カラーグレーディングの設定 (履歴を混ぜた後も同じ色調整を掛けるか)。
        const CommonRenderResources& common; ///< カメラの定数バッファ。
        const PostProcessResources& postProcessResources; ///< TAA のシェーダー・パイプライン状態・LUT・ポストプロセス定数バッファ。
        const ClusterLightResources& clusterLightResources; ///< クラスタライティングの定数バッファ。
        RenderViewResources& view; ///< ビュー別の TAA の履歴 (書き換える)・拡張グラフィックス定数バッファ・粒子の反応マスク。
    };

    /// @param[in] readsVelocity このビューのグラフが速度バッファを生成するか。
    /// @param[in] phaseHistoryRegistered 全位相分のカラー履歴がグラフに登録されたか。
    TaaPass(bool readsVelocity, bool phaseHistoryRegistered)
        : m_readsVelocity(readsVelocity), m_phaseHistoryRegistered(phaseHistoryRegistered) {}

    std::string_view Name() const override { return "TAA"; }
    void Setup(PassBuilder& builder, const Inputs& in) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    bool m_readsVelocity; ///< このビューに速度バッファを書くパスが登録されるか。
    bool m_phaseHistoryRegistered; ///< 全位相分のカラー履歴を依存関係として使えるか。
};
FBZZ_DECLARE_PASS_WITH(TaaPass, FBZZ_GRAPHICS_API);

/// @brief 内部解像度で仕上がったチェーンの出力を、出力先の実寸へ拡大 (または縮小) して写す。
/// @note 等倍のフレームでは登録されない (チェーンが出力先へ直接書き終えている)。Plan を持たず毎フレーム Setup が呼ばれる。
class UpscalePass final : public RenderPassWith<UpscalePass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・出力先。
        const RenderViewLayout& layout; ///< 内部解像度・出力解像度・チェーンの出力先。
        const CommonRenderResources& common; ///< ただのコピーのシェーダーとポストプロセス用のパイプライン状態。
        const PostProcessResources& postProcessResources; ///< 拡大・縮小のシェーダーとポストプロセス定数バッファ。
    };

    std::string_view Name() const override { return "Upscale"; }
    void Setup(PassBuilder& builder) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(UpscalePass, FBZZ_GRAPHICS_API);

/// @brief LDR の最新画像を FXAA または等倍コピーでチェーンの終端へ書く。
class PostProcessOutputPass final : public RenderPassWith<PostProcessOutputPass> {
public:
    enum class Filter { FXAA, COPY };

    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録。
        const RenderViewLayout& layout; ///< 内部解像度。
        const CommonRenderResources& common; ///< ただのコピーのシェーダーとポストプロセス用のパイプライン状態。
        const PostProcessResources& postProcessResources; ///< FXAA のシェーダーとポストプロセス定数バッファ。
    };

    /// @param[in] input チェーンで一つ前の描画結果の論理名。
    /// @param[in] output チェーン終端の論理名。
    /// @param[in] filter 終端へ転写する際に使う画素フィルター。
    PostProcessOutputPass(std::string_view input, std::string_view output, Filter filter)
        : m_input(input), m_output(output), m_filter(filter) {}

    std::string_view Name() const override { return m_filter == Filter::FXAA ? "FXAA" : "TAA_Blit"; }
    void Setup(PassBuilder& builder) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    std::string m_input; ///< 読み取る最新 LDR の論理名。
    std::string m_output; ///< 書き込み先の論理名。
    Filter m_filter; ///< 転写に使うフィルター。
};
FBZZ_DECLARE_PASS_WITH(PostProcessOutputPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
