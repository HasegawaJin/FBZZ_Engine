/// @file    OwnedImGuiDrawData.hpp
/// @brief   描画スレッドへ渡す ImGui 描画データの所有コピーと、その再利用プール。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <atomic>
#include <cstddef>
#include <cstring>
#include <memory>
#include <type_traits>
#include <vector>
#include <imgui.h>

namespace fbzz::renderer {

/// @brief ImDrawList の削除子。ImGui のメモリ確保器へ返す。
struct ImGuiDrawListDeleter {
    void operator()(ImDrawList* list) const
    {
        if (!list) {
            return;
        }
        list->~ImDrawList();
        ImGui::MemFree(list);
    }
};

/// @brief 1 ビューポート分の ImDrawData を生産側のコンテキストから複製して所有する。
/// @note 動的 texture 更新を同期済みにしてから数値 ID を固定し、次の UI フレームの atlas を参照しない。
/// @note スレッド親和性: Copy は生産側スレッドが行い、複製後は描画スレッドだけが読む。完了は completed で描画スレッドが知らせ、再利用は AcquireGuiSnapshot が参照数で判定する。
/// @see https://github.com/ocornut/imgui/blob/v1.92.8/imgui.h ImDrawData::Textures and ImDrawList::CloneOutput.
struct OwnedImGuiDrawData {
    /// @note Backend userdata is borrowed from the native viewport; only the backend destroys it after queued rendering completes.
    /// @see https://github.com/ocornut/imgui/blob/v1.92.8/imgui.h ImGuiViewport destructor requires both backend userdata pointers to be null.
    ~OwnedImGuiDrawData()
    {
        viewport.PlatformUserData = nullptr;
        viewport.RendererUserData = nullptr;
    }

    /// @brief source の描画リスト・頂点・インデックスを複製する。既存の容量は再利用する。
    /// @param[in] source 複製元の描画データ。生産側のコンテキストのもの。
    void Copy(const ImDrawData& source);

    ImDrawData data; ///< 複製した描画データ。描画スレッドへ渡す。
    ImGuiViewport viewport; ///< data の OwnerViewport が指すビューポートの複製。
    std::vector<std::unique_ptr<ImDrawList, ImGuiDrawListDeleter>> lists; ///< 複製した描画リスト。data.CmdLists が指す。
    std::atomic<bool> completed{false}; ///< 描画スレッドが描画を終えたか。
private:
    template<typename T>
    static void CopyBuffer(ImVector<T>& target, const ImVector<T>& source)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        // ImVector の代入は既存容量を破棄するため、resize とバイトコピーで完了済みバッファを再利用する。
        target.resize(source.Size);
        if (source.Size > 0) {
            std::memcpy(target.Data, source.Data, static_cast<size_t>(source.Size) * sizeof(T));
        }
    }
};

/// @brief 追加ウィンドウ全部の描画データ。
struct OwnedImGuiPlatformFrame {
    std::vector<std::unique_ptr<OwnedImGuiDrawData>> viewports; ///< 複製済みの各ウィンドウの描画データ。容量は再利用する。
    size_t count = 0; ///< このフレームで使うウィンドウ数。
    std::atomic<bool> completed{false}; ///< 描画スレッドが描画を終えたか。
};

/// @note pool の参照だけになった入力は worker が処理・破棄を完了しているため、producer が安全に再利用できる。
template<typename T>
std::shared_ptr<T> AcquireGuiSnapshot(std::vector<std::shared_ptr<T>>& pool)
{
    for (const auto& snapshot : pool) {
        if (snapshot.use_count() == 1) {
            // 参照数は寿命だけを表す。worker の最終アクセスとは release/acquire で同期する。
            static_cast<void>(snapshot->completed.exchange(false, std::memory_order_acq_rel));
            return snapshot;
        }
    }
    auto snapshot = std::make_shared<T>();
    pool.push_back(snapshot);
    return snapshot;
}

} // namespace fbzz::renderer
