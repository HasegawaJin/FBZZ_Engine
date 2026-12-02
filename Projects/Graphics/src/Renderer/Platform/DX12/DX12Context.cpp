/// @file    DX12Context.cpp
/// @brief   DirectX 12 の初期化、フレーム記録、フェンス同期、リサイズ処理。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12Context.hpp"
#include "Commands/DX12FenceCompletion.hpp"
#include <Graphics/Effects/Animation/PreparedSkinning.hpp>
#include <Core/Profiler/FrameTimeline.hpp>

#include "../GpuValidation.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Renderer/Platform/RuntimePackageValidation.hpp>
#include <Core/Util/StringUtils.hpp>
#include "GraphicsRuntimeContract.hpp"
#include <cstring>
#include <cwchar>
#include <algorithm>
#include <iterator>
#include <vector>
#include <pix3.h>
#if defined(FBZZ_GPU_VALIDATION)
#include <d3d12sdklayers.h>
#endif

namespace fbzz::renderer {

namespace {

/// @brief CPU 側の各ミップを検査し、矩形画像の端数を含めて D3D12 の段数・行幅に合わせる。
bool DescribeTextureMips(std::span<const DX12Context::TextureMip> mips, D3D12_RESOURCE_DESC& desc,
                         std::vector<D3D12_SUBRESOURCE_DATA>& sources)
{
    if (mips.empty() || mips.size() > D3D12_REQ_MIP_LEVELS) {
        return false;
    }
    uint32_t width = mips.front().width;
    uint32_t height = mips.front().height;
    if (!width || !height || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
        return false;
    }
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = static_cast<UINT16>(mips.size());
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;

    sources.reserve(mips.size());
    for (const auto& mip : mips) {
        if (!mip.rgba || mip.width != width || mip.height != height || mip.rowPitch < static_cast<size_t>(width) * 4
            || mip.rowPitch > static_cast<size_t>(INTPTR_MAX) / height) {
            return false;
        }
        sources.push_back({mip.rgba, static_cast<LONG_PTR>(mip.rowPitch), static_cast<LONG_PTR>(mip.rowPitch * height)});
        width = (std::max)(1u, width / 2);
        height = (std::max)(1u, height / 2);
    }
    return true;
}

void CopyTextureRows(uint8_t* base, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& layout, UINT rows,
                     size_t rowBytes, const D3D12_SUBRESOURCE_DATA& source)
{
    const auto* pixels = static_cast<const uint8_t*>(source.pData);
    const size_t destinationSlicePitch = static_cast<size_t>(layout.Footprint.RowPitch) * rows;
    for (UINT slice = 0; slice < layout.Footprint.Depth; ++slice) {
        auto* destination = base + layout.Offset + slice * destinationSlicePitch;
        const auto* sourceSlice = pixels + slice * source.SlicePitch;
        for (UINT row = 0; row < rows; ++row) {
            std::memcpy(destination + static_cast<size_t>(row) * layout.Footprint.RowPitch,
                        sourceSlice + row * source.RowPitch, rowBytes);
        }
    }
}

/// @brief 元画像の行幅を検査し、GPU がコピーできる配置に行・深度スライスを詰める。
bool StageTextureSubresources(ID3D12Device& device, const D3D12_RESOURCE_DESC& textureDesc,
    std::span<const D3D12_SUBRESOURCE_DATA> sources, std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT>& footprints,
    Microsoft::WRL::ComPtr<ID3D12Resource>& upload)
{
    const auto count = static_cast<UINT>(sources.size());
    footprints.resize(count);
    std::vector<UINT> rowCounts(count);
    std::vector<UINT64> rowSizes(count);
    UINT64 uploadSize = 0;
    device.GetCopyableFootprints(&textureDesc, 0, count, 0, footprints.data(), rowCounts.data(),
                                    rowSizes.data(), &uploadSize);
    if (uploadSize == 0 || uploadSize == UINT64_MAX) {
        return false;
    }
    for (UINT index = 0; index < count; ++index) {
        const auto& source = sources[index];
        if (!source.pData || source.RowPitch <= 0 || source.SlicePitch <= 0 || rowCounts[index] == 0) {
            return false;
        }
        // 最終行の末尾に余白は不要。除算で確認し、行数とピッチの積のオーバーフローも避ける。
        const auto rowPitch = static_cast<UINT64>(source.RowPitch);
        const auto slicePitch = static_cast<UINT64>(source.SlicePitch);
        const auto rowBytes = rowSizes[index];
        if (rowBytes > rowPitch || rowBytes > slicePitch || rowCounts[index] - 1 > (slicePitch - rowBytes) / rowPitch) {
            return false;
        }
    }

    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC uploadDesc{};
    uploadDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    uploadDesc.Width = uploadSize;
    uploadDesc.Height = 1;
    uploadDesc.DepthOrArraySize = 1;
    uploadDesc.MipLevels = 1;
    uploadDesc.SampleDesc.Count = 1;
    uploadDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device.CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &uploadDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) {
        return false;
    }
    void* mapped = nullptr;
    if (FAILED(upload->Map(0, nullptr, &mapped))) {
        return false;
    }
    for (UINT index = 0; index < count; ++index) {
        CopyTextureRows(static_cast<uint8_t*>(mapped), footprints[index], rowCounts[index],
                        static_cast<size_t>(rowSizes[index]), sources[index]);
    }
    upload->Unmap(0, nullptr);
    return true;
}

D3D12_RESOURCE_BARRIER TextureReadBarrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    return barrier;
}

/// @note 遮蔽検知の Present-test は実 Present を行わないため、常に同期無しで投げる。
constexpr UINT kPresentSyncIntervalNoVsync = 0;

/// @note 描画用定数の容量を圧迫しないよう、バッファ転送の常駐枠を分ける。
constexpr size_t BUFFER_COPY_ARENA_BYTES_PER_FRAME = 4u * 1024u * 1024u;

/// @note GPU 用のオーバーロードは CPU スコープも記録する。CPU イベントを別に足すとスタックで重複する。
/// @see https://devblogs.microsoft.com/pix/winpixeventruntime/ Official CPU/GPU event pairing.
void EmitPixEvent(ID3D12GraphicsCommandList* commands, bool begin,
                  uint64_t color, const std::string& name)
{
    if (begin) {
        PIXBeginEvent(commands, color, "%s", name.c_str());
    }
    else {
        PIXEndEvent(commands);
    }
}

bool CheckResult(HRESULT result, const char* operation)
{
    if (SUCCEEDED(result)) {
        return true;
    }
    FBZZ_LOG_ERROR("DX12Context: %s に失敗しました (HRESULT=0x%08X)", operation,
                   static_cast<unsigned int>(result));
    return false;
}

/// @note 診断は既存モジュールの観測だけに限定し、Core の選択を変えない。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12Redistributable.html#using-the-redist OS runtime selection.
void LogLoadedRuntime()
{
    wchar_t path[32768]{};
    HMODULE module = GetModuleHandleW(L"D3D12Core.dll");
    if (!module || !GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)))) {
        FBZZ_LOG_WARN("DX12Context: actual D3D12Core module unavailable");
        return;
    }
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(path, &ignored);
    std::vector<unsigned char> buffer(size);
    void* data = nullptr;
    UINT length = 0;
    if (size && GetFileVersionInfoW(path, 0, size, buffer.data())
        && VerQueryValueW(buffer.data(), L"\\", &data, &length) && length >= sizeof(VS_FIXEDFILEINFO)) {
        const auto* version = static_cast<const VS_FIXEDFILEINFO*>(data);
        FBZZ_LOG_INFO("DX12Context: actual Core=%s version=%u.%u.%u.%u",
            util::StringUtils::ToNarrow(path).c_str(), HIWORD(version->dwFileVersionMS), LOWORD(version->dwFileVersionMS),
            HIWORD(version->dwFileVersionLS), LOWORD(version->dwFileVersionLS));
    } else {
        FBZZ_LOG_INFO("DX12Context: actual Core=%s version=unavailable", util::StringUtils::ToNarrow(path).c_str());
    }
}

} // namespace

DX12Context::~DX12Context()
{
    Shutdown();
}

void DX12Context::RetainPreparedSkinning(std::shared_ptr<const PreparedSkinningTicket> ticket)
{
    if (IsFrameOpen() && ticket) {
        auto& owners = m_frames[m_frameIndex].preparedSkinning;
        if (owners.empty() || owners.back() != ticket) {
            owners.push_back(std::move(ticket));
        }
    }
}

uint64_t DX12Context::BeginPixEvent(ID3D12GraphicsCommandList* commands,
                                   std::string_view name, uint64_t color)
{
    if (!commands) {
        return 0;
    }
    const auto emit = [commands](bool begin, uint64_t eventColor, const std::string& eventName) {
        EmitPixEvent(commands, begin, eventColor, eventName);
    };
    if (commands == m_computeList.Get() && IsComputeListOpen()) {
        return m_computePixEvents.Begin(name, color, emit);
    }
    if (commands == m_commandList.Get() && IsFrameOpen()) {
        return m_graphicsPixEvents.Begin(name, color, emit);
    }
    return 0;
}

void DX12Context::EndPixEvent(ID3D12GraphicsCommandList* commands, uint64_t token)
{
    if (!commands || token == 0) {
        return;
    }
    const auto emit = [commands](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(commands, begin, color, name);
    };
    if (commands == m_computeList.Get()) {
        m_computePixEvents.End(token, emit);
    }
    else if (commands == m_commandList.Get()) {
        m_graphicsPixEvents.End(token, emit);
    }
}

