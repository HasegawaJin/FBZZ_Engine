/// @file    DX12ImGuiRenderer.cpp
/// @brief   imgui_impl_win32 / imgui_impl_dx12 の初期化と描画記録。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12ImGuiRenderer.hpp"

#include "DX12Context.hpp"
#include "Resources/DX12RenderTarget.hpp"
#include "Resources/DX12Texture.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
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
    // ImGui の DX12 バックエンドが、フォントなどのテクスチャ用ディスクリプター (SRV: シェーダーが読むための説明書) を要求したときに呼ばれる。
    // エンジン側のヒープから空きを 1 つ配る。UserData には自分 (DX12ImGuiRenderer) を渡してある。
    auto* renderer = static_cast<DX12ImGuiRenderer*>(info->UserData);
    uint32_t index = 0;
    renderer->AllocateDescriptor(index, *cpu, *gpu);
}

void FreeSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE)
{
    // ImGui が SRV を返却したときに呼ばれる。エンジン側の台帳へ戻す。
    static_cast<DX12ImGuiRenderer*>(info->UserData)->FreeDescriptor(cpu);
}

} // namespace

size_t DX12ImGuiRenderer::CacheKeyHash::operator()(const CacheKey& key) const
{
    // テクスチャのキャッシュ用のハッシュ値。ハンドルの各要素を異なるビット位置へずらして混ぜ、衝突を減らす。
    size_t hash = static_cast<size_t>(key.id);
    hash ^= static_cast<size_t>(key.generation) << 1;
    hash ^= static_cast<size_t>(key.slot) << 17;
    hash ^= static_cast<size_t>(key.kind) << 25;
    return hash;
}

DX12ImGuiRenderer::~DX12ImGuiRenderer()
{
    // 破棄時に ImGui のバックエンドを終了する。
    ImGuiShutdown();
}

bool DX12ImGuiRenderer::Init(DX12Context* context)
{
    // DX12 の実行コンテキストを受け取って保持する。ImGui 自体の初期化は ImGuiInit で、ウィンドウができてから行う。
    m_context = context;
    return m_context != nullptr;
}

void DX12ImGuiRenderer::ImGuiInit(void* hwnd)
{
    // ImGui の Win32 (ウィンドウ・入力) 側と DX12 (描画) 側のバックエンドを初期化する。
    // DX12 側には、デバイス・コマンドキュー・フレーム数・描き込み先の形式を教える。
    if (m_imguiInitialized || !m_context) {
        return;
    }
    FBZZ_LOG_INFO("DX12ImGuiRenderer::ImGuiInit: started");
    const bool win32Initialized = ImGui_ImplWin32_Init(hwnd);
    FBZZ_LOG_INFO("DX12ImGuiRenderer: ImGui_ImplWin32_Init = %d", win32Initialized ? 1 : 0);
    // ImGui が GPU を使うのに必要な情報の束。フォーマットはスワップチェーンと同じにして、描き込み先と形式が合うようにする。
    ImGui_ImplDX12_InitInfo info{};
    info.Device = m_context->GetDevice();
    info.CommandQueue = m_context->GetFrameSync().GetCommandQueue();
    // NumFramesInFlight: CPU が先に進めるフレーム数 (GPU がまだ処理中の最大フレーム数)。ImGui はこの数だけ、頂点バッファなどのフレーム別の資源を持つ。
    info.NumFramesInFlight = DX12FrameSync::FRAME_COUNT;
    info.RTVFormat = DX12SwapChain::BACK_BUFFER_FORMAT;
    info.DSVFormat = DX12SwapChain::DEPTH_FORMAT;
    info.UserData = this;
    // ImGui が使う SRV 用のディスクリプターヒープ (ディスクリプターを並べた表)。エンジンの主ヒープとは別に、ImGui 専用のものを使う。
    info.SrvDescriptorHeap = m_context->GetDescriptors().GetImGuiSrvHeap();
    // ImGui がディスクリプターを取得・返却するときに呼ぶ関数を渡す。ImGui 専用のシェーダー可視ヒープから配るため。
    info.SrvDescriptorAllocFn = AllocateSrv;
    info.SrvDescriptorFreeFn = FreeSrv;
    // DX12 側のバックエンドを初期化する。成功すると、ImGui のフォントなどが GPU へ送れるようになる。
    const bool dx12Initialized = ImGui_ImplDX12_Init(&info);
    FBZZ_LOG_INFO("DX12ImGuiRenderer: ImGui_ImplDX12_Init = %d", dx12Initialized ? 1 : 0);
    m_imguiInitialized = win32Initialized && dx12Initialized;
    if (!m_imguiInitialized) {
        FBZZ_LOG_ERROR("DX12ImGuiRenderer: ImGui backend initialization failed (win32=%d dx12=%d)",
                       win32Initialized ? 1 : 0, dx12Initialized ? 1 : 0);
        // 片方だけ成功した場合は、成功した側を終了させて中途半端な状態を残さない。
        if (dx12Initialized) {
            ImGui_ImplDX12_Shutdown();
        }
        if (win32Initialized) {
            ImGui_ImplWin32_Shutdown();
        }
    } else {
        FBZZ_LOG_INFO("DX12ImGuiRenderer::ImGuiInit: completed");
    }
}

