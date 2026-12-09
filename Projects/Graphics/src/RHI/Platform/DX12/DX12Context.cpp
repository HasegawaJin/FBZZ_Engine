/// @file    DX12Context.cpp
/// @brief   デバイスと機能判定の作成、部品の初期化・終了の順序、フレームの開始・終了・リサイズの組み立て。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12Context.hpp"
#include "DX12CheckResult.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Windows.h>

#include "../GpuValidation.hpp"

#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Platform/RuntimePackageValidation.hpp>
#include <Core/Util/StringUtils.hpp>
#include "GraphicsRuntimeContract.hpp"
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <iterator>
#include <string>
#include <vector>
#if defined(FBZZ_GPU_VALIDATION)
#include <d3d12sdklayers.h>
#endif

namespace fbzz::renderer {

using dx12_context_detail::CheckResult;

namespace {

/// @note 診断は既存モジュールの観測だけに限定し、Core の選択を変えない。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12Redistributable.html#using-the-redist OS runtime selection.
void LogLoadedRuntime()
{
    // 実際に読み込まれた D3D12Core.dll (Direct3D 12 の本体) のパスとバージョンをログに残す。
    // OS 標準版か、アプリに同梱した新しい版 (Agility SDK) かは、バグ調査で最初に知りたい情報になる。
    wchar_t path[32768]{};
    // すでに読み込まれているモジュールだけを調べる (新しく読み込まない)。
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
    // 破棄時に全部品を終了する。
    Shutdown();
}

bool DX12Context::Initialize(HWND hwnd, uint32_t width, uint32_t height)
{
    // DX12 を使うための土台を、依存の順に 6 段階で作る。
    // (1) ファクトリーとデバイス (2) キューとコマンドリストとフェンス (3) スワップチェーン (4) ディスクリプターヒープ
    // (5) アップロードキュー (6) コマンドシグネチャ。どこかで失敗したらその段階名をログに残して false を返す。
    FBZZ_LOG_INFO("DX12Context::Initialize: started (%ux%u)", width, height);

    // 実行ファイル自身のパスを取得し、Agility SDK (OS と別に配る新しい D3D12) のパッケージが正しく置かれているか検査する。
    // 32768 は Windows のパス長の上限 (拡張パスの最大文字数)。
    wchar_t hostPath[32768]{};
    const DWORD hostLength = GetModuleFileNameW(nullptr, hostPath, static_cast<DWORD>(std::size(hostPath)));
    std::string reason;
    if (!hostLength || hostLength >= std::size(hostPath)
        || !ValidateGraphicsRuntimePackage(std::filesystem::path(hostPath), reason)) {
        FBZZ_LOG_ERROR("DX12Context: Agility package validation failed: %s", reason.c_str());
        return false;
    }
    std::error_code packageError;
    // GPU 検証 (Debug Layer) を明示的に要求されたのに、必要な DLL が無いなら、黙って検証なしで動くより起動失敗として知らせる。
    if (gpuvalidation::IsExplicitlyRequested()
        && !std::filesystem::is_regular_file(std::filesystem::path(hostPath).parent_path() / "D3D12/d3d12SDKLayers.dll", packageError)) {
        FBZZ_LOG_ERROR("DX12Context: FBZZ_GPU_VALIDATION=1 requires D3D12/d3d12SDKLayers.dll beside the host");
        return false;
    }
    // D3D12 の読み込み方 (Agility のパスなど) を設定する。デバイス作成より前に行う必要がある。
    if (!gpuvalidation::InitializeD3D12()) {
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: requested Agility %s (SDK=%u), validation=%s",
        runtimecontract::PACKAGE_VERSION, runtimecontract::SDK_VERSION, gpuvalidation::IsActive() ? "active" : "inactive");

    // 各ステップの成否をログに残す。起動時サイレントクラッシュの切り分け用に、
    // 「直前に出た INFO の次の段階で落ちている」と特定できるようにする。
    // 順序は部品の依存で決まる: SwapChain は FrameSync の DIRECT キューを、DescriptorHeaps と UploadQueue は FrameSync を借用する。
    // (1) DXGI ファクトリー (GPU の列挙係) と D3D12 デバイス (GPU を操作する窓口) を作り、機能を調べる。
    if (!CreateFactoryAndDevice()) {
        FBZZ_LOG_ERROR("DX12Context: CreateFactoryAndDevice failed");
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: [1/6] Factory/Device OK");
    // (2) 描画キュー・コマンドアロケーター・コマンドリスト・フェンスを作る。フェンスは CPU と GPU の進み具合を合わせるための目印。
    if (!m_frameSync.Initialize(m_device.Get())) {
        FBZZ_LOG_ERROR("DX12Context: FrameSync initialization failed");
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: [2/6] Queue/CommandList/Fence OK");
    // (3) スワップチェーン・バックバッファ・深度バッファを作る。表示の時に使う描画キューはここで渡す。
    if (!m_swapChain.Initialize(m_device.Get(), m_factory.Get(), m_frameSync.GetCommandQueue(), hwnd, width, height)) {
        FBZZ_LOG_ERROR("DX12Context: SwapChain initialization failed");
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: [3/6] SwapChain/Back Buffers/Depth Buffer OK");
    // (4) シェーダーが資源を参照するためのディスクリプターヒープを作る。
    if (!m_descriptors.Initialize(m_device.Get(), m_frameSync)) {
        FBZZ_LOG_ERROR("DX12Context: DescriptorHeaps initialization failed");
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: [4/6] Descriptor Heaps OK");
    // (5) CPU から GPU へのデータ転送 (テクスチャや頂点など) を担う仕組みを作る。
    if (!m_uploads.Initialize(m_device.Get(), m_frameSync)) {
        FBZZ_LOG_ERROR("DX12Context: UploadQueue initialization failed");
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: [5/6] Upload Queue OK");
    // (6) 間接描画 (描画の引数を GPU のバッファから読む方式) に使うコマンドシグネチャを作る。
    CreateCommandSignatures();
    FBZZ_LOG_INFO("DX12Context: [6/6] Command Signatures OK - Initialize complete");
    return true;
}

bool DX12Context::CreateFactory()
{
    // DXGI ファクトリー作成のフラグ。GPU 検証が有効な場合だけデバッグ用ファクトリーを要求する。
    UINT flags = 0;
#if defined(FBZZ_GPU_VALIDATION)
    if (gpuvalidation::IsActive()) {
        flags |= DXGI_CREATE_FACTORY_DEBUG;
    }
#endif
    // DXGI ファクトリーを作る。GPU やモニター (アダプター・出力) を列挙する入口になる。
    HRESULT factoryResult = CreateDXGIFactory2(flags, IID_PPV_ARGS(&m_factory));
#if defined(FBZZ_GPU_VALIDATION)
    if (FAILED(factoryResult) && (flags & DXGI_CREATE_FACTORY_DEBUG) != 0) {
        if (gpuvalidation::IsExplicitlyRequested()) {
            FBZZ_LOG_ERROR("DX12Context: explicitly requested DXGI validation unavailable (HRESULT=0x%08X)", static_cast<unsigned int>(factoryResult));
            return false;
        }
        // 検証つきの Factory は «グラフィックス ツール» が入っていない機械では作れない。
        // 検証が無いだけで動く構成を、起動できない構成にしない。
        FBZZ_LOG_WARN("DX12Context: cannot create a DXGI Factory with validation "
                      "(optional feature \"Graphics Tools\" not installed?). Continuing without validation");
        flags &= ~static_cast<UINT>(DXGI_CREATE_FACTORY_DEBUG);
        factoryResult = CreateDXGIFactory2(flags, IID_PPV_ARGS(&m_factory));
    }
#endif
    if (!CheckResult(factoryResult, "Create DXGI Factory")) {
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: DXGI Factory created OK (flags=0x%X)", flags);
    return true;
}

bool DX12Context::CreateDevice()
{
    // アダプター (GPU) を選んで D3D12 デバイスを作る。--warp 指定ならソフトウェア実装、それ以外は高性能な順に試す。
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    HRESULT deviceResult = S_OK;
    // 指定した GPU (アダプター) で D3D12 デバイスを作るラムダ。
    // 機能レベル 11_0 は D3D12 デバイスが要求する最低値で、実際に使う機能は後で個別に確認する。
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
    // --warp が指定されたときは、ソフトウェアで動く WARP アダプターを使う。
    if (wcsstr(GetCommandLineW(), L"--warp") != nullptr) {
        Microsoft::WRL::ComPtr<IDXGIAdapter> warp;
        if (SUCCEEDED(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))
            && createDevice(warp.Get())) {
            FBZZ_LOG_INFO("DX12Context: adapter selected [WARP] (--warp)");
        } else {
            FBZZ_LOG_ERROR("DX12Context: --warp was specified but a WARP device could not be created");
            return false;
        }
    }
    // 高性能 GPU から順に調べ、ソフトウェア実装ではないものでデバイスを作れた最初のものを採用する。
    for (UINT index = 0; !m_device && m_factory->EnumAdapterByGpuPreference(
             index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND; ++index) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0
            && createDevice(adapter.Get())) {
            FBZZ_LOG_INFO("DX12Context: adapter selected [%ls] (VRAM=%lluMB)",
                          desc.Description,
                          static_cast<unsigned long long>(desc.DedicatedVideoMemory / (1024ull * 1024ull)));
            break;
        }
        if (deviceResult == D3D12_ERROR_INVALID_REDIST) {
            return false;
        }
        adapter.Reset();
    }
    // どの GPU でも作れなかった場合の最後の手段として、既定のアダプターで試す。
    if (!m_device && !createDevice(nullptr)) {
        FBZZ_LOG_ERROR("DX12Context: no DirectX 12 capable device found");
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: D3D12 Device created OK");
    return true;
}

void DX12Context::LogRuntimeAndDriver()
{
    // どの D3D12 ランタイムが実際に使われているかを記録する。
    LogLoadedRuntime();
    // 選ばれた GPU のドライバーバージョンをログに残す。不具合報告で必ず聞かれる情報。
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
}

void DX12Context::QueryFeatureSupport()
{
    // この GPU / ドライバーが対応する機能の段階 (シェーダーモデル・ビューインスタンシング・DXR・メッシュシェーダー・リソースバインディング) を調べる。
    // OS/runtime は未知の Shader Model を `E_INVALIDARG` で拒否するため新しい順に照会する。
    // コンパイル可能な SM と実機で実行可能な SM は別物で、DXR パスの安全な縮退に使う。
    // シェーダーモデル (シェーダー言語の機能水準) の候補を新しい順に並べる。
    constexpr D3D_SHADER_MODEL shaderModels[] = {
        D3D_SHADER_MODEL_6_8, D3D_SHADER_MODEL_6_7, D3D_SHADER_MODEL_6_6,
        D3D_SHADER_MODEL_6_5, D3D_SHADER_MODEL_6_4, D3D_SHADER_MODEL_6_3,
        D3D_SHADER_MODEL_6_2, D3D_SHADER_MODEL_6_1, D3D_SHADER_MODEL_6_0,
        D3D_SHADER_MODEL_5_1
    };
    // 新しい順に問い合わせ、最初に成功したものが、この GPU / ドライバーが対応する最高のシェーダーモデルになる。
    for (const D3D_SHADER_MODEL candidate : shaderModels) {
        D3D12_FEATURE_DATA_SHADER_MODEL shaderModel{candidate};
        if (SUCCEEDED(m_device->CheckFeatureSupport(
                D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel)))) {
            m_highestShaderModel = shaderModel.HighestShaderModel;
            break;
        }
    }
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_d3d12_options3 D3D12_FEATURE_DATA_D3D12_OPTIONS3。
    // ビューインスタンシング (1 回の描画で複数のビューへ描く機能) の対応段階 (Tier) を調べる。
    D3D12_FEATURE_DATA_D3D12_OPTIONS3 viewOptions{};
    m_viewInstancingTier = D3D12_VIEW_INSTANCING_TIER_NOT_SUPPORTED;
    if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &viewOptions, sizeof(viewOptions)))) {
        m_viewInstancingTier = viewOptions.ViewInstancingTier;
    }

    // レイトレーシング (DXR) の対応段階を調べる。
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 raytracingOptions{};
    if (SUCCEEDED(m_device->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS5, &raytracingOptions, sizeof(raytracingOptions)))) {
        m_raytracingTier = raytracingOptions.RaytracingTier;
    }

    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_d3d12_options7 MeshShaderTier.
    // メッシュシェーダー (頂点シェーダーに代わる新しいジオメトリ処理方式) の対応段階を調べる。
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 meshOptions{};
    if (SUCCEEDED(m_device->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS7, &meshOptions, sizeof(meshOptions)))) {
        m_meshShaderTier = meshOptions.MeshShaderTier;
    }