bool DX12Context::Initialize(HWND hwnd, uint32_t width, uint32_t height)
{
    m_width = width;
    m_height = height;
    FBZZ_LOG_INFO("DX12Context::Initialize: 開始 (%ux%u)", width, height);

    wchar_t hostPath[32768]{};
    const DWORD hostLength = GetModuleFileNameW(nullptr, hostPath, static_cast<DWORD>(std::size(hostPath)));
    std::string reason;
    if (!hostLength || hostLength >= std::size(hostPath)
        || !ValidateGraphicsRuntimePackage(std::filesystem::path(hostPath), reason)) {
        FBZZ_LOG_ERROR("DX12Context: Agility package validation failed: %s", reason.c_str());
        return false;
    }
    std::error_code packageError;
    if (gpuvalidation::IsExplicitlyRequested()
        && !std::filesystem::is_regular_file(std::filesystem::path(hostPath).parent_path() / "D3D12/d3d12SDKLayers.dll", packageError)) {
        FBZZ_LOG_ERROR("DX12Context: FBZZ_GPU_VALIDATION=1 requires D3D12/d3d12SDKLayers.dll beside the host");
        return false;
    }
    if (!gpuvalidation::InitializeD3D12()) {
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: requested Agility %s (SDK=%u), validation=%s",
        runtimecontract::PACKAGE_VERSION, runtimecontract::SDK_VERSION, gpuvalidation::IsActive() ? "active" : "inactive");

    // 各ステップの成否をログに残す。起動時サイレントクラッシュの切り分け用に、
    // 「直前に出た INFO の次の段階で落ちている」と特定できるようにする。
    if (!CreateFactoryAndDevice(hwnd)) { FBZZ_LOG_ERROR("DX12Context: CreateFactoryAndDevice 失敗"); return false; }
    FBZZ_LOG_INFO("DX12Context: [1/6] Factory/Device/Queue OK");
    if (!CreateSwapChain(hwnd))        { FBZZ_LOG_ERROR("DX12Context: CreateSwapChain 失敗"); return false; }
    FBZZ_LOG_INFO("DX12Context: [2/6] SwapChain OK");
    if (!CreateDescriptorHeaps())      { FBZZ_LOG_ERROR("DX12Context: CreateDescriptorHeaps 失敗"); return false; }
    FBZZ_LOG_INFO("DX12Context: [3/6] Descriptor Heaps OK");
    if (!CreateBackBuffers())          { FBZZ_LOG_ERROR("DX12Context: CreateBackBuffers 失敗"); return false; }
    FBZZ_LOG_INFO("DX12Context: [4/6] Back Buffers OK");
    if (!CreateDepthBuffer())          { FBZZ_LOG_ERROR("DX12Context: CreateDepthBuffer 失敗"); return false; }
    FBZZ_LOG_INFO("DX12Context: [5/6] Depth Buffer OK");
    if (!CreateCommandsAndFence())     { FBZZ_LOG_ERROR("DX12Context: CreateCommandsAndFence 失敗"); return false; }
    // 確保できないときは転送ごとの Upload Heap で継続する。
    // バッファー転送は固定予算を保ち、超過分は従来どおりフェンス付きの一時転送へ回す。
    (void)m_bufferCopyArena.Initialize(m_device.Get(), BUFFER_COPY_ARENA_BYTES_PER_FRAME,
        BUFFER_COPY_ARENA_BYTES_PER_FRAME);
    FBZZ_LOG_INFO("DX12Context: [6/6] Commands/Fence OK — Initialize 完了");
    return true;
}

bool DX12Context::CreateFactoryAndDevice(HWND hwnd)
{
    (void)hwnd;
    UINT flags = 0;
#if defined(FBZZ_GPU_VALIDATION)
    if (gpuvalidation::IsActive()) {
        flags |= DXGI_CREATE_FACTORY_DEBUG;
    }
#endif
    HRESULT factoryResult = CreateDXGIFactory2(flags, IID_PPV_ARGS(&m_factory));
#if defined(FBZZ_GPU_VALIDATION)
    if (FAILED(factoryResult) && (flags & DXGI_CREATE_FACTORY_DEBUG) != 0) {
        if (gpuvalidation::IsExplicitlyRequested()) {
            FBZZ_LOG_ERROR("DX12Context: explicitly requested DXGI validation unavailable (HRESULT=0x%08X)", static_cast<unsigned int>(factoryResult));
            return false;
        }
        // 検証つきの Factory は «グラフィックス ツール» が入っていない機械では作れない。
        // 検証が無いだけで動く構成を、起動できない構成にしない。
        FBZZ_LOG_WARN("DX12Context: 検証つき DXGI Factory を作れません "
                      "(オプション機能「グラフィックス ツール」未導入?)。検証なしで続行します");
        flags &= ~static_cast<UINT>(DXGI_CREATE_FACTORY_DEBUG);
        factoryResult = CreateDXGIFactory2(flags, IID_PPV_ARGS(&m_factory));
    }
#endif
    if (!CheckResult(factoryResult, "DXGI Factory の生成")) {
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: DXGI Factory 生成 OK (flags=0x%X)", flags);

    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    HRESULT deviceResult = S_OK;
    const auto createDevice = [this, &deviceResult](IDXGIAdapter* candidate) {
        deviceResult = D3D12CreateDevice(candidate, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device));
        if (deviceResult == D3D12_ERROR_INVALID_REDIST) {
            FBZZ_LOG_ERROR("DX12Context: D3D12_ERROR_INVALID_REDIST; requested Agility=%s SDK=%u path=%s HRESULT=0x%08X",
                runtimecontract::PACKAGE_VERSION, runtimecontract::SDK_VERSION, runtimecontract::SDK_PATH,
                static_cast<unsigned int>(deviceResult));
        }
        return SUCCEEDED(deviceResult);
    };
    // --warp はソフトウェアラスタライザ。GPU の無い CI で Playtest を回すための口 (Docs/design/ai-verification-loop.md)。
    if (wcsstr(GetCommandLineW(), L"--warp") != nullptr) {
        Microsoft::WRL::ComPtr<IDXGIAdapter> warp;
        if (SUCCEEDED(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))
            && createDevice(warp.Get())) {
            FBZZ_LOG_INFO("DX12Context: アダプター選択 [WARP] (--warp)");
        } else {
            FBZZ_LOG_ERROR("DX12Context: --warp が指定されたが WARP デバイスを作れません");
            return false;
        }
    }
    for (UINT index = 0; !m_device && m_factory->EnumAdapterByGpuPreference(
             index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND; ++index) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0
            && createDevice(adapter.Get())) {
            FBZZ_LOG_INFO("DX12Context: アダプター選択 [%ls] (VRAM=%lluMB)",
                          desc.Description,
                          static_cast<unsigned long long>(desc.DedicatedVideoMemory / (1024ull * 1024ull)));
            break;
        }
        if (deviceResult == D3D12_ERROR_INVALID_REDIST) {
            return false;
        }
        adapter.Reset();
    }
    if (!m_device && !createDevice(nullptr)) {
        FBZZ_LOG_ERROR("DX12Context: DirectX 12 対応デバイスが見つかりません");
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: D3D12 Device 生成 OK");
    LogLoadedRuntime();
    Microsoft::WRL::ComPtr<IDXGIAdapter1> selectedAdapter;
    LARGE_INTEGER driverVersion{};
    // IDXGIDevice の UMD 版は WDDM 2.3 以降 D3D9 / 11 / 12 の共通ドライバー版を返す。
    /// @see https://learn.microsoft.com/windows/win32/api/dxgi/nf-dxgi-idxgiadapter-checkinterfacesupport pUMDVersion.
    if (SUCCEEDED(m_factory->EnumAdapterByLuid(m_device->GetAdapterLuid(), IID_PPV_ARGS(&selectedAdapter)))
        && SUCCEEDED(selectedAdapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driverVersion))) {
        FBZZ_LOG_INFO("DX12Context: driver version=%u.%u.%u.%u",
            HIWORD(driverVersion.HighPart), LOWORD(driverVersion.HighPart),
            HIWORD(driverVersion.LowPart), LOWORD(driverVersion.LowPart));
    } else {
        FBZZ_LOG_INFO("DX12Context: driver version=unavailable");
    }

    // OS/runtime は未知の Shader Model を `E_INVALIDARG` で拒否するため新しい順に照会する。
    // コンパイル可能な SM と実機で実行可能な SM は別物で、DXR パスの安全な縮退に使う。
    constexpr D3D_SHADER_MODEL shaderModels[] = {
        D3D_SHADER_MODEL_6_8, D3D_SHADER_MODEL_6_7, D3D_SHADER_MODEL_6_6,
        D3D_SHADER_MODEL_6_5, D3D_SHADER_MODEL_6_4, D3D_SHADER_MODEL_6_3,
        D3D_SHADER_MODEL_6_2, D3D_SHADER_MODEL_6_1, D3D_SHADER_MODEL_6_0,
        D3D_SHADER_MODEL_5_1
    };
    for (const D3D_SHADER_MODEL candidate : shaderModels) {
        D3D12_FEATURE_DATA_SHADER_MODEL shaderModel{candidate};
        if (SUCCEEDED(m_device->CheckFeatureSupport(
                D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel)))) {
            m_highestShaderModel = shaderModel.HighestShaderModel;
            break;
        }
    }
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_d3d12_options3 D3D12_FEATURE_DATA_D3D12_OPTIONS3。
    D3D12_FEATURE_DATA_D3D12_OPTIONS3 viewOptions{};
    m_viewInstancingTier = D3D12_VIEW_INSTANCING_TIER_NOT_SUPPORTED;
    if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &viewOptions, sizeof(viewOptions)))) {
        m_viewInstancingTier = viewOptions.ViewInstancingTier;
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS5 raytracingOptions{};
    if (SUCCEEDED(m_device->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS5, &raytracingOptions, sizeof(raytracingOptions)))) {
        m_raytracingTier = raytracingOptions.RaytracingTier;
    }

    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_d3d12_options7 MeshShaderTier.
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 meshOptions{};
    if (SUCCEEDED(m_device->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS7, &meshOptions, sizeof(meshOptions)))) {
        m_meshShaderTier = meshOptions.MeshShaderTier;
    }

    // bindless (`ResourceDescriptorHeap`) は «SM 6.6 以上» と «Resource Binding Tier 3»
    // の両方が要る。片方でも欠けるとルートシグネチャの生成自体が `E_INVALIDARG` で
    // 落ちるため、フラグを立てる前に実機能力で確定させる。
    D3D12_FEATURE_DATA_D3D12_OPTIONS bindingOptions{};
    if (SUCCEEDED(m_device->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS, &bindingOptions, sizeof(bindingOptions)))) {
        m_resourceBindingTier = bindingOptions.ResourceBindingTier;
    }

    const unsigned int shaderModelMajor = (static_cast<unsigned int>(m_highestShaderModel) >> 4u) & 0xFu;
    const unsigned int shaderModelMinor = static_cast<unsigned int>(m_highestShaderModel) & 0xFu;
    FBZZ_LOG_INFO("DX12Context: Shader Model %u.%u / DXR Tier %u.%u / Inline RayQuery=%s",
                  shaderModelMajor, shaderModelMinor,
                  static_cast<unsigned int>(m_raytracingTier) / 10u,
                  static_cast<unsigned int>(m_raytracingTier) % 10u,
                  SupportsInlineRaytracing() ? "対応" : "非対応");
    FBZZ_LOG_INFO("DX12Context: Resource Binding Tier %u / Bindless=%s",
                  static_cast<unsigned int>(m_resourceBindingTier),
                  SupportsBindless() ? "対応" : "非対応 (ディスクリプタテーブル経路のみ)");
    FBZZ_LOG_INFO("DX12Context: Mesh Shader Tier %u / MeshShaders=%s",
                  static_cast<unsigned int>(m_meshShaderTier),
                  SupportsMeshShaders() ? "対応" : "非対応");
    if (m_highestShaderModel < D3D_SHADER_MODEL_6_8) {
        FBZZ_LOG_ERROR("DX12Context: このエンジンは DXC / SM 6.8 を要求します。"
                       "この GPU / ドライバーでは起動できません (DirectX 11 サポートは v1.0 で終了)");
        return false;
    }
    // マテリアルシェーダーは `ResourceDescriptorHeap` を `FBZZ_TEX2D` 経由で無条件に引く。
    // 非対応のまま起動を許すと、原因が見えない «何も貼られていない» 描画になるため、
    // 起動時に不足を名指しして止める。
    if (!SupportsBindless()) {
        FBZZ_LOG_ERROR("DX12Context: このエンジンは bindless (Resource Binding Tier 3) を要求します。"
                       "この GPU / ドライバーは Tier %u までです (Docs/design/bindless.md)",
                       static_cast<unsigned int>(m_resourceBindingTier));
        return false;
    }

