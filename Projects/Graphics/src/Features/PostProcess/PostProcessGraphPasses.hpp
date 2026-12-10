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

class CompositePass final : public IRenderPass {
public:
    explicit CompositePass(std::string_view output) : m_output(output) {}

    std::string_view Name() const override { return passname::COMPOSITE; }
    void Setup(PassBuilder& builder, const RenderViewInputs& context) const override;
    void Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&) override;

private:
    std::string m_output; ///< 合成後のカラーを書き込む描画ターゲットの論理名。
};

class FBZZ_GRAPHICS_API TaaPass final : public IRenderPass {
public:
    /// @param[in,out] view このパスの実行完了まで生存し、履歴を保持するビュー。
    /// @param[in] readsVelocity このビューのグラフが速度バッファを生成するか。
    /// @param[in] phaseHistoryRegistered 全位相分のカラー履歴がグラフに登録されたか。
    TaaPass(RenderViewResources& view, bool readsVelocity, bool phaseHistoryRegistered)
        : m_view(view), m_readsVelocity(readsVelocity), m_phaseHistoryRegistered(phaseHistoryRegistered) {}

    std::string_view Name() const override { return "TAA"; }
    void Setup(PassBuilder& builder, const RenderViewInputs& context) const override;
    void Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&) override;

private:
    RenderViewResources& m_view; ///< ビュー別の TAA 履歴を借用する。
    bool m_readsVelocity; ///< このビューに速度バッファを書くパスが登録されるか。
    bool m_phaseHistoryRegistered; ///< 全位相分のカラー履歴を依存関係として使えるか。
};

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
