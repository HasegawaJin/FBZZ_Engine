/// @file    TransientResources.hpp
/// @brief   レンダーグラフが所有する一時資源 (中間テクスチャ) の実体。計画の置き場所に従ってヒープへ置く。
/// @author  Hasegawa Jin
/// @date    2026-12-11
/// @note 1 ビューの描画グラフが 1 つ持つ。計画 (RenderGraphExecutionReport) が変わったときだけ作り直し、毎フレームは確保しない。
/// @note パスは論理名 (RenderResourceRegistry) か PassResources から実体を引く。ビューの資源 (RenderViewResources) には持たせない。
/// @note 跨フレームの履歴 (TAA・露光・フロクセル) は一時資源にしない。それらは呼び出し側が持つ取り込み資源のまま。
/// @note ヒープは 1 ビューにつき種類ごとに 1 つ。描画キューは 1 本で順に実行され、領域の切り替えは aliasing barrier で守るため、処理中のフレームごとに別のヒープは持たない。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/memory-aliasing-and-data-inheritance Memory Aliasing and Data Inheritance
#pragma once

#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>
#include <Graphics/Frame/Resources/RenderResourceRegistry.hpp>
#include <Graphics/RHI/IRenderContext.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceHeap.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::renderer {

/// @brief 1 ビューのグラフが所有する一時資源の実体とヒープ。
class TransientResources {
public:
    TransientResources() = default;
    TransientResources(const TransientResources&) = delete;
    TransientResources& operator=(const TransientResources&) = delete;
    /// @note ビューの資源を `view = {}` で初期値へ戻すときに、パイプラインごと移動される。先に Release してから移動すること。
    TransientResources(TransientResources&&) noexcept = default;
    TransientResources& operator=(TransientResources&&) noexcept = default;

    /// @brief 計画の置き場所に合わせて実体を揃える。配置 (名前・形・位置・ヒープの大きさ) が前回と同じなら何もしない。
    /// @param[in] resources 実体を作る資源管理。
    /// @param[in] report Plan の結果。lifetimes の置き場所 (heapIndex / heapOffset) と heaps を使う。
    /// @return 作り直したら true。
    /// @note 活性化の一覧 (どのパスの前にどの資源を使える状態にするか) は、配置が同じでも毎回作り直す (実行順が変わりうるため)。
    FBZZ_GRAPHICS_API bool Reconcile(ResourceManager& resources, const RenderGraphExecutionReport& report);

    /// @brief 実体を論理名へ束縛する。登録簿は毎フレーム作り直されるので、計画のあとに毎フレーム呼ぶ。
    FBZZ_GRAPHICS_API void Bind(RenderResourceRegistry& registry) const;

    /// @brief 位置 passIndex のパスの直前に、そのパスが最初に使う資源を使える状態にする (aliasing barrier)。
    /// @param[in] passIndex グラフの宣言順の添字 (RenderGraph::Execute が渡す値)。
    /// @param[in,out] commands 記録先。
    /// @param[in] resources 実体を引く資源管理。
    /// @note 領域を共有する資源は毎フレーム、共有しない資源は作った直後の 1 フレームだけ行う。
    FBZZ_GRAPHICS_API void ActivateBeforePass(size_t passIndex, IRenderContext& commands, ResourceManager& resources) const;

    /// @brief このフレームの記録が済んだことを伝える。以後、共有しない資源の活性化は省く。
    void OnFrameRecorded() { m_firstUse = false; }

    /// @brief 実体とヒープをすべて返す。以後の Reconcile は作り直しから始まる。
    FBZZ_GRAPHICS_API void Release(ResourceManager& resources);

    /// @brief 論理名の描画先を返す。無ければ無効なハンドル。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<RenderTargetTag> FindTarget(std::string_view name) const;
    /// @brief 論理名のテクスチャを返す。無ければ無効なハンドル。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<TextureTag> FindTexture(std::string_view name) const;
    /// @brief 持っている実体の数。
    [[nodiscard]] size_t Count() const { return m_items.size(); }
    /// @brief ヒープの大きさの合計 [byte]。ヒープへ置けず通常の確保に倒れた資源は含まない。
    [[nodiscard]] FBZZ_GRAPHICS_API uint64_t HeapBytes() const;

private:
    /// @brief 一時資源 1 つ。配置の鍵 (どの形をどこへ置くか) と実体のハンドル。
    struct Item {
        std::string name; ///< 論理名。
        RenderGraphResourceDesc desc; ///< 形。
        int heapIndex = -1; ///< 置いたヒープの添字。
        uint64_t offset = 0; ///< ヒープ先頭からの位置 [byte]。
        uint64_t placedBytes = 0; ///< 置いた大きさ [byte]。
        bool sharesMemory = false; ///< 領域を別の資源と共有するか。
        ResourceHandle<RenderTargetTag> target; ///< RenderTarget 種別の実体。
        ResourceHandle<TextureTag> texture; ///< Texture 種別の実体。
    };

    /// @brief 配置が前回と同じかを比べるための鍵。
    struct LayoutKey {
        std::string name; ///< 論理名。
        uint32_t kind = 0; ///< 種別。
        uint32_t width = 0; ///< 幅。
        uint32_t height = 0; ///< 高さ。
        uint32_t format = 0; ///< 画素形式。
        uint32_t colorCount = 0; ///< 色の面の数。
        uint32_t flags = 0; ///< 深度・ステンシル・反転 Z の有無。
        int heapIndex = -1; ///< ヒープの添字。
        uint64_t offset = 0; ///< 位置。
        bool operator==(const LayoutKey&) const = default;
    };

    [[nodiscard]] static std::vector<LayoutKey> MakeKeys(const RenderGraphExecutionReport& report);
    void Create(ResourceManager& resources, const RenderGraphExecutionReport& report);
    void CreateItem(ResourceManager& resources, Item& item);
    void BuildActivations(const RenderGraphExecutionReport& report);

    std::vector<std::unique_ptr<IResourceHeap>> m_heaps; ///< 種類ごとのヒープ。実体より後に手放す。
    std::vector<Item> m_items; ///< 実体。
    std::vector<LayoutKey> m_keys; ///< 今の配置の鍵。
    std::vector<uint64_t> m_heapSizes; ///< 今のヒープの大きさ (鍵の一部)。
    std::vector<std::vector<uint32_t>> m_activations; ///< パスの宣言順の添字 → そのパスの直前に活性化する m_items の添字。
    uint64_t m_owner = 0; ///< 作った資源管理の識別子。別の管理へ移ったら作り直す。
    bool m_firstUse = true; ///< 作った直後で、まだ 1 フレームも記録していないか。
};

} // namespace fbzz::renderer