void DX12ImGuiRenderer::ImGuiShutdown()
{
    // ImGui のバックエンドを終了する。GPU が使用中の資源を壊さないよう、先に GPU の完了を待つ。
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
    // 登録していたテクスチャの対応表とディスクリプターの管理表を空にして、初期状態へ戻す。
    m_textureCache.clear();
    m_freeDescriptors.clear();
    m_retiredDescriptors.clear();
    m_nextDescriptor = 0;
    m_frameCounter = 0;
    m_reportedHeapExhaustion = false;
}

void DX12ImGuiRenderer::ImGuiNewFrame()
{
    // 新しい ImGui フレームの準備 (GPU 側と、ウィンドウ・入力側の両方)。
    ImGuiPrepareGpuFrame();
    ImGuiPreparePlatformFrame();
}

void DX12ImGuiRenderer::ImGuiPrepareGpuFrame()
{
    // ImGui の GPU 側の準備。一定フレームごとに、解放済み資源のディスクリプターを回収する。
    if (!m_imguiInitialized) {
        return;
    }
    // フレーム数を数える。数えた値は、解放した資源のディスクリプターを再利用してよい時期の判断に使う。
    ++m_frameCounter;
    if (m_frameCounter % SWEEP_INTERVAL_FRAMES == 0) {
        SweepReleasedDescriptors();
    }
    // DX12 側の新しいフレームの準備 (必要なら描画用のデバイス資源を作る)。
    ImGui_ImplDX12_NewFrame();
}

void DX12ImGuiRenderer::ImGuiPreparePlatformFrame()
{
    // ImGui のウィンドウ・入力側の準備 (マウス位置やキー状態の取り込み)。
    if (!m_imguiInitialized) {
        return;
    }
    ImGui_ImplWin32_NewFrame();
}

void DX12ImGuiRenderer::ImGuiRenderDrawData()
{
    // ImGui の最新の描画データを取得して描画する。
    if (auto* data = ImGui::GetDrawData()) {
        ImGuiRenderDrawData(*data);
    }
}

void DX12ImGuiRenderer::ImGuiPrepareTextures(ImDrawData& data)
{
    // ImGui が新しく作った・更新したテクスチャ (フォントアトラスなど) を GPU へアップロードする。
    // 描画の前に済ませておく必要がある。
    if (!m_imguiInitialized || !data.Textures) {
        return;
    }
    // ImGui が持つテクスチャの一覧から、作成・更新・破棄が必要なもの (状態が OK でないもの) だけ、バックエンドに GPU へ反映させる。
    for (auto* texture : *data.Textures) {
        if (texture && texture->Status != ImTextureStatus_OK) {
            ImGui_ImplDX12_UpdateTexture(texture);
        }
    }
}

