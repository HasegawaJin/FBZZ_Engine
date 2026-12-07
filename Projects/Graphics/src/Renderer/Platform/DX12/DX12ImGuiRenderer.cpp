/// @file    DX12ImGuiRenderer.cpp
/// @brief   imgui_impl_win32 / imgui_impl_dx12 の初期化と描画記録。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12ImGuiRenderer.hpp"

#include "DX12Context.hpp"
#include "Resources/DX12RenderTarget.hpp"
#include "Resources/DX12Texture.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <bit>
#include <cstddef>
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>

namespace fbzz::renderer {

namespace {

/// @note Phase 1 ではフォント 1 枚だけを使う。Phase 3 でフリーリストアロケーターへ置き換える。
void AllocateSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
                 D3D12_GPU_DESCRIPTOR_HANDLE* gpu)
{
    auto* renderer = static_cast<DX12ImGuiRenderer*>(info->UserData);
    uint32_t index = 0;
    renderer->AllocateDescriptor(index, *cpu, *gpu);
}

void FreeSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE)
{
    static_cast<DX12ImGuiRenderer*>(info->UserData)->FreeDescriptor(cpu);
}

} // namespace

size_t DX12ImGuiRenderer::CacheKeyHash::operator()(const CacheKey& key) const
{
    size_t hash = static_cast<size_t>(key.id);
    hash ^= static_cast<size_t>(key.generation) << 1;
    hash ^= static_cast<size_t>(key.slot) << 17;
    hash ^= static_cast<size_t>(key.kind) << 25;
    return hash;
}

DX12ImGuiRenderer::~DX12ImGuiRenderer()
{
    ImGuiShutdown();
}

bool DX12ImGuiRenderer::Init(DX12Context* context)
{
    m_context = context;
    return m_context != nullptr;
}

void DX12ImGuiRenderer::ImGuiInit(void* hwnd)
{
    if (m_imguiInitialized || !m_context) {
        return;
    }
    FBZZ_LOG_INFO("DX12ImGuiRenderer::ImGuiInit: 開始");
    const bool win32Initialized = ImGui_ImplWin32_Init(hwnd);
    FBZZ_LOG_INFO("DX12ImGuiRenderer: ImGui_ImplWin32_Init = %d", win32Initialized ? 1 : 0);
    ImGui_ImplDX12_InitInfo info{};
    info.Device = m_context->GetDevice();
    info.CommandQueue = m_context->GetFrameSync().GetCommandQueue();
    info.NumFramesInFlight = DX12FrameSync::FRAME_COUNT;
    info.RTVFormat = DX12SwapChain::BACK_BUFFER_FORMAT;
    info.DSVFormat = DX12SwapChain::DEPTH_FORMAT;
    info.UserData = this;
    info.SrvDescriptorHeap = m_context->GetDescriptors().GetImGuiSrvHeap();
    info.SrvDescriptorAllocFn = AllocateSrv;
    info.SrvDescriptorFreeFn = FreeSrv;
    const bool dx12Initialized = ImGui_ImplDX12_Init(&info);
    FBZZ_LOG_INFO("DX12ImGuiRenderer: ImGui_ImplDX12_Init = %d", dx12Initialized ? 1 : 0);
    m_imguiInitialized = win32Initialized && dx12Initialized;
    if (!m_imguiInitialized) {
        FBZZ_LOG_ERROR("DX12ImGuiRenderer: ImGui バックエンド初期化失敗 (win32=%d dx12=%d)",
                       win32Initialized ? 1 : 0, dx12Initialized ? 1 : 0);
        if (dx12Initialized) {
            ImGui_ImplDX12_Shutdown();
        }
        if (win32Initialized) {
            ImGui_ImplWin32_Shutdown();
        }
    } else {
        FBZZ_LOG_INFO("DX12ImGuiRenderer::ImGuiInit: 完了");
    }
}

void DX12ImGuiRenderer::ImGuiShutdown()
{
    if (!m_imguiInitialized) {
        return;
    }
    // 直前フレームのコマンドリストが GPU 実行中のままバックエンドを破棄すると、フォント
    // テクスチャやスワップチェーンが final-release され OBJECT_DELETED_WHILE_STILL_IN_USE
    // (EXECUTION ERROR #921) → Debug Layer の BREAK で終了時クラッシュになる。破棄前に
    // 必ず GPU 完了を待つ (DX11 はランタイムが参照を保持するため不要だった同期点)。
    if (m_context) {
        m_context->GetFrameSync().Flush();
    }
    ImGui_ImplDX12_Shutdown();
    ImGui_ImplWin32_Shutdown();
    m_imguiInitialized = false;
    m_textureCache.clear();
    m_freeDescriptors.clear();
    m_retiredDescriptors.clear();
    m_nextDescriptor = 0;
    m_frameCounter = 0;
    m_reportedHeapExhaustion = false;
}