#if defined(FBZZ_GPU_VALIDATION)
    Microsoft::WRL::ComPtr<ID3D12InfoQueue> infoQueue;
    if (gpuvalidation::IsActive() && SUCCEEDED(m_device.As(&infoQueue))) {
        // DX11 と同じ方針: 検証は維持し読み出しは終了時の 1 回だけにする。D3D12 は
        // リソース遷移・ディスクリプタ操作の通知が多く、毎フレーム読み出すと
        // Development/Debug の CPU コストが Release と大きく離れる。
        const BOOL breakOnError = gpuvalidation::ShouldBreakOnError() ? TRUE : FALSE;
        // メッセージ 1 件ごとの `OutputDebugString` はデバッガー接続時ミリ秒級のため、
        // 溜めて `Shutdown()` で一度に読む (DX11 側と同じ理由)。
        infoQueue->SetMuteDebugOutput(TRUE);
        infoQueue->SetMessageCountLimit(
            static_cast<UINT64>(gpuvalidation::kMaxStoredMessages));
        infoQueue->ClearStoredMessages();
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, breakOnError);
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, breakOnError);
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_WARNING, FALSE);
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_INFO, FALSE);
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_MESSAGE, FALSE);

        // WARNING 以上は残す (解放漏れ・状態違反はここに出る)。実況になる 2 つだけ止める。
        D3D12_MESSAGE_SEVERITY denySeverities[] = {
            D3D12_MESSAGE_SEVERITY_INFO,
            D3D12_MESSAGE_SEVERITY_MESSAGE,
        };
        D3D12_INFO_QUEUE_FILTER filter{};
        filter.DenyList.NumSeverities = static_cast<UINT>(std::size(denySeverities));
        filter.DenyList.pSeverityList = denySeverities;
        infoQueue->AddStorageFilterEntries(&filter);
    }
#endif

    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (!CheckResult(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_commandQueue)),
                     "Direct Queue の生成")) {
        return false;
    }

    BOOL tearing = FALSE;
    m_allowTearing = SUCCEEDED(m_factory->CheckFeatureSupport(
        DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) && tearing;
    FBZZ_LOG_INFO("DX12Context: Present VSync=%s / tearing=%s",
                  m_vsync ? "ON" : "OFF", m_allowTearing ? "ON" : "OFF");
    return true;
}

bool DX12Context::CreateSwapChain(HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = m_width;
    desc.Height = m_height;
    desc.Format = BACK_BUFFER_FORMAT;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = BACK_BUFFER_COUNT;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Flags = m_allowTearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain;
    if (!CheckResult(m_factory->CreateSwapChainForHwnd(
            m_commandQueue.Get(), hwnd, &desc, nullptr, nullptr, &swapChain), "SwapChain の生成")) {
        return false;
    }
    m_factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    return CheckResult(swapChain.As(&m_swapChain), "IDXGISwapChain3 の取得");
}

bool DX12Context::CreateDescriptorHeaps()
{
    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = BACK_BUFFER_COUNT;
    if (!CheckResult(m_device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&m_rtvHeap)), "RTV Heap の生成")) {
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC dsvDesc{};
    dsvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    dsvDesc.NumDescriptors = 1;
    if (!CheckResult(m_device->CreateDescriptorHeap(&dsvDesc, IID_PPV_ARGS(&m_dsvHeap)), "DSV Heap の生成")) {
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
    srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.NumDescriptors = IMGUI_DESCRIPTOR_CAPACITY;
    srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (!CheckResult(m_device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&m_imguiSrvHeap)), "ImGui SRV Heap の生成")) {
        return false;
    }

    // bindless 一本になったので、このヒープは永続レンジそのもの。
    // 添字はヒープ先頭からの位置 (`BINDLESS_HEAP_BASE` = 0)。
    srvDesc.NumDescriptors = BINDLESS_HEAP_BASE + BINDLESS_DESCRIPTOR_CAPACITY;
    if (!CheckResult(m_device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&m_resourceSrvHeap)), "Resource SRV Heap の生成")) {
        return false;
    }

    // bindless では «束縛されていない» を添字 `INVALID_BINDLESS_INDEX` で表すため、
    // null ビューは要らない。

    m_srvIncrement = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    m_rtvIncrement = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    return true;
}

bool DX12Context::CreateBackBuffers()
{
    D3D12_CPU_DESCRIPTOR_HANDLE handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (uint32_t index = 0; index < BACK_BUFFER_COUNT; ++index) {
        if (!CheckResult(m_swapChain->GetBuffer(index, IID_PPV_ARGS(&m_backBuffers[index])),
                         "BackBuffer の取得")) {
            return false;
        }
        m_device->CreateRenderTargetView(m_backBuffers[index].Get(), nullptr, handle);
        handle.ptr += m_rtvIncrement;
    }
    m_backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    return true;
}

bool DX12Context::CreateDepthBuffer()
{
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = m_width;
    desc.Height = m_height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DEPTH_FORMAT;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = DEPTH_FORMAT;
    clear.DepthStencil.Depth = 1.0f;
    if (!CheckResult(m_device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear,
            IID_PPV_ARGS(&m_depthBuffer)), "DepthBuffer の生成")) {
        return false;
    }
    m_device->CreateDepthStencilView(m_depthBuffer.Get(), nullptr, GetDsv());
    return true;
}