void DX12ImGuiRenderer::ImGuiRenderDrawData(ImDrawData& data)
{
    // ImGui の描画データを、現在のコマンドリストへ描画する。
    if (!m_imguiInitialized || !m_context->GetFrameSync().IsFrameOpen()) {
        return;
    }
    // ImGui はここから自前のルートシグネチャ・PSO・ヒープを共有コマンドリストへ設定する。
    // DX12Renderer::Submit が持つ「直前に束縛した状態」のキャッシュを無効化させる。
    m_context->GetFrameSync().MarkPipelineStateDirty();
    // ImGui 用のディスクリプターヒープを GPU にセットする。
    // SetDescriptorHeaps は同じ種類のヒープを同時に 1 つしか使えないので、ImGui 描画の間は ImGui のヒープに切り替える。
    ID3D12DescriptorHeap* heaps[] = {m_context->GetDescriptors().GetImGuiSrvHeap()};
    m_context->GetFrameSync().GetCommandList()->SetDescriptorHeaps(1, heaps);
    // ImGui の頂点・インデックスを GPU へ渡し、描画命令を記録する。
    ImGui_ImplDX12_RenderDrawData(&data, m_context->GetFrameSync().GetCommandList());
}

/// @note ImGui DX12 backend が追加 Window ごとに管理する SwapChain と CommandList を描画する。
void DX12ImGuiRenderer::ImGuiRenderPlatformWindows()
{
    // メインウィンドウの外へ出した ImGui ウィンドウ (マルチビューポート) を、準備 → 描画の順で処理する。
    ImGuiPreparePlatformWindows();
    ImGuiRenderPreparedPlatformWindows();
}

void DX12ImGuiRenderer::ImGuiPreparePlatformWindows()
{
    // マルチビューポートが有効なら、追加ウィンドウの作成・移動・破棄の状態を ImGui に反映させる。
    if (!m_imguiInitialized
        || (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) == 0) {
        return;
    }
    ImGui::UpdatePlatformWindows();
}