void DX12ImGuiRenderer::ImGuiNewFrame()
{
    ImGuiPrepareGpuFrame();
    ImGuiPreparePlatformFrame();
}

void DX12ImGuiRenderer::ImGuiPrepareGpuFrame()
{
    if (!m_imguiInitialized) {
        return;
    }
    ++m_frameCounter;
    if (m_frameCounter % SWEEP_INTERVAL_FRAMES == 0) {
        SweepReleasedDescriptors();
    }
    ImGui_ImplDX12_NewFrame();
}

void DX12ImGuiRenderer::ImGuiPreparePlatformFrame()
{
    if (!m_imguiInitialized) {
        return;
    }
    ImGui_ImplWin32_NewFrame();
}

void DX12ImGuiRenderer::ImGuiRenderDrawData()
{
    if (auto* data = ImGui::GetDrawData()) {
        ImGuiRenderDrawData(*data);
    }
}

void DX12ImGuiRenderer::ImGuiPrepareTextures(ImDrawData& data)
{
    if (!m_imguiInitialized || !data.Textures) {
        return;
    }
    for (auto* texture : *data.Textures) {
        if (texture && texture->Status != ImTextureStatus_OK) {
            ImGui_ImplDX12_UpdateTexture(texture);
        }
    }
}

void DX12ImGuiRenderer::ImGuiRenderDrawData(ImDrawData& data)
{
    if (!m_imguiInitialized || !m_context->GetFrameSync().IsFrameOpen()) {
        return;
    }
    // ImGui はここから自前のルートシグネチャ・PSO・ヒープを共有コマンドリストへ設定する。
    // DX12Renderer::Submit が持つ「直前に束縛した状態」のキャッシュを無効化させる。
    m_context->GetFrameSync().MarkPipelineStateDirty();
    ID3D12DescriptorHeap* heaps[] = {m_context->GetDescriptors().GetImGuiSrvHeap()};
    m_context->GetFrameSync().GetCommandList()->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(&data, m_context->GetFrameSync().GetCommandList());
}

/// @note ImGui DX12 backend が追加 Window ごとに管理する SwapChain と CommandList を描画する。
void DX12ImGuiRenderer::ImGuiRenderPlatformWindows()
{
    ImGuiPreparePlatformWindows();
    ImGuiRenderPreparedPlatformWindows();
}

void DX12ImGuiRenderer::ImGuiPreparePlatformWindows()
{
    if (!m_imguiInitialized
        || (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) == 0) {
        return;
    }
    ImGui::UpdatePlatformWindows();
}

void DX12ImGuiRenderer::ImGuiRenderPreparedPlatformWindows()
{
    if (!m_imguiInitialized || (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) == 0) {
        return;
    }
    ImGui::RenderPlatformWindowsDefault();
}

/// @note 解放済みリソースが握ったままのディスクリプタを回収する。
/// @note ImGui 可視ヒープは 4096 枚しかないが、キャッシュのキーはハンドル (id+世代) のため、
/// @note       寸法変更で作り直されるビューポート RT や、読み直すたびに別ハンドルになるサムネイルが
/// @note       そのつど新しい 1 枚を «永久に» 取っていた。枯渇すると CacheDescriptor が nullptr を
/// @note       返し、作り直した側のビューポートだけ絵が出なくなる。
void DX12ImGuiRenderer::SweepReleasedDescriptors()
{
    {
        for (auto it = m_textureCache.begin(); it != m_textureCache.end();) {
            const CacheKey& key = it->first;
            ResourceManager* resources = ResourceLifetime::FindOwner(key.owner);
            const bool alive = resources && (key.kind == CACHE_KIND_RENDER_TARGET
                ? resources->Get(ResourceHandle<RenderTargetTag>{ key.id, key.generation, key.owner }) != nullptr
                : resources->Get(ResourceHandle<TextureTag>{ key.id, key.generation, key.owner }) != nullptr);
            if (alive) {
                ++it;
                continue;
            }
            m_retiredDescriptors.push_back({ it->second, m_frameCounter });
            it = m_textureCache.erase(it);
        }
    }

    // すぐ再利用へ回さない理由: ディスクリプタの中身が読まれるのはコマンドリストの
    // 実行時で、まだ GPU が走っているフレームの分を上書きするとその絵が壊れる。
    // CPU は FRAME_COUNT フレームより先へは進めないので、それを越えたものだけ返す。
    size_t reclaimed = 0;
    while (reclaimed < m_retiredDescriptors.size()
           && m_frameCounter >= m_retiredDescriptors[reclaimed].frame + DX12FrameSync::FRAME_COUNT + 1) {
        m_freeDescriptors.push_back(m_retiredDescriptors[reclaimed].index);
        ++reclaimed;
    }
    m_retiredDescriptors.erase(m_retiredDescriptors.begin(),
                               m_retiredDescriptors.begin() + static_cast<std::ptrdiff_t>(reclaimed));
}

