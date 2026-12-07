/// @file    ThreadedImGuiRenderer.cpp
/// @brief   ImGui の描画データを生産側で複製し、描画スレッドの記録・同期へ渡す IImGuiRenderer の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ThreadedImGuiRenderer.hpp"
#include "OwnedImGuiDrawData.hpp"
#include "RenderCommandTransport.hpp"
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <cassert>
#include <functional>
#include <utility>

namespace fbzz::renderer {
namespace {

/// @brief data に、描画スレッドへ渡せない任意のコールバック (描画状態のリセット以外) が含まれるか。
bool HasUserCallbacks(const ImDrawData& data)
{
    for (const auto* list : data.CmdLists) {
        for (const auto& command : list->CmdBuffer) {
            if (command.UserCallback && command.UserCallback != ImDrawCallback_ResetRenderState) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

ThreadedImGuiRenderer::ThreadedImGuiRenderer(RenderCommandTransport& transport, std::unique_ptr<IImGuiRenderer> native)
    : m_transport(transport), m_native(std::move(native)) {}

ThreadedImGuiRenderer::~ThreadedImGuiRenderer()
{
    ImGuiShutdown();
}

void ThreadedImGuiRenderer::ImGuiInit(void* window)
{
    if (m_initialized) {
        return;
    }
    m_frontendContext = ImGui::GetCurrentContext();
    m_native->ImGuiInit(window);
    void* backend = ImGui::GetIO().BackendRendererUserData;
    const auto flags = ImGui::GetIO().BackendFlags;
    const auto config = ImGui::GetIO().ConfigFlags;
    const auto reset = ImGui::GetPlatformIO().DrawCallback_ResetRenderState;
    auto& platform = ImGui::GetPlatformIO();
    m_createWindow = platform.Renderer_CreateWindow;
    m_destroyWindow = platform.Renderer_DestroyWindow;
    m_resizeWindow = platform.Renderer_SetWindowSize;
    m_renderWindow = platform.Renderer_RenderWindow;
    m_swapBuffers = platform.Renderer_SwapBuffers;
    m_transport.Sync([&] {
        const ImGuiContextScope scope(nullptr);
        m_renderContext.reset(ImGui::CreateContext());
        ImGui::SetCurrentContext(m_renderContext.get());
        ImGui::GetIO().BackendRendererUserData = backend;
        ImGui::GetIO().BackendFlags = flags;
        ImGui::GetIO().ConfigFlags = config;
        ImGui::GetPlatformIO().DrawCallback_ResetRenderState = reset;
    });
    PlatformOwners().emplace(m_frontendContext, this);
    if (m_createWindow) {
        platform.Renderer_CreateWindow = &CreatePlatformWindow;
    }
    if (m_destroyWindow) {
        platform.Renderer_DestroyWindow = &DestroyPlatformWindow;
    }
    if (m_resizeWindow) {
        platform.Renderer_SetWindowSize = &ResizePlatformWindow;
    }
    m_initialized = true;
}

void ThreadedImGuiRenderer::ImGuiShutdown()
{
    if (!m_initialized) {
        return;
    }
    m_transport.WaitForCpuFrame();
    auto& platform = ImGui::GetPlatformIO();
    platform.Renderer_CreateWindow = m_createWindow;
    platform.Renderer_DestroyWindow = m_destroyWindow;
    platform.Renderer_SetWindowSize = m_resizeWindow;
    PlatformOwners().erase(m_frontendContext);
    m_native->ImGuiShutdown();
    m_transport.Sync([this] {
        if (!m_renderContext) {
            return;
        }
        ImGui::SetCurrentContext(m_renderContext.get());
        ImGui::GetIO().BackendRendererUserData = nullptr;
        m_renderContext.reset();
        ImGui::SetCurrentContext(nullptr);
    });
    {
        const ImGuiContextScope scope(nullptr);
        m_drawDataPool.clear();
        m_platformDataPool.clear();
    }
    m_textureIds.clear();
    m_initialized = false;
}

void ThreadedImGuiRenderer::ImGuiNewFrame()
{
    if (!m_initialized) {
        return;
    }
    m_transport.Record([this] {
        const ImGuiContextScope scope(m_renderContext.get());
        m_native->ImGuiPrepareGpuFrame();
    }, false, OpaqueQueueOrigin::IMGUI_GPU_PREPARE);
    m_native->ImGuiPreparePlatformFrame();
}

void ThreadedImGuiRenderer::ImGuiRenderDrawData()
{
    ImDrawData* source = ImGui::GetDrawData();
    if (!m_initialized || !source) {
        return;
    }
    if (source->Textures) {
        bool dirty = false;
        for (const auto* texture : *source->Textures) {
            dirty |= texture && texture->Status != ImTextureStatus_OK;
        }
        if (dirty) {
            m_transport.Sync([this, source] {
                const ImGuiContextScope scope(m_renderContext.get());
                m_native->ImGuiPrepareTextures(*source);
            });
        }
    }
    // 任意の callback の Scene 参照や引数寿命は一般化できないため、既存 callback は producer で同期実行する。
    if (HasUserCallbacks(*source)) {
        m_transport.WaitForCpuFrame();
        m_native->ImGuiRenderDrawData();
        return;
    }
    auto data = AcquireGuiSnapshot(m_drawDataPool);
    data->Copy(*source);
    m_transport.Record([this, data = std::move(data)] {
        const ImGuiContextScope scope(m_renderContext.get());
        m_native->ImGuiRenderDrawData(data->data);
        data->completed.store(true, std::memory_order_release);
    });
}

void ThreadedImGuiRenderer::ImGuiRenderPlatformWindows()
{
    if (!m_initialized || (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) == 0) {
        return;
    }
    // 最後の追加 Window が消えたフレームも UpdatePlatformWindows を呼び、native 資源の破棄を確定する。
    m_native->ImGuiPreparePlatformWindows();
    const auto& platform = ImGui::GetPlatformIO();
    if (platform.Viewports.Size <= 1) {
        return;
    }
    bool producerCallbacks = platform.Platform_RenderWindow || platform.Platform_SwapBuffers;
    for (int index = 1; index < platform.Viewports.Size; ++index) {
        const auto* viewport = platform.Viewports[index];
        if (viewport->DrawData) {
            producerCallbacks |= HasUserCallbacks(*viewport->DrawData);
        }
    }
    if (producerCallbacks) {
        m_transport.WaitForCpuFrame();
        m_native->ImGuiRenderPreparedPlatformWindows();
        return;
    }
    auto frame = AcquireGuiSnapshot(m_platformDataPool);
    frame->count = 0;
    for (int index = 1; index < platform.Viewports.Size; ++index) {
        const auto* viewport = platform.Viewports[index];
        if (!viewport->DrawData || (viewport->Flags & ImGuiViewportFlags_IsMinimized) != 0) {
            continue;
        }
        if (frame->count == frame->viewports.size()) {
            frame->viewports.push_back(std::make_unique<OwnedImGuiDrawData>());
        }
        frame->viewports[frame->count++]->Copy(*viewport->DrawData);
    }
    m_transport.Record([this, frame = std::move(frame)] {
        const ImGuiContextScope scope(m_renderContext.get());
        for (size_t index = 0; index < frame->count; ++index) {
            if (m_renderWindow) {
                m_renderWindow(&frame->viewports[index]->viewport, nullptr);
            }
        }
        for (size_t index = 0; index < frame->count; ++index) {
            if (m_swapBuffers) {
                m_swapBuffers(&frame->viewports[index]->viewport, nullptr);
            }
        }
        frame->completed.store(true, std::memory_order_release);
    });
}

void* ThreadedImGuiRenderer::GetImTextureID(ResourceHandle<RenderTargetTag> handle, ResourceManager& resources, int slot)
{
    const TextureKey key{&resources, handle.id, handle.gen, slot, true};
    if (!resources.Get(handle)) {
        m_textureIds.erase(key);
        return nullptr;
    }
    if (const auto found = m_textureIds.find(key); found != m_textureIds.end()) {
        m_transport.Record([this, handle, &resources, slot] { (void)m_native->GetImTextureID(handle, resources, slot); });
        return found->second;
    }
    void* id = m_transport.Sync([&] { return m_native->GetImTextureID(handle, resources, slot); });
    if (id) {
        m_textureIds.emplace(key, id);
    }
    return id;
}

void* ThreadedImGuiRenderer::GetImTextureID(ResourceHandle<TextureTag> handle, ResourceManager& resources)
{
    const TextureKey key{&resources, handle.id, handle.gen, 0, false};
    if (!resources.Get(handle)) {
        m_textureIds.erase(key);
        return nullptr;
    }
    if (const auto found = m_textureIds.find(key); found != m_textureIds.end()) {
        m_transport.Record([this, handle, &resources] { (void)m_native->GetImTextureID(handle, resources); });
        return found->second;
    }
    void* id = m_transport.Sync([&] { return m_native->GetImTextureID(handle, resources); });
    if (id) {
        m_textureIds.emplace(key, id);
    }
    return id;
}

std::unordered_map<ImGuiContext*, ThreadedImGuiRenderer*>& ThreadedImGuiRenderer::PlatformOwners()
{
    static thread_local std::unordered_map<ImGuiContext*, ThreadedImGuiRenderer*> owners;
    return owners;
}

ThreadedImGuiRenderer& ThreadedImGuiRenderer::PlatformOwner()
{
    const auto found = PlatformOwners().find(ImGui::GetCurrentContext());
    assert(found != PlatformOwners().end());
    return *found->second;
}

void ThreadedImGuiRenderer::CreatePlatformWindow(ImGuiViewport* viewport)
{
    auto& owner = PlatformOwner();
    owner.m_transport.Sync([&] {
        const ImGuiContextScope scope(owner.m_renderContext.get());
        owner.m_createWindow(viewport);
    });
}

void ThreadedImGuiRenderer::DestroyPlatformWindow(ImGuiViewport* viewport)
{
    auto& owner = PlatformOwner();
    owner.m_transport.Sync([&] {
        const ImGuiContextScope scope(owner.m_renderContext.get());
        owner.m_destroyWindow(viewport);
    });
}

void ThreadedImGuiRenderer::ResizePlatformWindow(ImGuiViewport* viewport, ImVec2 size)
{
    auto& owner = PlatformOwner();
    owner.m_transport.Sync([&] {
        const ImGuiContextScope scope(owner.m_renderContext.get());
        owner.m_resizeWindow(viewport, size);
    });
}

size_t ThreadedImGuiRenderer::TextureKeyHash::operator()(const TextureKey& key) const
{
    return std::hash<const void*>{}(key.resources) ^ static_cast<size_t>(key.id)
        ^ (static_cast<size_t>(key.generation) << 1) ^ (static_cast<size_t>(key.slot) << 17)
        ^ (static_cast<size_t>(key.target) << 25);
}

} // namespace fbzz::renderer