void DX12ImGuiRenderer::ImGuiRenderPreparedPlatformWindows()
{
    // マルチビューポートが有効なら、追加ウィンドウを ImGui の標準の手順で描画して表示する。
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
    // キャッシュ中のテクスチャのうち、元の資源が解放されたものを探して、そのディスクリプターを回収待ちへ移す。
    {
        for (auto it = m_textureCache.begin(); it != m_textureCache.end();) {
            const CacheKey& key = it->first;
            // キーが指す資源がまだ存在しているかを調べる。存在しなければキャッシュから外す。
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

    // 回収待ちのうち、十分な時間が経ったものを再利用可能にする。
    // すぐ再利用へ回さない理由: ディスクリプタの中身が読まれるのはコマンドリストの
    // 実行時で、まだ GPU が走っているフレームの分を上書きするとその絵が壊れる。
    // CPU は FRAME_COUNT フレームより先へは進めないので、それを越えたものだけ返す。
    size_t reclaimed = 0;
    while (reclaimed < m_retiredDescriptors.size()
           && m_frameCounter >= m_retiredDescriptors[reclaimed].frame + DX12FrameSync::FRAME_COUNT + 1) {
        // 十分な時間がたったので、再利用できる空きの一覧へ戻す。
        m_freeDescriptors.push_back(m_retiredDescriptors[reclaimed].index);
        ++reclaimed;
    }
    // 再利用へ戻した分を、回収待ちの一覧から取り除く。
    m_retiredDescriptors.erase(m_retiredDescriptors.begin(),
                               m_retiredDescriptors.begin() + static_cast<std::ptrdiff_t>(reclaimed));
}

bool DX12ImGuiRenderer::AllocateDescriptor(
    uint32_t& index, D3D12_CPU_DESCRIPTOR_HANDLE& cpu, D3D12_GPU_DESCRIPTOR_HANDLE& gpu)
{
    // ImGui 用ヒープから SRV の枠を 1 つ配る。返却済みを優先し、無ければ先頭から順に使う。枯渇したら false。
    // 定期回収を待たずに枯渇したときの最後の一手。回収分が再利用可能になるまで数フレーム
    // かかるので今回の割り当ては失敗しうるが、恒久的な «絵が出ない» 状態にはならない。
    if (m_freeDescriptors.empty() && m_context
        && m_nextDescriptor >= m_context->GetDescriptors().GetImGuiDescriptorCapacity()) {
        SweepReleasedDescriptors();
    }

    // 返却済みの枠があればそれを使い、無ければ未使用の先頭から順に使う。
    // ヒープが満杯になったら 1 回だけエラーを記録して、失敗を返す。
    if (!m_freeDescriptors.empty()) {
        index = m_freeDescriptors.back();
        m_freeDescriptors.pop_back();
    } else {
        if (m_nextDescriptor >= m_context->GetDescriptors().GetImGuiDescriptorCapacity()) {
            if (!m_reportedHeapExhaustion) {
                FBZZ_LOG_ERROR("DX12ImGuiRenderer: persistent SRV heap exhausted (%u)",
                               m_context->GetDescriptors().GetImGuiDescriptorCapacity());
                m_reportedHeapExhaustion = true;
            }
            cpu = {};
            gpu = {};
            return false;
        }
        index = m_nextDescriptor++;
    }
    // 取り出した番号を、CPU 用・GPU 用のアドレスへ換算して返す。
    cpu = m_context->GetDescriptors().GetImGuiSrvCpu(index);
    gpu = m_context->GetDescriptors().GetImGuiSrvGpu(index);
    return true;
}

void DX12ImGuiRenderer::FreeDescriptor(D3D12_CPU_DESCRIPTOR_HANDLE cpu)
{
    // ImGui から返却された SRV を、アドレスから番号へ換算してフリーリストへ戻す。ヒープの範囲外や中途半端な位置は無視する。
    if (!m_context || cpu.ptr < m_context->GetDescriptors().GetImGuiSrvCpu().ptr) {
        return;
    }
    // 返却されたアドレスが、ヒープの先頭から何番目の枠かを、1 枠の大きさで割って求める。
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
    // エンジンのテクスチャ (CPU 側ディスクリプター) を ImGui ヒープへコピーして、ImGui が使う ID (GPU ハンドル) を返す。
    // 同じ資源は同じ枠を使い回し、毎フレームコピーしないようにする。
    if (!source.ptr || !m_context) {
        return nullptr;
    }
    uint32_t index = 0;
    // 同じ資源がすでに登録済みなら、その枠の GPU アドレスをそのまま返す。無ければ新しい枠を確保して登録する。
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
    // 資源のディスクリプターを、ImGui ヒープの枠へコピーする。
    m_context->GetDevice()->CopyDescriptorsSimple(
        1, destination, source, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return std::bit_cast<void*>(m_context->GetDescriptors().GetImGuiSrvGpu(index).ptr);
}

void* DX12ImGuiRenderer::GetImTextureID(
    ResourceHandle<RenderTargetTag> handle, ResourceManager& resources, int slot)
{
    // レンダーターゲット (描画結果のテクスチャ) を ImGui の画像として表示するための ID を返す。
    // ハンドルから実体を引き、シェーダーで読めるよう必要なら読み取り状態へ切り替えるバリアも記録する。
    auto* targetBase = resources.Get(handle);
    if (!targetBase || slot < 0) {
        return nullptr;
    }
    auto* target = static_cast<DX12RenderTarget*>(targetBase);
    if (static_cast<uint32_t>(slot) >= target->GetColorCount()) {
        return nullptr;
    }
    if (m_context->GetFrameSync().IsFrameOpen()) {
        // レンダーターゲットが描画先の状態のままだと、シェーダーが読めない。ImGui が画像として読む前に、読み取り用の状態へ切り替えるバリアを記録する。
        target->TransitionColorForRead(m_context->GetFrameSync().GetCommandList(), static_cast<uint32_t>(slot));
    }
    return CacheDescriptor({handle.id, handle.gen, static_cast<uint16_t>(slot),
                            CACHE_KIND_RENDER_TARGET, handle.owner},
                           target->GetColorSrv(static_cast<uint32_t>(slot)));
}

void* DX12ImGuiRenderer::GetImTextureID(
    ResourceHandle<TextureTag> handle, ResourceManager& resources)
{
    // テクスチャを ImGui の画像として表示するための ID を返す。ハンドルから実体を引き、読み取り状態へ切り替えるバリアも記録する。
    auto* textureBase = resources.Get(handle);
    if (!textureBase) {
        return nullptr;
    }
    auto* texture = static_cast<DX12Texture*>(textureBase);
    if (m_context->GetFrameSync().IsFrameOpen()) {
        // ピクセルシェーダーが読めるよう、読み取り用の状態へ切り替えるバリアを記録する。
        texture->TransitionForPixelRead(m_context->GetFrameSync().GetCommandList());
    }
    return CacheDescriptor({handle.id, handle.gen, 0, CACHE_KIND_TEXTURE, handle.owner}, texture->GetSrvCpu());
}

} // namespace fbzz::renderer