    // bindless (`ResourceDescriptorHeap`) は «SM 6.6 以上» と «Resource Binding Tier 3»
    // の両方が要る。片方でも欠けるとルートシグネチャの生成自体が `E_INVALIDARG` で
    // 落ちるため、フラグを立てる前に実機能力で確定させる。
    // リソースバインディング Tier (シェーダーから参照できる資源の数や自由度) を調べる。Tier 3 が bindless の条件。
    D3D12_FEATURE_DATA_D3D12_OPTIONS bindingOptions{};
    if (SUCCEEDED(m_device->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS, &bindingOptions, sizeof(bindingOptions)))) {
        m_resourceBindingTier = bindingOptions.ResourceBindingTier;
    }
}

bool DX12Context::ValidateRequiredFeatures()
{
    // 調べた機能をログに残し、このエンジンが必須とする機能 (SM 6.8・bindless) を満たさなければ false を返す。
    // シェーダーモデルの値は上位 4 ビットが主、下位 4 ビットが副のバージョン (0x68 なら 6.8)。ログ表示用に分ける。
    const unsigned int shaderModelMajor = (static_cast<unsigned int>(m_highestShaderModel) >> 4u) & 0xFu;
    const unsigned int shaderModelMinor = static_cast<unsigned int>(m_highestShaderModel) & 0xFu;
    FBZZ_LOG_INFO("DX12Context: Shader Model %u.%u / DXR Tier %u.%u / Inline RayQuery=%s",
                  shaderModelMajor, shaderModelMinor,
                  static_cast<unsigned int>(m_raytracingTier) / 10u,
                  static_cast<unsigned int>(m_raytracingTier) % 10u,
                  SupportsInlineRaytracing() ? "supported" : "unsupported");
    FBZZ_LOG_INFO("DX12Context: Resource Binding Tier %u / Bindless=%s",
                  static_cast<unsigned int>(m_resourceBindingTier),
                  SupportsBindless() ? "supported" : "unsupported (descriptor-table path only)");
    FBZZ_LOG_INFO("DX12Context: Mesh Shader Tier %u / MeshShaders=%s",
                  static_cast<unsigned int>(m_meshShaderTier),
                  SupportsMeshShaders() ? "supported" : "unsupported");
    // このエンジンのシェーダーは SM 6.8 を前提にしているため、満たさない GPU / ドライバーでは起動を止める。
    if (m_highestShaderModel < D3D_SHADER_MODEL_6_8) {
        FBZZ_LOG_ERROR("DX12Context: this engine requires DXC / SM 6.8. "
                       "It cannot start on this GPU / driver (DirectX 11 support ended in v1.0)");
        return false;
    }
    // マテリアルシェーダーは `ResourceDescriptorHeap` を `FBZZ_TEX2D` 経由で無条件に引く。
    // 非対応のまま起動を許すと、原因が見えない «何も貼られていない» 描画になるため、
    // 起動時に不足を名指しして止める。
    // bindless が使えない環境では起動を止める。理由は上のコメントのとおり、原因の見えない描画不良になるため。
    if (!SupportsBindless()) {
        FBZZ_LOG_ERROR("DX12Context: this engine requires bindless (Resource Binding Tier 3). "
                       "This GPU / driver supports up to Tier %u (Docs/design/bindless.md)",
                       static_cast<unsigned int>(m_resourceBindingTier));
        return false;
    }
    return true;
}

