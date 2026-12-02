/// @file    RenderPipeline.hpp
/// @brief   Engine 拡張パスを Graphics パイプラインへ登録するアダプター。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Graphics/Pipeline/RenderPipeline.hpp>
#include <Graphics/Pipeline/View/AuxiliaryViews.hpp>
#include <Graphics/RayTracing/RayTracingPipeline.hpp>
#include <Engine/Rendering/Passes/IRenderPass.hpp>
#include <Engine/Rendering/Passes/RenderPassContext.hpp>
#include <type_traits>
#include <utility>

namespace fbzz::scene {

/// @brief ひとつのビューへパスを登録し、ビューの終了時にフレーム固有の参照を破棄する。
class RenderPipeline final {
    template<typename T>
    class HostPass final : public renderer::IRenderPass {
    public:
        template<typename... Args>
        HostPass(RenderPassContext& context, Args&&... args)
            : m_context(context), m_pass(std::forward<Args>(args)...) {}

        std::string_view Name() const override { return m_pass.Name(); }
        bool AllowCulling() const override { return m_pass.AllowCulling(); }
        bool IsEnabled(const renderer::RenderPassContext&) const override { return m_pass.IsEnabled(m_context); }

        void Setup(renderer::PassBuilder& builder, const renderer::RenderPassContext&) const override
        {
            m_pass.Setup(builder, m_context);
        }

        void Execute(renderer::PassResources& resources, renderer::RenderPassContext&) override
        {
            m_pass.Execute(resources, m_context);
        }

    private:
        RenderPassContext& m_context; ///< このビューの登録から実行完了まで有効な Scene 文脈。
        T m_pass; ///< Scene 側の描画処理を所有する。
    };

public:
    /// @param[in,out] pipeline ビューが所有するパイプライン。Plan と描画先のキャッシュを保持する。
    /// @param[in,out] context 登録したパスが使う文脈。この登録スコープより長く生存すること。
    RenderPipeline(renderer::RenderPipeline& pipeline, RenderPassContext& context)
        : m_pipeline(pipeline), m_context(context) {}
    FBZZ_ENGINE_API ~RenderPipeline();
    RenderPipeline(const RenderPipeline&) = delete;
    RenderPipeline& operator=(const RenderPipeline&) = delete;

    /// @brief 登録中のビューで、レイ照会を行うパスに共有 Ray Scene を用意する。
    /// @pre Raster で使う場合は、シーン抽出の前に RenderSettings::projectRayQueryInputs を有効にする。
    /// @return このビューのグラフの実行終了まで参照できる準備状態。最初の要求だけがシーンを準備する。
    [[nodiscard]] FBZZ_ENGINE_API const renderer::ProjectRayQueryScene& RequestRayQueryScene();

    /// @brief このビューの Scene 抽出結果を使い、複数の補助ビューを同じパスに登録する。
    [[nodiscard]] bool AddAuxiliaryViews(std::string name, std::vector<renderer::AuxiliaryRenderView> views,
        const renderer::AtmosphereCB& atmosphere)
    {
        return renderer::AddAuxiliaryViewPass(m_pipeline, m_context.resources,
            std::move(name), std::move(views), atmosphere);
    }

    /// @brief Graphics パスは直接登録し、Scene パスには現在のビューの文脈を結び付ける。
    template<typename T, typename... Args>
    void AddPass(Args&&... args)
    {
        if constexpr (std::is_base_of_v<renderer::IRenderPass, T>) {
            m_pipeline.AddPass<T>(std::forward<Args>(args)...);
        } else {
            m_pipeline.AddPass<HostPass<T>>(m_context, std::forward<Args>(args)...);
        }
    }

    /// @brief 動的な名前と資源宣言を使う拡張パスを登録する。
    template<typename Fn>
    void AddRawPass(std::string_view name, std::vector<renderer::RenderResourceAccess> accesses,
                    Fn&& execute, bool allowCulling = true)
    {
        m_pipeline.AddRawPass(name, std::move(accesses), std::forward<Fn>(execute), allowCulling);
    }

    template<typename Fn>
    void AddRawPass(std::string_view name, std::initializer_list<std::string_view> reads,
                    std::initializer_list<std::string_view> writes, Fn&& execute, bool allowCulling = true)
    {
        m_pipeline.AddRawPass(name, reads, writes, std::forward<Fn>(execute), allowCulling);
    }

private:
    renderer::RenderPipeline& m_pipeline; ///< ビューの永続パイプライン。登録したパスのみスコープ終了時に破棄する。
    RenderPassContext& m_context; ///< このビューでスクリプトと描画パスが参照する文脈。
    renderer::ProjectRayQueryScene m_rayQueryScene; ///< 当該ビューに登録したパス間で共有する照会シーン。
};

} // namespace fbzz::scene
