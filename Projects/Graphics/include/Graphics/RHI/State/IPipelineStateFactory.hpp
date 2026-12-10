/// @file    IPipelineStateFactory.hpp
/// @brief   パイプライン状態 (PSO の記述) の生成を表すインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer を資源の種類ごとに分けた 1 つ。生成の入口 (CreateNativePipelineState) は PipelineStateStore だけが呼べるよう非公開にしてある。
#pragma once
#include "Graphics/RHI/State/IPipelineState.hpp"
#include <memory>

namespace fbzz::renderer {

class IPipelineStateFactory {
public:
    virtual ~IPipelineStateFactory() = default;

private:
    /// @note 生成の入口は、実体を作って登録簿へ載せる PipelineStateStore だけが呼べる。
    friend class PipelineStateStore;
    friend class ThreadedRendererResources;
    friend struct RendererInterfaceProbe; ///< 表の各行がこのインターフェースの宣言であることを確かめるテスト用。

    virtual std::unique_ptr<IPipelineState> CreateNativePipelineState(const PipelineStateDesc& desc) = 0;
};

} // namespace fbzz::renderer