void DX12Context::ConfigureInfoQueue()
{
    // GPU 検証が有効なときだけ、D3D12 の検証メッセージの保管庫 (InfoQueue) を設定する。
#if defined(FBZZ_GPU_VALIDATION)
    // D3D12 の検証メッセージ (警告・エラー) の保管庫 (InfoQueue) を設定する。GPU 検証が有効なときだけ使う。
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
        // 保存しないメッセージの種類。情報と一般メッセージは量が多く、問題の発見に役立たないので除く。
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
}

bool DX12Context::CreateFactoryAndDevice()
{
    // DXGI ファクトリーと D3D12 デバイスを作り、このエンジンが必要とする機能 (SM 6.8・bindless など) を満たすか確認する。
    if (!CreateFactory() || !CreateDevice()) {
        return false;
    }
    LogRuntimeAndDriver();
    QueryFeatureSupport();
    if (!ValidateRequiredFeatures()) {
        return false;
    }
    ConfigureInfoQueue();
    return true;
}

void DX12Context::CreateCommandSignatures()
{
    // 間接描画用のコマンドシグネチャを作る。
    // コマンドシグネチャは、GPU のバッファに置いた引数 (描画数など) をどう読んで実行するかを GPU に教える定義。
    // 作れなくても起動は続け、その描画経路だけを使わない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-createcommandsignature Command signature arguments and byte stride.
    // インデックス付き描画 (DrawIndexed) の引数を 1 個読むシグネチャ。1 件のサイズ (ByteStride) は引数構造体の大きさ。
    D3D12_INDIRECT_ARGUMENT_DESC indexedArgument{};
    indexedArgument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC indexedSignature{};
    indexedSignature.ByteStride = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
    indexedSignature.NumArgumentDescs = 1;
    indexedSignature.pArgumentDescs = &indexedArgument;
    if (FAILED(m_device->CreateCommandSignature(&indexedSignature, nullptr,
                                                 IID_PPV_ARGS(&m_drawIndexedCommandSignature)))) {
        FBZZ_LOG_WARN("DX12Context: cannot create the DRAW_INDEXED command signature");
    }
    // メッシュシェーダー対応環境では、メッシュ描画 (DispatchMesh) の引数を読むシグネチャも作る。
    if (SupportsMeshShaders()) {
        D3D12_INDIRECT_ARGUMENT_DESC meshArgument{};
        meshArgument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
        D3D12_COMMAND_SIGNATURE_DESC meshSignature{};
        meshSignature.ByteStride = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
        meshSignature.NumArgumentDescs = 1;
        meshSignature.pArgumentDescs = &meshArgument;
        if (FAILED(m_device->CreateCommandSignature(&meshSignature, nullptr,
                                                     IID_PPV_ARGS(&m_dispatchMeshCommandSignature)))) {
            FBZZ_LOG_WARN("DX12Context: cannot create the DISPATCH_MESH command signature");
        }
    }
}

