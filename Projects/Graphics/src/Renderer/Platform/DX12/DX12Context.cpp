/// @file    DX12Context.cpp
/// @brief   デバイスの作成・コマンド基盤とフェンスの作成・終了処理。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12Context.hpp"
#include "DX12ContextSupport.hpp"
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

using dx12_context_detail::CheckResult;
using dx12_context_detail::EmitPixEvent;

namespace {

/// @note 描画用定数の容量を圧迫しないよう、バッファ転送の常駐枠を分ける。
constexpr size_t BUFFER_COPY_ARENA_BYTES_PER_FRAME = 4u * 1024u * 1024u;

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

} // namespace fbzz::renderer