bool DX12Context::CreateCommandsAndFence()
{
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-createcommandsignature Command signature arguments and byte stride.
    D3D12_INDIRECT_ARGUMENT_DESC indexedArgument{};
    indexedArgument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC indexedSignature{};
    indexedSignature.ByteStride = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
    indexedSignature.NumArgumentDescs = 1;
    indexedSignature.pArgumentDescs = &indexedArgument;
    if (FAILED(m_device->CreateCommandSignature(&indexedSignature, nullptr,
                                                 IID_PPV_ARGS(&m_drawIndexedCommandSignature)))) {
        FBZZ_LOG_WARN("DX12Context: DRAW_INDEXED command signature を作成できません");
    }
    if (SupportsMeshShaders()) {
        D3D12_INDIRECT_ARGUMENT_DESC meshArgument{};
        meshArgument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
        D3D12_COMMAND_SIGNATURE_DESC meshSignature{};
        meshSignature.ByteStride = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
        meshSignature.NumArgumentDescs = 1;
        meshSignature.pArgumentDescs = &meshArgument;
        if (FAILED(m_device->CreateCommandSignature(&meshSignature, nullptr,
                                                     IID_PPV_ARGS(&m_dispatchMeshCommandSignature)))) {
            FBZZ_LOG_WARN("DX12Context: DISPATCH_MESH command signature を作成できません");
        }
    }

    for (FrameResource& frame : m_frames) {
        if (!CheckResult(m_device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator)), "CommandAllocator の生成")) {
            return false;
        }
    }
    if (!CheckResult(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
            m_frames[0].allocator.Get(), nullptr, IID_PPV_ARGS(&m_commandList)), "CommandList の生成")) {
        return false;
    }
    if (!CheckResult(m_commandList->Close(), "CommandList::Close (初期化)")) {
        return false;
    }
    if (!CheckResult(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "Fence の生成")) {
        return false;
    }
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (m_fenceEvent == nullptr) {
        return false;
    }
    if (!CheckResult(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE,
            IID_PPV_ARGS(&m_synchronousFence)), "Synchronous Fence の生成")) {
        return false;
    }
    m_synchronousFenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (m_synchronousFenceEvent == nullptr) {
        return false;
    }
    m_nextSynchronousFenceValue = 1;

    // 非同期テクスチャ転送の専用コピーキュー。作れなくても起動は止めず、描画キューでの転送へ倒す。
    // `FBZZ_COPY_QUEUE=0` で使わない構成を試せる (検証レイヤーでの切り分け用)。
    D3D12_COMMAND_QUEUE_DESC copyDesc{};
    copyDesc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    if (SUCCEEDED(m_device->CreateCommandQueue(&copyDesc, IID_PPV_ARGS(&m_copyQueue)))
        && SUCCEEDED(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_copyFence)))) {
        wchar_t value[8]{};
        if (GetEnvironmentVariableW(L"FBZZ_COPY_QUEUE", value, 8) > 0 && value[0] == L'0') {
            m_useCopyQueue = false;
        }
        FBZZ_LOG_INFO("DX12Context: コピーキュー %s", m_useCopyQueue ? "有効" : "無効 (FBZZ_COPY_QUEUE=0)");
    } else {
        m_copyQueue.Reset();
        m_copyFence.Reset();
        FBZZ_LOG_WARN("DX12Context: コピーキューを作れません。テクスチャ転送は描画キューで行います");
    }

    // 画面空間 Compute をジオメトリ描画と重ねるためのキュー。使うかどうかを決めるのは
    // RenderSettings::asyncCompute (既定 false) で、ここは «機械が持っているか» だけを見る。
    // `FBZZ_ASYNC_COMPUTE=0` は機械側の強制停止 (検証レイヤーでの切り分け用)。
    /// @see Docs/design/async-compute.md
    D3D12_COMMAND_QUEUE_DESC computeDesc{};
    computeDesc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    bool computeReady = SUCCEEDED(m_device->CreateCommandQueue(&computeDesc, IID_PPV_ARGS(&m_computeQueue)))
                     && SUCCEEDED(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_computeFence)));
    if (computeReady) {
        for (auto& allocator : m_computeAllocators) {
            if (FAILED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,
                                                        IID_PPV_ARGS(&allocator)))) {
                computeReady = false;
                break;
            }
        }
    }
    if (computeReady) {
        computeReady = SUCCEEDED(m_device->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_COMPUTE, m_computeAllocators[0].Get(), nullptr,
            IID_PPV_ARGS(&m_computeList)));
    }
    if (computeReady) {
        computeReady = CheckResult(m_computeList->Close(), "ComputeList::Close (初期化)");
    }
    if (computeReady) {
        wchar_t value[8]{};
        if (GetEnvironmentVariableW(L"FBZZ_ASYNC_COMPUTE", value, 8) > 0 && value[0] == L'0') {
            m_useAsyncCompute = false;
        }
        FBZZ_LOG_INFO("DX12Context: コンピュートキュー %s",
                      m_useAsyncCompute ? "利用可" : "無効 (FBZZ_ASYNC_COMPUTE=0)");
    } else {
        m_computeQueue.Reset();
        m_computeFence.Reset();
        m_computeList.Reset();
        for (auto& allocator : m_computeAllocators) {
            allocator.Reset();
        }
        FBZZ_LOG_WARN("DX12Context: コンピュートキューを作れません。Compute は描画キューで行います");
    }
    return true;
}

uint64_t DX12Context::SplitGraphicsList()
{
    if (m_recordingPhase != RecordingPhase::GRAPHICS) {
        return 0;
    }
    const auto emit = [this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_commandList.Get(), begin, color, name);
    };
    // PIX の GPU スコープはリストをまたげないため、Reset 後は論理名からスコープを開き直す。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-close Command-list recording boundary.
    m_graphicsPixEvents.Suspend(emit);
    if (!CheckResult(m_commandList->Close(), "CommandList::Close (分割)")) {
        AbortFrameRecording();
        (void)SignalFrameFence();
        return 0;
    }

    ID3D12CommandList* lists[] = { m_commandList.Get() };
    m_commandQueue->ExecuteCommandLists(1, lists);
    // 次の Reset が失敗しても、投入済みの描画と先行するコンピュートの待機を回収できるようにする。
    const uint64_t value = SignalFrameFence();
    if (value == 0) {
        AbortFrameRecording();
        return 0;
    }

    // アロケーターは Reset しない。投入したリストがまだその記録メモリを読んでいる。
    if (!CheckResult(m_commandList->Reset(m_frames[m_frameIndex].allocator.Get(), nullptr),
                     "CommandList::Reset (分割)")) {
        AbortFrameRecording();
        return 0;
    }
    // Reset で全パイプライン状態が落ちた。束縛の記憶を持つ側へ知らせる。
    ++m_graphicsCommandListSerial;
    MarkPipelineStateDirty();
    m_graphicsPixEvents.Resume(emit);
    return value;
}

ID3D12GraphicsCommandList* DX12Context::BeginComputeList(uint64_t waitGraphicsFenceValue)
{
    if (!SupportsAsyncCompute() || m_recordingPhase != RecordingPhase::GRAPHICS) {
        return nullptr;
    }
    if (!CheckResult(m_computeList->Reset(m_computeAllocators[m_frameIndex].Get(), nullptr),
                     "ComputeList::Reset")) {
        return nullptr;
    }
    if (waitGraphicsFenceValue != 0 && !CheckResult(m_computeQueue->Wait(m_fence.Get(), waitGraphicsFenceValue),
            "ComputeQueue::Wait (graphics)")) {
        // 投入前なので、この区間は描画キューで記録し直せる。
        (void)CheckResult(m_computeList->Close(), "ComputeList::Close (wait failed)");
        return nullptr;
    }
    m_recordingPhase = RecordingPhase::ASYNC_COMPUTE;
    m_computePixEvents.Resume([this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_computeList.Get(), begin, color, name);
    });
    return m_computeList.Get();
}

void DX12Context::EndComputeList()
{
    if (!IsComputeListOpen()) {
        return;
    }
    m_computePixEvents.Discard([this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_computeList.Get(), begin, color, name);
    });
    if (!CheckResult(m_computeList->Close(), "ComputeList::Close")) {
        AbortFrameRecording();
        (void)SignalFrameFence();
        return;
    }

    ID3D12CommandList* lists[] = { m_computeList.Get() };
    m_computeQueue->ExecuteCommandLists(1, lists);
    m_computeSubmissionPending = true;
    if (!JoinSubmittedCompute()) {
        AbortFrameRecording();
        return;
    }
    m_recordingPhase = RecordingPhase::GRAPHICS;
}

bool DX12Context::JoinSubmittedCompute()
{
    if (!m_computeSubmissionPending) {
        return true;
    }

    const uint64_t value = m_nextComputeFenceValue++;
    if (!CheckResult(m_computeQueue->Signal(m_computeFence.Get(), value), "ComputeQueue::Signal")) {
        return false;
    }
    // Signal できた値だけを待つ。以降の描画フェンスはコンピュート完了も含む。
    if (!CheckResult(m_commandQueue->Wait(m_computeFence.Get(), value), "CommandQueue::Wait (compute)")) {
        return false;
    }
    m_computeSubmissionPending = false;
    return true;
}

uint64_t DX12Context::SignalFrameFence()
{
    const uint64_t value = m_nextFenceValue++;
    if (!CheckResult(m_commandQueue->Signal(m_fence.Get(), value), "CommandQueue::Signal (frame)")) {
        return 0;
    }
    m_frames[m_frameIndex].fenceValue = value;
    return value;
}

