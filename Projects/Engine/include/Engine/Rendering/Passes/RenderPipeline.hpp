/// @file    RenderPipeline.hpp
/// @brief   Engine 拡張パスを Graphics パイプラインへ登録する窓口。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Rendering/Passes/IRenderPass.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <type_traits>
#include <utility>

namespace fbzz::scene {

/// @brief ひとつのビューへパスを登録し、ビューの終了時にフレーム固有の参照を破棄する。
class RenderPipeline final {
public:
    /// @param[in,out] pipeline ビューが所有するパイプライン。Plan と描画先のキャッシュを保持する。
    /// @param[in] context 登録したパスが使う入力。この登録スコープより長く生存すること。
    RenderPipeline(renderer::RenderPipeline& pipeline, const RenderViewInputs& context)
        : m_pipeline(pipeline), m_context(context) {}
    FBZZ_ENGINE_API ~RenderPipeline();
    RenderPipeline(const RenderPipeline&) = delete;
    RenderPipeline& operator=(const RenderPipeline&) = delete;

    /// @brief パスを登録する。Scene のパスには、このビューの Scene の入力を結び付ける。
    template<typename T, typename... Args>
    void AddPass(Args&&... args)
    {
        T& pass = m_pipeline.AddPass<T>(std::forward<Args>(args)...);
        if constexpr (std::is_base_of_v<IRenderPass, T>) {
            pass.BindScene(m_context);
        }
    }

private:
    renderer::RenderPipeline& m_pipeline; ///< ビューの永続パイプライン。登録したパスのみスコープ終了時に破棄する。
    const RenderViewInputs& m_context; ///< このビューでスクリプトと描画パスが参照する入力。
};

} // namespace fbzz::scene