bool DX12ImGuiRenderer::AllocateDescriptor(
    uint32_t& index, D3D12_CPU_DESCRIPTOR_HANDLE& cpu, D3D12_GPU_DESCRIPTOR_HANDLE& gpu)
{
    // 定期回収を待たずに枯渇したときの最後の一手。回収分が再利用可能になるまで数フレーム
    // かかるので今回の割り当ては失敗しうるが、恒久的な «絵が出ない» 状態にはならない。
    if (m_freeDescriptors.empty() && m_context
        && m_nextDescriptor >= m_context->GetDescriptors().GetImGuiDescriptorCapacity()) {
        SweepReleasedDescriptors();
    }

    if (!m_freeDescriptors.empty()) {
        index = m_freeDescriptors.back();
        m_freeDescriptors.pop_back();
    } else {
        if (m_nextDescriptor >= m_context->GetDescriptors().GetImGuiDescriptorCapacity()) {
            if (!m_reportedHeapExhaustion) {
                FBZZ_LOG_ERROR("DX12ImGuiRenderer: 永続SRVヒープが枯渇しました (%u)",
                               m_context->GetDescriptors().GetImGuiDescriptorCapacity());
                m_reportedHeapExhaustion = true;
            }
            cpu = {};
            gpu = {};
            return false;
        }
        index = m_nextDescriptor++;
    }
    cpu = m_context->GetDescriptors().GetImGuiSrvCpu(index);
    gpu = m_context->GetDescriptors().GetImGuiSrvGpu(index);
    return true;
}

void DX12ImGuiRenderer::FreeDescriptor(D3D12_CPU_DESCRIPTOR_HANDLE cpu)
{
    if (!m_context || cpu.ptr < m_context->GetDescriptors().GetImGuiSrvCpu().ptr) {
        return;
    }
    const SIZE_T delta = cpu.ptr - m_context->GetDescriptors().GetImGuiSrvCpu().ptr;
    const uint32_t increment = m_context->GetDescriptors().GetSrvDescriptorIncrement();
    if (increment == 0 || delta % increment != 0) {
        return;
    }
    const uint32_t index = static_cast<uint32_t>(delta / increment);
    if (index < m_nextDescriptor) {
        m_freeDescriptors.push_back(index);
    }
}

void* DX12ImGuiRenderer::CacheDescriptor(const CacheKey& key, D3D12_CPU_DESCRIPTOR_HANDLE source)
{
    if (!source.ptr || !m_context) {
        return nullptr;
    }
    uint32_t index = 0;
    if (const auto found = m_textureCache.find(key); found != m_textureCache.end()) {
        return std::bit_cast<void*>(m_context->GetDescriptors().GetImGuiSrvGpu(found->second).ptr);
    } else {
        D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
        D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
        if (!AllocateDescriptor(index, cpu, gpu)) {
            return nullptr;
        }
        m_textureCache.emplace(key, index);
    }
    const auto destination = m_context->GetDescriptors().GetImGuiSrvCpu(index);
    m_context->GetDevice()->CopyDescriptorsSimple(
        1, destination, source, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return std::bit_cast<void*>(m_context->GetDescriptors().GetImGuiSrvGpu(index).ptr);
}

void* DX12ImGuiRenderer::GetImTextureID(
    ResourceHandle<RenderTargetTag> handle, ResourceManager& resources, int slot)
{
    auto* targetBase = resources.Get(handle);
    if (!targetBase || slot < 0) {
        return nullptr;
    }
    auto* target = static_cast<DX12RenderTarget*>(targetBase);
    if (static_cast<uint32_t>(slot) >= target->GetColorCount()) {
        return nullptr;
    }
    if (m_context->GetFrameSync().IsFrameOpen()) {
        target->TransitionColorForRead(m_context->GetFrameSync().GetCommandList(), static_cast<uint32_t>(slot));
    }
    return CacheDescriptor({handle.id, handle.gen, static_cast<uint16_t>(slot),
                            CACHE_KIND_RENDER_TARGET, handle.owner},
                           target->GetColorSrv(static_cast<uint32_t>(slot)));
}

void* DX12ImGuiRenderer::GetImTextureID(
    ResourceHandle<TextureTag> handle, ResourceManager& resources)
{
    auto* textureBase = resources.Get(handle);
    if (!textureBase) {
        return nullptr;
    }
    auto* texture = static_cast<DX12Texture*>(textureBase);
    if (m_context->GetFrameSync().IsFrameOpen()) {
        texture->TransitionForPixelRead(m_context->GetFrameSync().GetCommandList());
    }
    return CacheDescriptor({handle.id, handle.gen, 0, CACHE_KIND_TEXTURE, handle.owner}, texture->GetSrvCpu());
}

} // namespace fbzz::renderer