void DX12Context::AbortFrameRecording()
{
    m_graphicsPixEvents.Discard([this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_commandList.Get(), begin, color, name);
    });
    if (IsComputeListOpen()) {
        m_computePixEvents.Discard([this](bool begin, uint64_t color, const std::string& name) {
            EmitPixEvent(m_computeList.Get(), begin, color, name);
        });
    }

    // 捨てたリストの遷移が CPU 側の追跡に残るため、同じコンテキストでの記録再開を止める。
    m_recordingPhase = RecordingPhase::FAILED;
}

bool DX12Context::BeginFrame()
{
    FBZZ_PROFILE_SCOPE("DX12Frame::Begin");
    if (m_recordingPhase != RecordingPhase::IDLE || !m_swapChain || m_suspended) {
        return false;
    }
    // 通常は遮蔽中の記録を止める。バッチの画面外出力では Present-test を迂回して処理を続ける。
    if (m_occluded && !m_renderWhenOccluded) {
        // `DXGI_PRESENT_TEST` は実 Present せず可視性だけ確認する。
        if (m_swapChain->Present(kPresentSyncIntervalNoVsync, DXGI_PRESENT_TEST) != S_OK) {
            return false;
        }
        m_occluded = false;
    }
    if (m_resizePending) {
        const uint32_t width = m_pendingWidth;
        const uint32_t height = m_pendingHeight;
        m_resizePending = false;
        if (!ApplyResize(width, height)) {
            return false;
        }
    }
    FrameResource& frame = m_frames[m_frameIndex];
    {
        FBZZ_PROFILE_SCOPE("DX12Frame::WaitForFence");
        if (!WaitForFence(frame.fenceValue)) {
            return false;
        }
    }
    {
        FBZZ_PROFILE_SCOPE("DX12Frame::RetireResources");
        CollectDeferredReleases();
    }
    // 描画フェンスがコンピュートの完了も含むので、両方のアロケーターを再利用できる。
    if (auto* computeAllocator = m_computeAllocators[m_frameIndex].Get();
        computeAllocator && !CheckResult(computeAllocator->Reset(), "ComputeAllocator::Reset")) {
        return false;
    }
    if (!CheckResult(frame.allocator->Reset(), "CommandAllocator::Reset")
        || !CheckResult(m_commandList->Reset(frame.allocator.Get(), nullptr), "CommandList::Reset")) {
        return false;
    }
    m_frameResources[m_frameIndex].clear();
    m_bufferCopyArena.BeginFrame(m_frameIndex);
    frame.preparedSkinning.clear();
    ++m_graphicsCommandListSerial;
    m_backBufferWritten = false;
    RecordPostCopyBarriers();

    m_backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    TransitionBackBuffer(D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto rtv = GetCurrentRtv();
    const auto dsv = GetDsv();
    m_commandList->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f};
    D3D12_RECT scissor{0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height)};
    m_commandList->RSSetViewports(1, &viewport);
    m_commandList->RSSetScissorRects(1, &scissor);
    m_recordingPhase = RecordingPhase::GRAPHICS;
    m_graphicsPixEvents.Resume([this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_commandList.Get(), begin, color, name);
    });
    return true;
}

uint64_t DX12Context::EndFrame()
{
    FBZZ_PROFILE_SCOPE("DX12Frame::End");
    if (!IsFrameOpen()) {
        return 0;
    }
    if (IsComputeListOpen()) {
        FBZZ_LOG_ERROR("DX12Context: コンピュートの記録を閉じる前にフレームが終了しました");
        AbortFrameRecording();
        (void)SignalFrameFence();
        return 0;
    }
    TransitionBackBuffer(D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    m_graphicsPixEvents.Discard([this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_commandList.Get(), begin, color, name);
    });
    if (!CheckResult(m_commandList->Close(), "CommandList::Close")) {
        AbortFrameRecording();
        // 未提出の描画は捨てるが、既に積んだコンピュート待機まではフェンスで回収する。
        (void)SignalFrameFence();
        return 0;
    }
    ID3D12CommandList* lists[] = {m_commandList.Get()};
    {
        const profiler::frame_timeline::Scope timelineSubmit(profiler::frame_timeline::Event::QUEUE_SUBMIT);
        m_commandQueue->ExecuteCommandLists(1, lists);
    }
    const uint64_t fenceValue = SignalFrameFence();
    if (fenceValue == 0) {
        AbortFrameRecording();
        return 0;
    }
    m_recordingPhase = RecordingPhase::IDLE;
    // 画面外出力を継続する呼び手では、表示更新のないフレームも GPU 送信とフェンス更新は完了させる。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-present Present submits the next image for display.
    if (m_renderWhenOccluded && !m_backBufferWritten) {
        m_frameIndex = (m_frameIndex + 1) % FRAME_COUNT;
        return fenceValue;
    }
    const UINT syncInterval = m_vsync ? 1u : 0u;
    const UINT presentFlags = (!m_vsync && m_allowTearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    HRESULT presentResult;
    {
        FBZZ_PROFILE_SCOPE("DX12Frame::Present");
        const profiler::frame_timeline::Scope timelinePresent(profiler::frame_timeline::Event::PRESENT, {}, syncInterval);
        presentResult = m_swapChain->Present(syncInterval, presentFlags);
    }
    if (presentResult == DXGI_STATUS_OCCLUDED) {
        // 遮蔽開始。次フレームは `BeginFrame` の Present-test 復帰待ちへ回す (エラーではない)。
        m_occluded = true;
    } else if (FAILED(presentResult)) {
        const HRESULT removedReason = m_device ? m_device->GetDeviceRemovedReason() : presentResult;
        FBZZ_LOG_ERROR("DX12Context: Present失敗 (HRESULT=0x%08X, RemovedReason=0x%08X)",
                       static_cast<unsigned int>(presentResult),
                       static_cast<unsigned int>(removedReason));
    } else {
        m_occluded = false;
    }
    m_frameIndex = (m_frameIndex + 1) % FRAME_COUNT;
    return fenceValue;
}

void DX12Context::Resize(uint32_t width, uint32_t height)
{
    if (!m_swapChain) {
        return;
    }
    if (width == 0 || height == 0) {
        m_suspended = true;
        m_pendingWidth = width;
        m_pendingHeight = height;
        return;
    }
    m_suspended = false;
    if (width == m_width && height == m_height) {
        // リサイズドラッグ中は 1 フレームに何度も `WM_SIZE` が届く。途中サイズで
        // `m_resizePending` を立てた後に元の寸法へ戻された場合、ここで素通しすると
        // 古い中間サイズが次の `BeginFrame` で適用されてしまう。
        m_resizePending = false;
        return;
    }
    if (IsFrameOpen()) {
        m_resizePending = true;
        m_pendingWidth = width;
        m_pendingHeight = height;
        return;
    }
    m_resizePending = false;
    ApplyResize(width, height);
}

bool DX12Context::ApplyResize(uint32_t width, uint32_t height)
{
    if (!m_swapChain || m_recordingPhase == RecordingPhase::FAILED || width == 0 || height == 0) {
        return false;
    }
    if (!TryFlush()) {
        return false;
    }
    m_depthBuffer.Reset();
    for (auto& buffer : m_backBuffers) {
        buffer.Reset();
    }
    const UINT flags = m_allowTearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    if (!CheckResult(m_swapChain->ResizeBuffers(BACK_BUFFER_COUNT, width, height, BACK_BUFFER_FORMAT, flags),
                     "SwapChain::ResizeBuffers")) {
        return false;
    }
    m_width = width;
    m_height = height;
    return CreateBackBuffers() && CreateDepthBuffer();
}

void DX12Context::Flush()
{
    (void)TryFlush();
}

bool DX12Context::TryFlush()
{
    if (!m_commandQueue || !m_fence) {
        return false;
    }
    // 記録中のリストは未提出。退役用に予約した値を完了扱いにすると、記録済みコマンドが使う資源を早く解放してしまう。
    if (IsFrameOpen()) {
        return WaitForSynchronousQueue();
    }

    // 同期に失敗したフレームの破棄時も、投入済みコンピュートを描画フェンスで待てるようにする。
    if (m_recordingPhase == RecordingPhase::FAILED) {
        if (!JoinSubmittedCompute()) {
            return false;
        }
        const uint64_t value = SignalFrameFence();
        return value != 0 && WaitForFence(value);
    }
    const uint64_t value = m_nextFenceValue++;
    return CheckResult(m_commandQueue->Signal(m_fence.Get(), value), "CommandQueue::Signal (flush)")
        && WaitForFence(value);
}

void DX12Context::Shutdown()
{
    m_computePixEvents.Discard([this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_computeList.Get(), begin, color, name);
    });
    m_graphicsPixEvents.Discard([this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_commandList.Get(), begin, color, name);
    });
    if (m_commandQueue) {
        Flush();
    }
    FlushCopyQueue();
    m_pendingPostCopyBarriers.clear();
    m_copyFence.Reset();
    m_copyQueue.Reset();
    if (m_fenceEvent) {
        CloseHandle(m_fenceEvent);
        m_fenceEvent = nullptr;
    }
    if (m_synchronousFenceEvent) {
        CloseHandle(m_synchronousFenceEvent);
        m_synchronousFenceEvent = nullptr;
    }
    m_recordingPhase = RecordingPhase::IDLE;
    m_computeSubmissionPending = false;
    m_depthBuffer.Reset();
    m_dispatchMeshCommandSignature.Reset();
    m_drawIndexedCommandSignature.Reset();
    for (auto& buffer : m_backBuffers) {
        buffer.Reset();
    }
    m_imguiSrvHeap.Reset();
    m_resourceSrvHeap.Reset();
    m_cpuResourceDescriptorPages.clear();
    m_cpuResourceDescriptorFreeList.clear();
    m_cpuResourceDescriptorNext = 0;
    m_dsvHeap.Reset();
    m_rtvHeap.Reset();
    m_fence.Reset();
    m_synchronousFence.Reset();
    m_commandList.Reset();
    for (auto& frame : m_frames) {
        frame.preparedSkinning.clear();
        frame.allocator.Reset();
        frame.fenceValue = 0;
    }
    for (auto& uploads : m_frameResources) {
        uploads.clear();
    }
    m_bufferCopyArena.Shutdown();
    m_deferredResources.clear();
    m_pendingUploads.clear();
    // 永続 bindless の台帳もヒープと一緒に捨てる。残すと再初期化後に «存在しないヒープの
    // 添字» を配ってしまい、デバイスロストからの復帰で真っ黒に描画される形で出る。
    m_bindlessNextSlot = 0;
    m_bindlessExhaustionReported = false;
    m_bindlessFreeList.clear();
    m_bindlessPendingFrees.clear();
    m_swapChain.Reset();
    m_commandQueue.Reset();

