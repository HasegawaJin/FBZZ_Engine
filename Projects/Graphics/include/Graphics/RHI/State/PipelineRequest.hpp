/// @file    PipelineRequest.hpp
/// @brief   描画パイプライン (PSO) の事前要求と、パスが要求を集める窓口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 要求はパスの準備段階 (IRenderPass::RequestPipelines) で集め、フレームの切れ目で一括して作る。
/// @note 描画の記録中 (Execute) は作らず、作成済みの PSO を探すだけにする。流れは Docs/design/graphics-library.md。
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_set>
#include <vector>

namespace fbzz::renderer {

/// @brief PSO が前提にする描画先の構成。描画先の資源が無くても要求できるよう、資源を引かず値で表す。
/// @note 深度の形式は固定 (ステンシル無しは D32_FLOAT、ありは D32_FLOAT_S8X24_UINT) なので withStencil だけを持つ。
/// @note 各色面の形式は先頭の面だけが PSO の鍵になる (MRT の各面は同じ形式でなければ束縛できない)。
struct PipelineTargetLayout {
    static constexpr uint32_t MAX_COLOR = 8; ///< 同時に束縛できる色面の最大数。

    std::array<Format, MAX_COLOR> colorFormats{}; ///< 色面ごとの形式。先頭 colorCount 個だけを使う。
    uint32_t colorCount = 1; ///< 同時に書く色面の数。0 は深度専用。
    bool reversedZ = false; ///< 深度が Reversed-Z か。MRT の色面の束縛 (深度なし) では false。
    bool withStencil = false; ///< 深度面に S8 を併設しているか。MRT の色面の束縛 (深度なし) では false。

    /// @brief 先頭 colorCount 個の形式・枚数・向き・ステンシルがすべて等しいか。未使用の面は比べない。
    [[nodiscard]] bool operator==(const PipelineTargetLayout& other) const
    {
        if (colorCount != other.colorCount || reversedZ != other.reversedZ || withStencil != other.withStencil) {
            return false;
        }
        const uint32_t used = colorCount < MAX_COLOR ? colorCount : MAX_COLOR;
        for (uint32_t index = 0; index < used; ++index) {
            if (colorFormats[index] != other.colorFormats[index]) {
                return false;
            }
        }
        return true;
    }

    /// @brief RenderTargetDesc で作る描画先と同じ構成を返す。Ensure に渡す desc をそのまま渡すと、要求と実体が食い違わない。
    /// @param[in] desc 描画先の記述。
    [[nodiscard]] static PipelineTargetLayout FromDesc(const RenderTargetDesc& desc)
    {
        PipelineTargetLayout layout;
        const uint32_t used = desc.colorCount < MAX_COLOR ? desc.colorCount : MAX_COLOR;
        layout.colorCount = used;
        for (uint32_t index = 0; index < used; ++index) {
            layout.colorFormats[index] = desc.format;
        }
        const bool hasDepth = desc.withDepth;
        layout.reversedZ = hasDepth && desc.reversedZ;
        layout.withStencil = hasDepth && desc.withStencil;
        return layout;
    }

    /// @brief 深度を束縛しない MRT (SetRenderTargetColors) の構成を返す。
    /// @param[in] format 全色面で共通の形式。
    /// @param[in] count 色面の数。
    [[nodiscard]] static PipelineTargetLayout ColorOnly(Format format, uint32_t count)
    {
        PipelineTargetLayout layout;
        layout.colorCount = count < MAX_COLOR ? count : MAX_COLOR;
        for (uint32_t index = 0; index < layout.colorCount; ++index) {
            layout.colorFormats[index] = format;
        }
        return layout;
    }
};

/// @brief 1 つの PSO を作るために要る入力。描画命令が最終的に引く PSO と同じ鍵を、描画先ごとに表す。
struct PipelineRequest {
    ResourceHandle<ShaderTag> shader; ///< 頂点・ピクセル (またはメッシュ) シェーダーを持つ資源。
    ResourceHandle<PipelineStateTag> pipelineState; ///< ラスタライザー・ブレンド・深度の記述を持つ資源。
    PrimitiveTopology topology = PrimitiveTopology::TRIANGLE_LIST; ///< 描画命令が使う頂点列の組み立て方式。
    ResourceHandle<RenderTargetTag> target; ///< 描画先。無効ならバックバッファ。layout が無いとき、形式・枚数・深度の向きはここから決まる。
    /// @note 指定があれば target より優先する。MRT の枚数が target と違う描画や、描画先がまだ無い初回フレームの要求に使う。
    /// @note 描画時の鍵 (DX12Renderer::ResolveDrawPipeline) と同じ規則で鍵を作るので、実際の束縛と一致させること。
    std::optional<PipelineTargetLayout> layout; ///< 描画先の構成の明示。無ければ target から決める。
    bool meshShader = false; ///< メッシュシェーダー経路の PSO か。

    /// @brief 全項目が等しいかを比較する。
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
