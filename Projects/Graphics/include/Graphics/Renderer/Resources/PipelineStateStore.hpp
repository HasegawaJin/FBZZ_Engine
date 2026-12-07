/// @file    PipelineStateStore.hpp
/// @brief   パイプライン状態 (PSO) の窓口: 生成して登録簿のプールへ載せる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ResourceManager が 1 つだけ持ち、`resources.Pipelines()` で引く。解決と返却 (Get / Release) は登録簿にある。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>

namespace fbzz::renderer {

class ResourceManager;
class ResourceRegistry;

/// @brief パイプライン状態を生成する窓口。
class PipelineStateStore {
public:
    /// @param[in] manager この窓口を持つ ResourceManager。構築中でもよい。
    FBZZ_GRAPHICS_API explicit PipelineStateStore(ResourceManager& manager);
    PipelineStateStore(const PipelineStateStore&) = delete;
    PipelineStateStore& operator=(const PipelineStateStore&) = delete;

    /// @brief desc の状態の束から PSO を作る。
    /// @param[in] desc ラスタライザ・ブレンド・深度などの状態。
    /// @return PSO のハンドル。バックエンドが作れなければ無効ハンドル。
    FBZZ_GRAPHICS_API ResourceHandle<PipelineStateTag> Create(const PipelineStateDesc& desc,
                                                              Where where = Where::current());

private:
    ResourceRegistry& m_registry; ///< PSO のプールと renderer を持つ登録簿。
};

} // namespace fbzz::renderer