#if defined(FBZZ_GPU_VALIDATION)
    // デバイスを手放す前に、溜まった検証メッセージを回収する。
    if (m_device) {
        Microsoft::WRL::ComPtr<ID3D12InfoQueue> infoQueue;
        if (SUCCEEDED(m_device.As(&infoQueue))) {
            gpuvalidation::DrainStoredMessages(*infoQueue.Get(), "DX12Context");
        }
    }
#endif

    m_device.Reset();
    m_meshShaderTier = D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
    m_factory.Reset();

#if defined(FBZZ_GPU_VALIDATION)
    gpuvalidation::ReportLiveObjects(DXGI_DEBUG_D3D12, "D3D12");
#endif
}

bool DX12Context::WaitForFence(uint64_t value)
{
    if (!m_fence || !m_fenceEvent) {
        return false;
    }
    // デバイス削除の通知は、フェンスが要求値に到達したという意味ではない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12fence-getcompletedvalue ID3D12Fence::GetCompletedValue の戻り値。
    uint64_t completed = m_fence->GetCompletedValue();
    if (completed == UINT64_MAX) {
        FBZZ_LOG_ERROR("DX12Context: 描画フェンスの確認中にデバイスが削除されました");
        return false;
    }
    if (completed >= value) {
        return true;
    }

    auto context = profiler::frame_timeline::CurrentContext();
    context.targetSerial = value;
    const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::FENCE_WAIT, context);
    if (!CheckResult(m_fence->SetEventOnCompletion(value, m_fenceEvent), "Fence::SetEventOnCompletion")) {
        return false;
    }
    const DWORD waitResult = WaitForSingleObject(m_fenceEvent, INFINITE);
    completed = m_fence->GetCompletedValue();
    if (waitResult == WAIT_OBJECT_0 && completed != UINT64_MAX && completed >= value) {
        return true;
    }
    FBZZ_LOG_ERROR("DX12Context: 描画フェンスの完了待機に失敗しました (wait=0x%08X, completed=%llu, target=%llu)",
        static_cast<unsigned int>(waitResult), static_cast<unsigned long long>(completed),
        static_cast<unsigned long long>(value));
    return false;
}

bool DX12Context::WaitForSynchronousQueue()
{
    if (!m_commandQueue || !m_synchronousFence || !m_synchronousFenceEvent) {
        return false;
    }
    const uint64_t value = m_nextSynchronousFenceValue++;
    if (!CheckResult(m_commandQueue->Signal(m_synchronousFence.Get(), value),
            "Synchronous Fence::Signal")) {
        return false;
    }
    // Signal はこのキューに提出済みのアップロードリストの後に並ぶ。記録中の描画リストはその対象外。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12commandqueue-signal ID3D12CommandQueue::Signal.
    uint64_t completed = m_synchronousFence->GetCompletedValue();
    if (completed != UINT64_MAX && completed >= value) {
        return true;
    }
    if (completed == UINT64_MAX) {
        FBZZ_LOG_ERROR("DX12Context: 同期転送の待機中にデバイスが削除されました");
        return false;
    }
    auto context = profiler::frame_timeline::CurrentContext();
    context.targetSerial = value;
    const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::SYNCHRONOUS_FENCE_WAIT, context);
    if (!CheckResult(m_synchronousFence->SetEventOnCompletion(value, m_synchronousFenceEvent),
            "Synchronous Fence::SetEventOnCompletion")) {
        return false;
    }
    const DWORD waitResult = WaitForSingleObject(m_synchronousFenceEvent, INFINITE);
    completed = m_synchronousFence->GetCompletedValue();
    if (waitResult == WAIT_OBJECT_0 && completed != UINT64_MAX && completed >= value) {
        return true;
    }
    FBZZ_LOG_ERROR("DX12Context: 同期転送の完了待機に失敗しました (wait=0x%08X)",
        static_cast<unsigned int>(waitResult));
    return false;
}

