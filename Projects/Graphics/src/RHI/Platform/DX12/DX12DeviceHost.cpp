/// @file    DX12DeviceHost.cpp
/// @brief   DXGI ファクトリーとデバイスの作成、アダプターの選択、ドライバー情報のログ、GPU 検証の InfoQueue 設定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12DeviceHost.hpp"
#include "DX12CheckResult.hpp"
#include "DX12ObjectNaming.hpp"
#include <Windows.h>

#include "../GpuValidation.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/StringUtils.hpp>
#include "GraphicsRuntimeContract.hpp"
#include <cwchar>
#include <iterator>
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

bool DX12DeviceHost::Initialize()
{
    // DXGI ファクトリーと D3D12 デバイスを作り、このエンジンが必要とする機能 (SM 6.8・bindless など) を満たすか確認する。
    if (!CreateFactory() || !CreateDevice()) {
        return false;
    }
    SetObjectName(m_device.Get(), "FBZZ Device");
    LogRuntimeAndDriver();
    m_features.Query(m_device.Get());
    if (!m_features.ValidateRequired()) {
        return false;
    }
    ConfigureInfoQueue();
    return true;
}

void DX12DeviceHost::Shutdown()
{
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
    m_features.Reset();
    m_factory.Reset();

#if defined(FBZZ_GPU_VALIDATION)
    gpuvalidation::ReportLiveObjects(DXGI_DEBUG_D3D12, "D3D12");
#endif
}

bool DX12DeviceHost::CreateFactory()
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

bool DX12DeviceHost::CreateDevice()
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

void DX12DeviceHost::LogRuntimeAndDriver()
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

void DX12DeviceHost::ConfigureInfoQueue()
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

} // namespace fbzz::renderer
