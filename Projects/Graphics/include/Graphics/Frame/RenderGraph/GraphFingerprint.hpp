/// @file    GraphFingerprint.hpp
/// @brief   描画グラフの構成 (資源・出力・パスの申告) を 1 つの値へ畳む FNV-1a の累積器。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#pragma once
#include <Graphics/Api.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphAccess.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace fbzz::renderer {

/// @brief 描画グラフの計画を使い回してよいかを決める鍵を組み立てる FNV-1a の累積器。
/// @note 前フレームと値が同じなら構成は同じと見なし、RenderPipeline は依存の解析 (Plan) を省く。
/// @note 混ぜ忘れた項目は «変わっても同じ鍵» になり、古い実行順を使い回す。実際に colorCount / withDepth が抜けていた。
/// @note 項目を足したら RenderPipelineTests に «その項目だけ変えた 2 つが異なる» を足すこと。
/// @note 確保を伴わない。毎フレーム全パスぶん回るため。
class GraphFingerprint {
public:
    /// @brief 資源 1 つの名前と記述を混ぜる。
    /// @param[in] name 資源の論理名。
    /// @param[in] desc 寸法・形式だけでなく実体の «形» を決める項目もすべて混ぜる。
    FBZZ_GRAPHICS_API void MixResource(std::string_view name, const RenderGraphResourceDesc& desc);
    /// @brief 最終出力の名前 (または方針を表す文字列) を混ぜる。
    FBZZ_GRAPHICS_API void MixOutput(std::string_view name);
    /// @brief パス 1 つの申告を混ぜる。HashPass と MixPassHash を続けて呼ぶのと同じ。
    FBZZ_GRAPHICS_API void MixPass(std::string_view name, bool allowCulling,
                                   const std::vector<RenderResourceAccess>& accesses,
                                   GraphQueue queue = GraphQueue::GRAPHICS);
    /// @brief 1 つのパスの申告 (名前・カリング可否・accesses・望むキュー) だけを畳んだ値を返す。累積器の途中の値には依存しない。
    /// @note 計画の省略で «前フレームと同じ申告» のパスは、この値を覚えておき MixPassHash で混ぜるだけにする (文字列を毎フレーム混ぜ直さない)。
    [[nodiscard]] FBZZ_GRAPHICS_API static uint64_t HashPass(std::string_view name, bool allowCulling,
                                                             const std::vector<RenderResourceAccess>& accesses,
                                                             GraphQueue queue = GraphQueue::GRAPHICS);
    /// @brief HashPass で求めた値を、パスの並びの 1 要素として混ぜる。
    FBZZ_GRAPHICS_API void MixPassHash(uint64_t passHash);

    /// @return ここまでに混ぜた値。
    [[nodiscard]] uint64_t Value() const { return m_value; }

private:
    FBZZ_GRAPHICS_API void MixBytes(const void* data, size_t size);
    /// @note 末尾に区切りを足す。"ab"+"c" と "a"+"bc" を別の鍵にするため。
    FBZZ_GRAPHICS_API void MixString(std::string_view text);

    uint64_t m_value = ::fbzz::util::FNV1A_64_OFFSET_BASIS; ///< 資源・出力・パス宣言を混ぜた FNV-1a の累積値。
};

} // namespace fbzz::renderer
