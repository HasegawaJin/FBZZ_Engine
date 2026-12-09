/// @file    RenderPipeline.hpp
/// @brief   Engine 拡張パスを Graphics パイプラインへ登録するアダプター。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Engine/Rendering/Passes/IRenderPass.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <type_traits>
#include <utility>

namespace fbzz::scene {

/// @brief ひとつのビューへパスを登録し、ビューの終了時にフレーム固有の参照を破棄する。
class RenderPipeline final {
    template<typename T>
    class HostPass final : public renderer::IRenderPass {
    public:
        template<typename... Args>
        HostPass(const RenderViewInputs& context, Args&&... args)
            : m_context(context), m_pass(std::forward<Args>(args)...) {}

        /// @brief Scene パスの名前をそのまま返す。
        std::string_view Name() const override { return m_pass.Name(); }
        /// @brief Scene パスのカリング可否をそのまま返す。
        bool AllowCulling() const override { return m_pass.AllowCulling(); }
        /// @brief Graphics 側の文脈は使わず、結び付けた Scene 文脈で有効判定する。
        bool IsEnabled(const renderer::RenderViewInputs&) const override { return m_pass.IsEnabled(m_context); }

        /// @brief Graphics 側の文脈を捨て、結び付けた Scene 文脈で Setup を呼ぶ。
        /// @param[in,out] builder 読み書きの申告先。
        void Setup(renderer::PassBuilder& builder, const renderer::RenderViewInputs&) const override
        {
            m_pass.Setup(builder, m_context);
        }

        /// @brief Graphics 側の入力は捨て、結び付けた Scene 入力で Execute を呼ぶ。出力は Graphics 側から受け取ったものをそのまま渡す。
        /// @param[in,out] resources 申告済みの資源の窓口。
        /// @param[in,out] out パスの出力の書き込み先。
        void Execute(renderer::PassResources& resources, const renderer::RenderViewInputs&, renderer::RenderPassOutputs& out) override
        {
            m_pass.Execute(resources, m_context, out);
        }

    private:
        const RenderViewInputs& m_context; ///< このビューの登録から実行完了まで有効な Scene 文脈。
        T m_pass; ///< Scene 側の描画処理を所有する。
    };

public:
    /// @param[in,out] pipeline ビューが所有するパイプライン。Plan と描画先のキャッシュを保持する。
    /// @param[in,out] context 登録したパスが使う文脈。この登録スコープより長く生存すること。
    RenderPipeline(renderer::RenderPipeline& pipeline, const RenderViewInputs& context)
        : m_pipeline(pipeline), m_context(context) {}
    FBZZ_ENGINE_API ~RenderPipeline();
    RenderPipeline(const RenderPipeline&) = delete;
    RenderPipeline& operator=(const RenderPipeline&) = delete;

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
    /// @param[in] name グラフ上のパス名。
    /// @param[in] accesses 読み書きする資源の宣言。
    /// @param[in] execute 描画を記録する呼び出し可能オブジェクト。
    /// @param[in] allowCulling false なら出力に届かなくてもカリングしない。
    template<typename Fn>
    void AddRawPass(std::string_view name, std::vector<renderer::RenderResourceAccess> accesses,
                    Fn&& execute, bool allowCulling = true)
    {
        m_pipeline.AddRawPass(name, std::move(accesses), std::forward<Fn>(execute), allowCulling);
    }

    /// @brief 読む資源名と書く資源名の一覧で申告する形の AddRawPass。
    /// @param[in] name グラフ上のパス名。
    /// @param[in] reads 読む資源名。
    /// @param[in] writes 書く資源名。
    /// @param[in] execute 描画を記録する呼び出し可能オブジェクト。
    /// @param[in] allowCulling false なら出力に届かなくてもカリングしない。
    template<typename Fn>
    void AddRawPass(std::string_view name, std::initializer_list<std::string_view> reads,
                    std::initializer_list<std::string_view> writes, Fn&& execute, bool allowCulling = true)
    {
        m_pipeline.AddRawPass(name, reads, writes, std::forward<Fn>(execute), allowCulling);
    }

private:
    renderer::RenderPipeline& m_pipeline; ///< ビューの永続パイプライン。登録したパスのみスコープ終了時に破棄する。
    const RenderViewInputs& m_context; ///< このビューでスクリプトと描画パスが参照する文脈。
};

} // namespace fbzz::scene