void DX12Context::Shutdown()
{
    // DX12 の部品を終了する。GPU の作業完了を待ち、依存の浅い順に解放して、最後にデバイスとファクトリーを手放す。
    // 記録中のリストに PIX スコープを残さない。リストを手放す前に閉じる。
    m_frameSync.DiscardPixEvents();
    // 提出済みの仕事の完了を待ってから、GPU 資源を依存の浅い順 (転送 → 記述子 → バックバッファ → キュー) に手放す。
    if (m_frameSync.HasCommandQueue()) {
        m_frameSync.Flush();
    }
    m_uploads.Shutdown();
    m_descriptors.Shutdown();
    m_swapChain.Shutdown();
    m_frameSync.Shutdown();
    m_dispatchMeshCommandSignature.Reset();
    m_drawIndexedCommandSignature.Reset();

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

void DX12Context::RetireCompletedWork()
{
    // GPU が使い終わった資源を回収する。
    // 遅延解放 (使い終わるまで保留していた資源)、転送用メモリ、bindless の枠を、同じフェンスの完了値で判断する。
    // 3 つの台帳を同じ描画フェンスの完了値で回収する。遅延解放 → 転送 → bindless 枠の順。
    m_frameSync.CollectDeferredReleases();
    m_uploads.CollectCompletedUploads();
    m_descriptors.CollectCompletedFrees(m_frameSync.GetCompletedFenceValue());
}

bool DX12Context::BeginFrame()
{
    // 1 フレームを始める。前フレームが終わっているか、表示できる状態か、リサイズ要求があるかを順に確認し、
    // コマンドリストの記録を開始してバックバッファを描き込み先にする。途中で失敗したら false。
    FBZZ_PROFILE_SCOPE("DX12Frame::Begin");
    // 前のフレームの記録が終わっていない、または表示できない (最小化・隠れている) なら、このフレームは始めない。
    if (!m_frameSync.IsIdle() || !m_swapChain.CanBeginFrame()) {
        return false;
    }
    uint32_t pendingWidth = 0;
    uint32_t pendingHeight = 0;
    if (m_swapChain.TakePendingResize(pendingWidth, pendingHeight) && !ApplyResize(pendingWidth, pendingHeight)) {
        return false;
    }
    // このフレームスロットを前回使った GPU の作業が終わるまで待つ。終わる前にコマンドアロケーターを再利用すると、実行中の命令を壊す。
    if (!m_frameSync.WaitForFrameSlot()) {
        return false;
    }
    {
        FBZZ_PROFILE_SCOPE("DX12Frame::RetireResources");
        RetireCompletedWork();
    }
    // コマンドアロケーターとコマンドリストをリセットして、新しい命令を記録できる状態にする。
    if (!m_frameSync.BeginRecording()) {
        return false;
    }

    // リストが開いたので、このスロットの保持資源を手放し、コピー完了した転送先の遷移を積む。
    m_uploads.BeginFrame(m_frameSync.GetFrameIndex());
    m_swapChain.RecordFrameStart(m_frameSync.GetCommandList());
    m_frameSync.EnterGraphicsPhase();
    return true;
}

uint64_t DX12Context::EndFrame()
{
    // 1 フレームを終える。バックバッファを表示用の状態へ戻し、コマンドを GPU へ提出して画面へ Present する。
    // 戻り値は、このフレームの完了を示すフェンス値 (提出しなかったときは 0)。
    FBZZ_PROFILE_SCOPE("DX12Frame::End");
    if (!m_frameSync.IsFrameOpen()) {
        return 0;
    }
    // コンピュート用リストが閉じられていないままなら、中途半端なものは提出せず破棄する。
    if (m_frameSync.IsComputeListOpen()) {
        m_frameSync.AbortUnfinishedCompute();
        return 0;
    }
    m_swapChain.RecordFrameEnd(m_frameSync.GetCommandList());
    // 記録したコマンドリストを GPU のキューへ提出 (ExecuteCommandLists) し、完了を知らせるフェンスを予約する。
    const uint64_t fenceValue = m_frameSync.SubmitFrame();
    if (fenceValue == 0) {
        return 0;
    }
    // 画面外出力を継続する呼び手では、表示更新のないフレームも GPU 送信とフェンス更新は完了させる。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-present Present submits the next image for display.
    if (m_swapChain.GetRenderWhenOccluded() && !m_frameSync.WasBackBufferWritten()) {
        m_frameSync.AdvanceFrame();
        return fenceValue;
    }
    // 描いた画像を画面へ送る。
    m_swapChain.Present();
    m_frameSync.AdvanceFrame();
    return fenceValue;
}

void DX12Context::Resize(uint32_t width, uint32_t height)
{
    // ウィンドウの大きさが変わったときに呼ばれる。いま作り直してよい状態なら、すぐに作り直す。
    if (!m_swapChain.RequestResize(width, height, m_frameSync.IsFrameOpen())) {
        return;
    }
    (void)ApplyResize(width, height);
}

bool DX12Context::ApplyResize(uint32_t width, uint32_t height)
{
    // スワップチェーンのバッファを新しい大きさで作り直す。
    // 作り直す前に GPU の作業をすべて待つ。バッファを使用中のまま解放できないため。
    if (!m_swapChain.IsCreated() || m_frameSync.IsFailed() || width == 0 || height == 0) {
        return false;
    }
    if (!m_frameSync.TryFlush()) {
        return false;
    }
    return m_swapChain.ResizeBuffers(width, height);
}

} // namespace fbzz::renderer
