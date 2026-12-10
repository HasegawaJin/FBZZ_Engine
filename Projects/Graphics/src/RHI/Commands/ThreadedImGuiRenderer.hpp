/// @file    ThreadedImGuiRenderer.hpp
/// @brief   ImGui の描画を、生産側での複製と描画スレッドへの記録・同期に分けて実デバイスの IImGuiRenderer へ渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "ImGuiContextScope.hpp"
#include "OwnedImGuiDrawData.hpp"
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>
#include <imgui.h>

namespace fbzz::renderer {
class RenderCommandTransport;
class ResourceManager;

/// @brief 生産側の ImGui コンテキストと、描画スレッドが使う別コンテキストの間で、描画データを所有コピーして渡す IImGuiRenderer。
/// @note 責務: 描画側 ImGui コンテキストの作成・破棄、追加ウィンドウのコールバックの差し替え、描画データの複製と記録、
///       テクスチャ ID の保持。コマンドの受け渡し自体は RenderCommandTransport に任せる。
/// @note スレッド親和性: ImGui の公開入口は生産側 (UI) スレッドから呼ぶ。m_native の GPU 側の呼び出しと m_renderContext の操作は
///       RenderCommandTransport 経由で描画スレッドが行う。プラットフォームウィンドウのコールバックは、全スレッド共通で mutex が守る持ち主表から、現在の ImGui コンテキストで自分を引く。
/// @note 所有: 実デバイスの IImGuiRenderer と描画側コンテキストを単独所有する。transport は借用で、このオブジェクトより長く生きること。
class ThreadedImGuiRenderer final : public IImGuiRenderer {
public:
    /// @param[in] transport 記録・同期の入口。借用する。
    /// @param[in] native 実デバイスの IImGuiRenderer。所有を受け取る。
    ThreadedImGuiRenderer(RenderCommandTransport& transport, std::unique_ptr<IImGuiRenderer> native);
    ~ThreadedImGuiRenderer() override;

    void ImGuiInit(void* window) override;
    void ImGuiShutdown() override;
    void ImGuiNewFrame() override;
    void ImGuiRenderDrawData() override;
    void ImGuiRenderPlatformWindows() override;
    void* GetImTextureID(ResourceHandle<RenderTargetTag> handle, ResourceManager& resources, int slot) override;
    void* GetImTextureID(ResourceHandle<TextureTag> handle, ResourceManager& resources) override;

private:
    /// @brief ImGui コンテキストから、このオブジェクトを引く表へ登録する。表は全スレッド共通で mutex が守る。
    /// @param[in] context 生産側 (UI) の ImGui コンテキスト。
    /// @param[in] owner コンテキストの持ち主。
    static void RegisterPlatformOwner(ImGuiContext* context, ThreadedImGuiRenderer* owner);
    /// @brief 表から外す。登録したスレッドと別のスレッドから呼んでもよい。
    /// @param[in] context 外すコンテキスト。
    static void UnregisterPlatformOwner(ImGuiContext* context);
    /// @brief 現在の ImGui コンテキストの持ち主。登録がなければ assert で止める。
    static ThreadedImGuiRenderer& PlatformOwner();
    /// @note native viewport の RendererUserData は snapshot が参照する。作成・破棄・Resize だけ worker 完了を待つ。
    /// @see https://github.com/ocornut/imgui/blob/v1.92.8/imgui.h ImGuiPlatformIO renderer lifecycle callbacks.
    static void CreatePlatformWindow(ImGuiViewport* viewport);
    static void DestroyPlatformWindow(ImGuiViewport* viewport);
    static void ResizePlatformWindow(ImGuiViewport* viewport, ImVec2 size);

    /// @brief 描画スレッドで解決済みのテクスチャ ID を引くキー。
    struct TextureKey {
        const ResourceManager* resources; ///< テクスチャの解決元。
        uint32_t id; ///< ハンドルの添字。
        uint32_t generation; ///< ハンドルの世代。
        int slot; ///< 描画先の添字。テクスチャでは 0。
        bool target; ///< 描画先のハンドルなら true。
        /// @brief 全項目が等しいかを比較する。
        bool operator==(const TextureKey&) const = default;
    };
    struct TextureKeyHash {
        size_t operator()(const TextureKey& key) const;
    };

    RenderCommandTransport& m_transport; ///< 記録・同期の入口。借用。
    std::unique_ptr<IImGuiRenderer> m_native; ///< 実デバイスの IImGuiRenderer。
    std::unordered_map<TextureKey, void*, TextureKeyHash> m_textureIds; ///< 解決済みのテクスチャ ID。
    std::vector<std::shared_ptr<OwnedImGuiDrawData>> m_drawDataPool; ///< メインウィンドウの描画データの再利用プール。
    std::vector<std::shared_ptr<OwnedImGuiPlatformFrame>> m_platformDataPool; ///< 追加ウィンドウの描画データの再利用プール。
    void (*m_createWindow)(ImGuiViewport*) = nullptr; ///< 差し替え前の Renderer_CreateWindow。
    void (*m_destroyWindow)(ImGuiViewport*) = nullptr; ///< 差し替え前の Renderer_DestroyWindow。
    void (*m_resizeWindow)(ImGuiViewport*, ImVec2) = nullptr; ///< 差し替え前の Renderer_SetWindowSize。
    void (*m_renderWindow)(ImGuiViewport*, void*) = nullptr; ///< 差し替え前の Renderer_RenderWindow。
    void (*m_swapBuffers)(ImGuiViewport*, void*) = nullptr; ///< 差し替え前の Renderer_SwapBuffers。
    ImGuiContext* m_frontendContext = nullptr; ///< 生産側 (UI) の ImGui コンテキスト。
    std::unique_ptr<ImGuiContext, ImGuiContextDeleter> m_renderContext; ///< 描画スレッドが使う ImGui コンテキスト。
    bool m_initialized = false; ///< ImGuiInit 済みか。
};

} // namespace fbzz::renderer
