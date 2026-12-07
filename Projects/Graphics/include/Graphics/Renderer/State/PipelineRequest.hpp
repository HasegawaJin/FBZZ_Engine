/// @file    PipelineRequest.hpp
/// @brief   描画パイプライン (PSO) の事前要求と、パスが要求を集める窓口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 要求はパスの準備段階 (IRenderPass::RequestPipelines) で集め、フレームの切れ目で一括して作る。
/// @note 描画の記録中 (Execute) は作らず、作成済みの PSO を探すだけにする。流れは Docs/design/graphics-library.md。
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>

#include <cstddef>
#include <cstdint>
#include <unordered_set>
#include <vector>

namespace fbzz::renderer {

/// @brief 1 つの PSO を作るために要る入力。描画命令が最終的に引く PSO と同じ鍵を、描画先ごとに表す。
struct PipelineRequest {
    ResourceHandle<ShaderTag> shader; ///< 頂点・ピクセル (またはメッシュ) シェーダーを持つ資源。
    ResourceHandle<PipelineStateTag> pipelineState; ///< ラスタライザー・ブレンド・深度の記述を持つ資源。
    PrimitiveTopology topology = PrimitiveTopology::TRIANGLE_LIST; ///< 描画命令が使う頂点列の組み立て方式。
    ResourceHandle<RenderTargetTag> target; ///< 描画先。無効ならバックバッファ。形式・枚数・深度の向きはここから決まる。
    bool meshShader = false; ///< メッシュシェーダー経路の PSO か。

    bool operator==(const PipelineRequest&) const = default;
};

/// @brief PipelineRequest を unordered_set に入れるためのハッシュ。
struct PipelineRequestHash {
    [[nodiscard]] FBZZ_GRAPHICS_API size_t operator()(const PipelineRequest& request) const;
};

/// @brief パスが PSO の要求を出す窓口。同じ要求を 1 つにまとめ、出された順を保つ。
/// @note 描画スレッドへは持ち主 (RenderPipeline) が Requests() を送る。パスは renderer を直接触らない。
class PipelineRequestSink {
public:
    /// @brief 要求を 1 つ登録する。無効なシェーダーまたは PSO 記述を持つ要求は捨てる。
    /// @param[in] request 追加する要求。同じ内容が登録済みなら何もしない。
    /// @return 新しく登録したら true。重複や無効な要求は false。
    FBZZ_GRAPHICS_API bool Add(const PipelineRequest& request);

    /// @return 登録順に並べた重複のない要求。
    [[nodiscard]] const std::vector<PipelineRequest>& Requests() const { return m_requests; }

    /// @brief 登録を空にする。確保済みの容量は残す。
    FBZZ_GRAPHICS_API void Clear();

private:
    std::vector<PipelineRequest> m_requests; ///< 登録順の要求。
    std::unordered_set<PipelineRequest, PipelineRequestHash> m_seen; ///< 重複の判定に使う登録済みの集合。
};

} // namespace fbzz::renderer