void DX12Context::TransitionBackBuffer(D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = m_backBuffers[m_backBufferIndex].Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    m_commandList->ResourceBarrier(1, &barrier);
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12Context::GetCurrentRtv() const
{
    auto handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(m_backBufferIndex) * m_rtvIncrement;
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12Context::GetDsv() const
{
    return m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12Context::GetImGuiSrvCpu() const
{
    return m_imguiSrvHeap->GetCPUDescriptorHandleForHeapStart();
}

D3D12_GPU_DESCRIPTOR_HANDLE DX12Context::GetImGuiSrvGpu() const
{
    return m_imguiSrvHeap->GetGPUDescriptorHandleForHeapStart();
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12Context::GetImGuiSrvCpu(uint32_t index) const
{
    auto handle = GetImGuiSrvCpu();
    handle.ptr += static_cast<SIZE_T>(index) * m_srvIncrement;
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE DX12Context::GetImGuiSrvGpu(uint32_t index) const
{
    auto handle = GetImGuiSrvGpu();
    handle.ptr += static_cast<UINT64>(index) * m_srvIncrement;
    return handle;
}

uint32_t DX12Context::AllocateCpuResourceDescriptor()
{
    if (!m_device) {
        return INVALID_BINDLESS_INDEX;
    }
    if (!m_cpuResourceDescriptorFreeList.empty()) {
        const uint32_t index = m_cpuResourceDescriptorFreeList.back();
        m_cpuResourceDescriptorFreeList.pop_back();
        return index;
    }
    if (m_cpuResourceDescriptorNext == INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }
    if (m_cpuResourceDescriptorNext / CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE >= m_cpuResourceDescriptorPages.size()) {
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        desc.NumDescriptors = CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE;
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> page;
        /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/creating-descriptor-heaps CPU-only descriptor staging.
        if (!CheckResult(m_device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&page)),
                         "CreateDescriptorHeap (CPU resource page)")) {
            return INVALID_BINDLESS_INDEX;
        }
        m_cpuResourceDescriptorPages.push_back(std::move(page));
        FBZZ_LOG_INFO("DX12Context: CPU resource descriptor page allocated (pages=%zu descriptorsPerPage=%u)",
            m_cpuResourceDescriptorPages.size(), CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE);
    }
    return m_cpuResourceDescriptorNext++;
}

void DX12Context::FreeCpuResourceDescriptor(uint32_t index)
{
    if (index == INVALID_BINDLESS_INDEX || index >= m_cpuResourceDescriptorNext) {
        return;
    }
    m_cpuResourceDescriptorFreeList.push_back(index);
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12Context::GetCpuResourceDescriptor(uint32_t index) const
{
    if (index == INVALID_BINDLESS_INDEX || index >= m_cpuResourceDescriptorNext) {
        return {};
    }
    auto handle = m_cpuResourceDescriptorPages[index / CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE]->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index % CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE) * m_srvIncrement;
    return handle;
}

uint32_t DX12Context::AllocateBindlessSlot()
{
    if (!m_bindlessFreeList.empty()) {
        const uint32_t reused = m_bindlessFreeList.back();
        m_bindlessFreeList.pop_back();
        return reused;
    }
    if (m_bindlessNextSlot >= BINDLESS_DESCRIPTOR_CAPACITY) {
        // 枯渇は縮退であって異常終了ではない。ログの洪水を避けて一度だけ報告する。
        if (!m_bindlessExhaustionReported) {
            FBZZ_LOG_ERROR("DX12Context: bindless ディスクリプタ枯渇 (capacity=%u)。"
                           "以降のテクスチャはディスクリプタテーブル経路で描画します",
                           BINDLESS_DESCRIPTOR_CAPACITY);
            m_bindlessExhaustionReported = true;
        }
        return INVALID_BINDLESS_INDEX;
    }
    return m_bindlessNextSlot++;
}

void DX12Context::FreeBindlessSlot(uint32_t index)
{
    if (index == INVALID_BINDLESS_INDEX || index >= BINDLESS_DESCRIPTOR_CAPACITY) {
        return;
    }
    // 直前まで記録したコマンドリストがこの添字を読む可能性があるため、フェンスを
    // 通過するまで再利用させない。寿命規則は `DeferRelease` と完全に揃える
    // (フレーム記録中は次に Signal される値、フレーム外は最後に Signal 済みの値)。
    const uint64_t fenceValue = IsFrameOpen() ? m_nextFenceValue
        : (m_nextFenceValue > 0 ? m_nextFenceValue - 1 : 0);
    m_bindlessPendingFrees.push_back({index, fenceValue});
}

uint32_t DX12Context::PublishBindlessDescriptor(D3D12_CPU_DESCRIPTOR_HANDLE source)
{
    if (source.ptr == 0) {
        return INVALID_BINDLESS_INDEX;
    }
    const uint32_t slot = AllocateBindlessSlot();
    if (slot == INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }
    m_device->CopyDescriptorsSimple(1, GetBindlessCpu(slot), source,
                                    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return slot;
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12Context::GetBindlessCpu(uint32_t index) const
{
    auto handle = m_resourceSrvHeap->GetCPUDescriptorHandleForHeapStart();
    if (index == INVALID_BINDLESS_INDEX || index >= BINDLESS_DESCRIPTOR_CAPACITY) {
        return handle;
    }
    handle.ptr += static_cast<SIZE_T>(BINDLESS_HEAP_BASE + index) * m_srvIncrement;
    return handle;
}

bool DX12Context::UploadTexture2D(const uint8_t* rgba, uint32_t width, uint32_t height,
                                  Microsoft::WRL::ComPtr<ID3D12Resource>& texture)
{
    const TextureMip mip{ rgba, width, height, static_cast<std::size_t>(width) * 4 };
    return UploadTexture2DMips(std::span<const TextureMip>(&mip, 1), texture);
}

bool DX12Context::UploadTexture2DMips(std::span<const TextureMip> mips,
                                      Microsoft::WRL::ComPtr<ID3D12Resource>& texture)
{
    D3D12_RESOURCE_DESC description{};
    std::vector<D3D12_SUBRESOURCE_DATA> sources;
    if (!DescribeTextureMips(mips, description, sources)) {
        texture.Reset();
        return false;
    }
    return UploadTextureSubresources(description, sources, texture);
}

bool DX12Context::UploadTextureSubresources(const D3D12_RESOURCE_DESC& description,
    std::span<const D3D12_SUBRESOURCE_DATA> sources, Microsoft::WRL::ComPtr<ID3D12Resource>& texture)
{
    PendingUpload upload;
    if (!SubmitPreferredTextureUpload(description, sources, texture, upload)) {
        return false;
    }

    // 描画中の登録でも、呼び出し元が直後の Draw で読める状態まで進める。
    PendingUpload transition;
    if (upload.onCopyQueue && !SubmitTextureReadBarrier(upload, transition)) {
        m_pendingUploads.push_back(std::move(upload));
        texture.Reset();
        return false;
    }
    if (WaitForSynchronousQueue()) {
        return true;
    }

    // 提出済みのコマンドが使う所有物は、対応するキューの後続フェンスまで返さない。
    if (!upload.onCopyQueue) {
        upload.fenceValue = m_nextFenceValue;
    }
    m_pendingUploads.push_back(std::move(upload));
    if (transition.list) {
        transition.fenceValue = m_nextFenceValue;
        m_pendingUploads.push_back(std::move(transition));
    }
    texture.Reset();
    return false;
}

bool DX12Context::SubmitTextureReadBarrier(const PendingUpload& copy, PendingUpload& transition)
{
    if (!CheckResult(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
            IID_PPV_ARGS(&transition.allocator)), "CreateCommandAllocator (texture transition)")) {
        return false;
    }
    if (!CheckResult(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, transition.allocator.Get(),
            nullptr, IID_PPV_ARGS(&transition.list)), "CreateCommandList (texture transition)")) {
        return false;
    }
    const auto barrier = TextureReadBarrier(copy.destination.Get(), D3D12_RESOURCE_STATE_COMMON);
    transition.list->ResourceBarrier(1, &barrier);
    if (!CheckResult(transition.list->Close(), "Close (texture transition)")) {
        return false;
    }

    // COPY の完了と DIRECT の遷移を GPU 上で順序付ける。CPU は最後の描画側フェンスだけを待つ。
    if (!CheckResult(m_commandQueue->Wait(m_copyFence.Get(), copy.fenceValue), "Wait (texture copy)")) {
        return false;
    }
    transition.destination = copy.destination;
    ID3D12CommandList* lists[] = {transition.list.Get()};
    m_commandQueue->ExecuteCommandLists(1, lists);
    return true;
}

void DX12Context::FlushCopyQueue()
{
    if (!m_copyQueue || !m_copyFence) {
        return;
    }
    const uint64_t value = m_nextCopyFenceValue++;
    if (CheckResult(m_copyQueue->Signal(m_copyFence.Get(), value), "Signal (copy flush)")) {
        (void)WaitForSubmittedFence(*m_copyFence.Get(), value);
    }
}

void DX12Context::RecordPostCopyBarriers()
{
    if (m_pendingPostCopyBarriers.empty()) {
        return;
    }
    const uint64_t completed = m_copyFence->GetCompletedValue();
    if (completed == UINT64_MAX) {
        return;
    }

    // COPY の Signal 順に登録しているため、完了した先頭部分だけを取り出す。
    // 生ポインターを記録する前に所有権をこのフレームへ移し、描画完了まで保持する。
    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    auto pending = m_pendingPostCopyBarriers.begin();
    while (pending != m_pendingPostCopyBarriers.end() && pending->copyFenceValue <= completed) {
        barriers.push_back(TextureReadBarrier(pending->resource.Get(), D3D12_RESOURCE_STATE_COMMON));
        m_frameResources[m_frameIndex].push_back(std::move(pending->resource));
        ++pending;
    }
    m_pendingPostCopyBarriers.erase(m_pendingPostCopyBarriers.begin(), pending);
    if (!barriers.empty()) {
        m_commandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    }
}

bool DX12Context::SubmitPreferredTextureUpload(
    const D3D12_RESOURCE_DESC& textureDesc, std::span<const D3D12_SUBRESOURCE_DATA> sources,
    Microsoft::WRL::ComPtr<ID3D12Resource>& texture, PendingUpload& upload)
{
    texture.Reset();
    if (UsesCopyQueue() && SubmitTextureUpload(textureDesc, sources, texture, upload, true)) {
        upload.fenceValue = m_nextCopyFenceValue++;
        if (CheckResult(m_copyQueue->Signal(m_copyFence.Get(), upload.fenceValue), "Signal (texture copy)")) {
            return true;
        }
        // コピーはすでに投入済み。同じキューの後続 Signal かデバイス破棄まで資源を保持する。
        m_pendingUploads.push_back(std::move(upload));
        texture.Reset();
        return false;
    }
    texture.Reset();
    if (SubmitTextureUpload(textureDesc, sources, texture, upload, false)) {
        return true;
    }
    texture.Reset();
    return false;
}

bool DX12Context::UploadTexture2DMipsAsync(std::span<const TextureMip> mips,
                                           Microsoft::WRL::ComPtr<ID3D12Resource>& texture,
                                           uint64_t& outFenceValue)
{
    outFenceValue = 0;
    D3D12_RESOURCE_DESC description{};
    std::vector<D3D12_SUBRESOURCE_DATA> sources;
    if (!DescribeTextureMips(mips, description, sources)) {
        texture.Reset();
        return false;
    }
    PendingUpload upload;
    if (!SubmitPreferredTextureUpload(description, sources, texture, upload)) {
        return false;
    }

    if (upload.onCopyQueue) {
        m_pendingPostCopyBarriers.push_back({texture, upload.fenceValue});
        outFenceValue = upload.fenceValue | kCopyQueueTokenBit;
        m_pendingUploads.push_back(std::move(upload));
        return true;
    }

    outFenceValue = RetainDirectTextureUpload(std::move(upload));
    if (outFenceValue == 0) {
        texture.Reset();
        return false;
    }
    return true;
}

bool DX12Context::SubmitTextureRegionUpload(Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator,
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list, Microsoft::WRL::ComPtr<ID3D12Resource> upload,
    Microsoft::WRL::ComPtr<ID3D12Resource> destination)
{
    if (!m_commandQueue || !m_fence || m_recordingPhase == RecordingPhase::FAILED) {
        return false;
    }

    // フレームが開かない間も、完了した転送を回収してから次の転送を投入する。
    const bool frameOpen = IsFrameOpen();
    if (!frameOpen) {
        CollectDeferredReleases();
    }
    ID3D12CommandList* lists[] = {list.Get()};
    m_commandQueue->ExecuteCommandLists(1, lists);
    const uint64_t retirementFence = RetainDirectTextureUpload({std::move(allocator), std::move(list),
        std::move(upload), std::move(destination)});
    return retirementFence != 0 && (!frameOpen || WaitForSynchronousQueue());
}

uint64_t DX12Context::RetainDirectTextureUpload(PendingUpload upload)
{
    // 記録中の描画が使う資源を早期に退役させないよう、フレーム内では末尾の Signal を共有する。
    upload.fenceValue = m_nextFenceValue;
    uint64_t retirementFence = upload.fenceValue;
    if (!IsFrameOpen()) {
        ++m_nextFenceValue;
        if (!CheckResult(m_commandQueue->Signal(m_fence.Get(), upload.fenceValue), "Signal (texture upload)")) {
            retirementFence = 0;
        }
    }

    // Signal に失敗しても、後続 Signal の通過かデバイス破棄まで投入済み資源を生かす。
    m_pendingUploads.push_back(std::move(upload));
    return retirementFence;
}

bool DX12Context::IsFenceComplete(uint64_t fenceValue) const
{
    return GetUploadStatus(fenceValue) == UploadStatus::COMPLETE;
}

UploadStatus DX12Context::GetUploadStatus(uint64_t token) const
{
    if (token == 0) {
        return UploadStatus::COMPLETE;
    }
    const bool onCopyQueue = (token & kCopyQueueTokenBit) != 0;
    auto* fence = onCopyQueue ? m_copyFence.Get() : m_fence.Get();
    if (!fence) {
        return UploadStatus::FAILED;
    }
    const uint64_t value = token & ~kCopyQueueTokenBit;
    const auto status = ClassifyFenceValue(fence->GetCompletedValue(), value);
    if (status != UploadStatus::COMPLETE) {
        return status;
    }

    // フレーム途中でコピーが終わっても、そのフレームの先頭にはまだ読み取り遷移がない。
    // フレーム外での公開は、次の BeginFrame が最初の Draw より前に遷移を記録する。
    const bool needsFrameBarrier = onCopyQueue && IsFrameOpen() && !m_pendingPostCopyBarriers.empty()
        && m_pendingPostCopyBarriers.front().copyFenceValue <= value;
    return needsFrameBarrier ? UploadStatus::PENDING : UploadStatus::COMPLETE;
}

bool DX12Context::SubmitTextureUpload(
    const D3D12_RESOURCE_DESC& textureDesc, std::span<const D3D12_SUBRESOURCE_DATA> sources,
    Microsoft::WRL::ComPtr<ID3D12Resource>& texture, PendingUpload& outUpload, bool onCopyQueue)
{
    const size_t arraySize = textureDesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : textureDesc.DepthOrArraySize;
    if (sources.empty() || sources.size() != arraySize * textureDesc.MipLevels || !m_device || !m_commandQueue) {
        return false;
    }
    if (onCopyQueue && !m_copyQueue) {
        return false;
    }
    // コピーキューで使う資源は COMMON から暗黙に COPY_DEST へ昇格させ、実行後は COMMON へ戻る (decay)。
    // 遷移の命令はコピーキューに記録できないので、PIXEL_SHADER_RESOURCE への遷移は描画側で行う。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12 «Implicit state transitions»
    const D3D12_COMMAND_LIST_TYPE listType = onCopyQueue ? D3D12_COMMAND_LIST_TYPE_COPY : D3D12_COMMAND_LIST_TYPE_DIRECT;
    const D3D12_RESOURCE_STATES initialState = onCopyQueue ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_COPY_DEST;
    const UINT count = static_cast<UINT>(sources.size());
    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (FAILED(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &textureDesc,
            initialState, nullptr, IID_PPV_ARGS(&texture)))) {
        return false;
    }

    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints;
    Microsoft::WRL::ComPtr<ID3D12Resource> upload;
    if (!StageTextureSubresources(*m_device.Get(), textureDesc, sources, footprints, upload)) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(m_device->CreateCommandAllocator(listType, IID_PPV_ARGS(&allocator)))
        || FAILED(m_device->CreateCommandList(0, listType, allocator.Get(), nullptr, IID_PPV_ARGS(&list)))) {
        return false;
    }
    for (UINT level = 0; level < count; ++level) {
        D3D12_TEXTURE_COPY_LOCATION destinationLocation{};
        destinationLocation.pResource = texture.Get();
        destinationLocation.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        destinationLocation.SubresourceIndex = level;
        D3D12_TEXTURE_COPY_LOCATION sourceLocation{};
        sourceLocation.pResource = upload.Get();
        sourceLocation.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        sourceLocation.PlacedFootprint = footprints[level];
        list->CopyTextureRegion(&destinationLocation, 0, 0, 0, &sourceLocation, nullptr);
    }
    if (!onCopyQueue) {
        const auto barrier = TextureReadBarrier(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
        list->ResourceBarrier(1, &barrier);
    }
    if (FAILED(list->Close())) {
        return false;
    }
    ID3D12CommandList* lists[] = {list.Get()};
    (onCopyQueue ? m_copyQueue : m_commandQueue)->ExecuteCommandLists(1, lists);
    // アロケーター・upload バッファ・転送先は GPU が読み書きし終えるまで生かす。呼び出し側がフェンスを決める。
    // 転送先まで持つのは、転送中に候補が捨てられても (DeferRelease は描画キューのフェンスしか見ない)
    // コピーキューが書き終えるまで実体を消さないため。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management Fence-Based Resource Management
    outUpload.allocator = std::move(allocator);
    outUpload.list = std::move(list);
    outUpload.upload = std::move(upload);
    outUpload.destination = texture;
    outUpload.onCopyQueue = onCopyQueue;
    return true;
}

bool DX12Context::CreateDefaultBuffer(
    const void* data, size_t sizeBytes, Microsoft::WRL::ComPtr<ID3D12Resource>& buffer)
{
    if (sizeBytes == 0) {
        return false;
    }
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = sizeBytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    // Buffer は COMMON で生成し、最初の CopyBufferRegion で COPY_DEST へ暗黙昇格する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12 Common state promotion
    if (FAILED(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&buffer)))) {
        return false;
    }
    if (!data) {
        return true;
    }
    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    Microsoft::WRL::ComPtr<ID3D12Resource> upload;
    if (FAILED(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) {
        return false;
    }
    void* mapped = nullptr;
    if (FAILED(upload->Map(0, nullptr, &mapped))) {
        return false;
    }
    std::memcpy(mapped, data, sizeBytes);
    upload->Unmap(0, nullptr);
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
        || FAILED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                              IID_PPV_ARGS(&list)))) {
        return false;
    }
    list->CopyBufferRegion(buffer.Get(), 0, upload.Get(), 0, sizeBytes);
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = buffer.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    list->ResourceBarrier(1, &barrier);
    if (FAILED(list->Close())) {
        return false;
    }
    ID3D12CommandList* lists[] = {list.Get()};
    m_commandQueue->ExecuteCommandLists(1, lists);
    Flush();
    return true;
}

