/// @file    PostProcessGraphPasses.hpp
/// @brief   ビューのポスト処理チェーンを RenderGraph に登録する型付きパス。
/// @author  Hasegawa Jin
/// @date    2026-11-28
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <cstdint>
#include <string>

namespace fbzz::renderer {

struct RenderViewResources;

/// @brief 全画面三角形で描くポストプロセスの PSO を要求する。PSO の記述は共通の postprocPSO を使う。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] context ハンドルを持つ文脈。
/// @param[in] shader 描画に使うシェーダー。無効なら何もしない。
/// @param[in] target 描画先。無効ならバックバッファ。
void RequestFullscreenPipeline(PipelineRequestSink& sink, const RenderViewInputs& context,
                               ResourceHandle<ShaderTag> shader, ResourceHandle<RenderTargetTag> target);

/// @return 指定した TAA サンプル位相の履歴を登録・参照する論理名。
[[nodiscard]] inline std::string TaaRawHistoryName(uint32_t phase)
{
    return "TaaRawHistory" + std::to_string(phase);
}

class MotionBlurPass final : public IRenderPass {
public:
    explicit MotionBlurPass(bool readsVelocity) : m_readsVelocity(readsVelocity) {}

    std::string_view Name() const override { return "MotionBlur"; }
    void Setup(PassBuilder& builder, const RenderViewInputs& context) const override;
    void Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&) override;

private:
    bool m_readsVelocity; ///< このビューに速度バッファを書くパスが登録されるか。
};

class CompositePass final : public IRenderPass {
public:
    explicit CompositePass(std::string_view output) : m_output(output) {}

    std::string_view Name() const override { return passname::COMPOSITE; }
    void Setup(PassBuilder& builder, const RenderViewInputs& context) const override;
    void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& context) const override;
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
    void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& context) const override;
    void Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&) override;

private:
    RenderViewResources& m_view; ///< ビュー別の TAA 履歴を借用する。
    bool m_readsVelocity; ///< このビューに速度バッファを書くパスが登録されるか。
    bool m_phaseHistoryRegistered; ///< 全位相分のカラー履歴を依存関係として使えるか。
};

class UpscalePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "Upscale"; }
    void Setup(PassBuilder& builder, const RenderViewInputs& context) const override;
    void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& context) const override;
    void Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&) override;
};

/// @brief LDR の最新画像を FXAA または等倍コピーでチェーンの終端へ書く。
class PostProcessOutputPass final : public IRenderPass {
public:
    enum class Filter { FXAA, COPY };

    /// @param[in] input チェーンで一つ前の描画結果の論理名。
    /// @param[in] output チェーン終端の論理名。
    /// @param[in] filter 終端へ転写する際に使う画素フィルター。
    PostProcessOutputPass(std::string_view input, std::string_view output, Filter filter)
        : m_input(input), m_output(output), m_filter(filter) {}

    std::string_view Name() const override { return m_filter == Filter::FXAA ? "FXAA" : "TAA_Blit"; }
    void Setup(PassBuilder& builder, const RenderViewInputs& context) const override;
    void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& context) const override;
    void Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&) override;

private:
    std::string m_input; ///< 読み取る最新 LDR の論理名。
    std::string m_output; ///< 書き込み先の論理名。
    Filter m_filter; ///< 転写に使うフィルター。
};

} // namespace fbzz::renderer