bool DX12Context::StageBufferCopy(
    ID3D12Resource* destination, const void* data, size_t sizeBytes, size_t destinationOffset)
{
    if (!IsFrameOpen() || !destination || !data || sizeBytes == 0) {
        return false;
    }
    if (m_bufferCopyArena.TryStageCopy(*m_commandList.Get(), *destination, destinationOffset, data, sizeBytes)) {
        return true;
    }

    // 専用の転送領域へ切り替える場合も、同じバッファ範囲にだけコピーする。
    const auto destinationDesc = destination->GetDesc();
    if (destinationDesc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || destinationOffset > destinationDesc.Width) {
        return false;
    }
    if (sizeBytes > destinationDesc.Width - destinationOffset) {
        return false;
    }
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = sizeBytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    Microsoft::WRL::ComPtr<ID3D12Resource> upload;
    if (FAILED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) {
        return false;
    }
    void* mapped = nullptr;
    if (FAILED(upload->Map(0, nullptr, &mapped))) {
        return false;
    }
    std::memcpy(mapped, data, sizeBytes);
    upload->Unmap(0, nullptr);
    m_commandList->CopyBufferRegion(destination, destinationOffset, upload.Get(), 0, sizeBytes);
    // GPU 実行完了まで Upload リソースをフレームスロットに保持する。
    m_frameResources[m_frameIndex].push_back(std::move(upload));
    return true;
}

void DX12Context::DeferRelease(Microsoft::WRL::ComPtr<ID3D12Resource>& resource)
{
    if (!resource) {
        return;
    }
    // フレーム記録中は次に Signal される Fence まで GPU 参照が残る。
    // フレーム外では最後に Signal 済みの Fence を待てば安全に解放できる。
    const uint64_t fenceValue = IsFrameOpen() ? m_nextFenceValue
        : (m_nextFenceValue > 0 ? m_nextFenceValue - 1 : 0);
    m_deferredResources.push_back({std::move(resource), fenceValue});
}

void DX12Context::CollectDeferredReleases()
{
    const uint64_t completed = GetCompletedFenceValue();
    const auto firstPending = std::remove_if(
        m_deferredResources.begin(), m_deferredResources.end(),
        [completed](const DeferredResource& entry) { return entry.fenceValue <= completed; });
    m_deferredResources.erase(firstPending, m_deferredResources.end());

    const uint64_t copyCompleted = m_copyFence ? m_copyFence->GetCompletedValue() : 0;
    const auto firstUploading = std::remove_if(
        m_pendingUploads.begin(), m_pendingUploads.end(),
        [completed, copyCompleted](const PendingUpload& entry) {
            const uint64_t reached = entry.onCopyQueue ? copyCompleted : completed;
            return ClassifyFenceValue(reached, entry.fenceValue) == UploadStatus::COMPLETE;
        });
    m_pendingUploads.erase(firstUploading, m_pendingUploads.end());

    // 通過済みの bindless 枠をフリーリストへ戻す。リソース本体と同じフェンスで守る。
    const auto firstLive = std::remove_if(
        m_bindlessPendingFrees.begin(), m_bindlessPendingFrees.end(),
        [this, completed](const PendingBindlessFree& entry) {
            if (entry.fenceValue > completed) {
                return false;
            }
            m_bindlessFreeList.push_back(entry.index);
            return true;
        });
    m_bindlessPendingFrees.erase(firstLive, m_bindlessPendingFrees.end());
}

} // namespace fbzz::renderer
