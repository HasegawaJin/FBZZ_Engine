/// @file    DX12DeviceRemovedReport.cpp
/// @brief   DRED の有効化と、GPU が落ちたときの記録の読み取り・整形。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "DX12DeviceRemovedReport.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/StringUtils.hpp>
#include <algorithm>
#include <cstdio>
#include <dxgi1_6.h>
#include <iterator>
#include <mutex>
#include <thread>
#include <utility>
#include <wrl/client.h>

namespace fbzz::renderer::dred {
namespace {

constexpr uint32_t HISTORY_CAPACITY = 65536; ///< D3D12 が 1 本のリストについて覚えておく命令の数。超えた分は古い方から上書きされる。
constexpr uint32_t MAX_VISITED_NODES = 4096; ///< 連結リストをたどる上限。壊れた記録で止まらなくなるのを防ぐ。
constexpr uint32_t MAX_SHOWN_LISTS = 8; ///< 終わっていないコマンドリストを、詳しく出す本数。
constexpr uint32_t MAX_SHOWN_ALLOCATIONS = 16; ///< ページフォルトのアドレスにあった資源を、生存・解放済みのそれぞれで出す件数。
constexpr uint32_t SHOWN_FINISHED_OPERATIONS = 4; ///< 止まった場所の前に出す、終わった命令の数。
constexpr std::size_t MODE_TEXT_CAPACITY = 8; ///< 環境変数 FBZZ_DRED の値を読む文字数。終端を含む。これより長い値は指定なしとして扱う。
constexpr std::size_t LINE_CAPACITY = 96; ///< 数値を書式で埋める行の文字数。終端を含む。
constexpr uint32_t SHOWN_UNFINISHED_OPERATIONS = 8; ///< 止まった場所から先に出す、終わっていない命令の数。

/// @brief 「このデバイスの詳しい記録は出した」という印を、デバイス自身に付けるための鍵。
constexpr GUID REPORTED_MARK{0x6f0d2c61, 0x52a7, 0x4c55, {0x9b, 0x1e, 0x37, 0x8d, 0x0a, 0xc4, 0x71, 0x2e}};

/// @brief 登録されている進み具合の一覧。
struct SourceRegistry {
    std::mutex mutex; ///< sources を守る。登録した関数を呼ぶ間も持ち、呼び出し中に登録元が消えないようにする。
    std::vector<const RecordSource*> sources; ///< 生きている登録。登録した順に並ぶ。
};

SourceRegistry& Registry()
{
    static SourceRegistry registry;
    return registry;
}

/// @brief 同じデバイスかを比べるための印。インターフェースの版が違っても、同じデバイスなら同じ値になる。
/// @see https://learn.microsoft.com/en-us/windows/win32/com/rules-for-implementing-queryinterface Objects must have identity
const IUnknown* IdentityOf(ID3D12Device& device)
{
    Microsoft::WRL::ComPtr<IUnknown> identity;
    static_cast<void>(device.QueryInterface(IID_PPV_ARGS(&identity)));
    return identity.Get();
}

/// @brief デバッグ名を UTF-8 にする。SetName で付けた名前は W、古い方法で付けた名前は A に入る。
std::string ObjectName(const wchar_t* wide, const char* narrow)
{
    if (wide != nullptr && wide[0] != L'\0') {
        return util::StringUtils::ToNarrow(std::wstring(wide));
    }
    if (narrow != nullptr && narrow[0] != '\0') {
        return narrow;
    }
    return "(unnamed)";
}

/// @brief デバイスが失われた理由の名前。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-error DXGI_ERROR
const char* ReasonName(HRESULT reason)
{
    switch (reason) {
    case DXGI_ERROR_DEVICE_HUNG:
        return "DXGI_ERROR_DEVICE_HUNG";
    case DXGI_ERROR_DEVICE_REMOVED:
        return "DXGI_ERROR_DEVICE_REMOVED";
    case DXGI_ERROR_DEVICE_RESET:
        return "DXGI_ERROR_DEVICE_RESET";
    case DXGI_ERROR_DRIVER_INTERNAL_ERROR:
        return "DXGI_ERROR_DRIVER_INTERNAL_ERROR";
    case DXGI_ERROR_INVALID_CALL:
        return "DXGI_ERROR_INVALID_CALL";
    default:
        return "unknown reason";
    }
}

/// @brief 命令の名前。このエンジンが使わない命令は番号で書く。
std::string OperationName(D3D12_AUTO_BREADCRUMB_OP operation)
{
    switch (operation) {
    case D3D12_AUTO_BREADCRUMB_OP_SETMARKER:
        return "SetMarker";
    case D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT:
        return "BeginEvent";
    case D3D12_AUTO_BREADCRUMB_OP_ENDEVENT:
        return "EndEvent";
    case D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED:
        return "DrawInstanced";
    case D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED:
        return "DrawIndexedInstanced";
    case D3D12_AUTO_BREADCRUMB_OP_EXECUTEINDIRECT:
        return "ExecuteIndirect";
    case D3D12_AUTO_BREADCRUMB_OP_DISPATCH:
        return "Dispatch";
    case D3D12_AUTO_BREADCRUMB_OP_DISPATCHMESH:
        return "DispatchMesh";
    case D3D12_AUTO_BREADCRUMB_OP_DISPATCHRAYS:
        return "DispatchRays";
    case D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION:
        return "CopyBufferRegion";
    case D3D12_AUTO_BREADCRUMB_OP_COPYTEXTUREREGION:
        return "CopyTextureRegion";
    case D3D12_AUTO_BREADCRUMB_OP_COPYRESOURCE:
        return "CopyResource";
    case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCE:
        return "ResolveSubresource";
    case D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW:
        return "ClearRenderTargetView";
    case D3D12_AUTO_BREADCRUMB_OP_CLEARUNORDEREDACCESSVIEW:
        return "ClearUnorderedAccessView";
    case D3D12_AUTO_BREADCRUMB_OP_CLEARDEPTHSTENCILVIEW:
        return "ClearDepthStencilView";
    case D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER:
        return "ResourceBarrier";
    case D3D12_AUTO_BREADCRUMB_OP_PRESENT:
        return "Present";
    case D3D12_AUTO_BREADCRUMB_OP_RESOLVEQUERYDATA:
        return "ResolveQueryData";
    case D3D12_AUTO_BREADCRUMB_OP_BEGINSUBMISSION:
        return "BeginSubmission";
    case D3D12_AUTO_BREADCRUMB_OP_ENDSUBMISSION:
        return "EndSubmission";
    case D3D12_AUTO_BREADCRUMB_OP_BUILDRAYTRACINGACCELERATIONSTRUCTURE:
        return "BuildRaytracingAccelerationStructure";
    case D3D12_AUTO_BREADCRUMB_OP_COPYRAYTRACINGACCELERATIONSTRUCTURE:
        return "CopyRaytracingAccelerationStructure";
    default:
        return "operation " + std::to_string(static_cast<int>(operation));
    }
}

/// @brief 不正なアドレスにあったものの種類。
std::string AllocationTypeName(D3D12_DRED_ALLOCATION_TYPE type)
{
    switch (type) {
    case D3D12_DRED_ALLOCATION_TYPE_RESOURCE:
        return "resource";
    case D3D12_DRED_ALLOCATION_TYPE_HEAP:
        return "heap";
    case D3D12_DRED_ALLOCATION_TYPE_DESCRIPTOR_HEAP:
        return "descriptor heap";
    case D3D12_DRED_ALLOCATION_TYPE_PIPELINE_STATE:
        return "pipeline state";
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_ALLOCATOR:
        return "command allocator";
    case D3D12_DRED_ALLOCATION_TYPE_QUERY_HEAP:
        return "query heap";
    default:
        return "type " + std::to_string(static_cast<int>(type));
    }
}

/// @brief 1 本のコマンドリストの記録を、命令の通し番号で読む。
class ListHistory final {
public:
    explicit ListHistory(const D3D12_AUTO_BREADCRUMB_NODE1& node)
        : m_node(node)
        , m_completed(node.pLastBreadcrumbValue != nullptr ? (std::min)(*node.pLastBreadcrumbValue, node.BreadcrumbCount) : 0)
        , m_oldest(node.BreadcrumbCount > HISTORY_CAPACITY ? node.BreadcrumbCount - HISTORY_CAPACITY : 0)
    {
    }

    [[nodiscard]] uint32_t Count() const { return m_node.BreadcrumbCount; }
    /// @brief GPU が終えた命令の数。番号がこれ以上の命令は終わっていない。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/DeviceRemovedExtendedData.html pLastBreadcrumbValue: number of GPU-completed render operations.
    [[nodiscard]] uint32_t Completed() const { return m_completed; }
    /// @brief 上書きされずに残っている、最も古い命令の番号。
    [[nodiscard]] uint32_t Oldest() const { return m_oldest; }

    /// @brief 命令の種類。
    /// @pre Oldest() <= index < Count()、かつ記録の配列があること。
    [[nodiscard]] D3D12_AUTO_BREADCRUMB_OP Operation(uint32_t index) const { return m_node.pCommandHistory[index % HISTORY_CAPACITY]; }
    [[nodiscard]] bool HasOperations() const { return m_node.pCommandHistory != nullptr; }

    /// @brief 命令に付いた PIX の名前。付いていなければ空。
    [[nodiscard]] std::string Label(uint32_t index) const
    {
        // 名前の一覧は番号の小さい順に並んでいる。
        const auto* const first = m_node.pBreadcrumbContexts;
        if (first == nullptr) {
            return {};
        }
        const auto* const last = first + m_node.BreadcrumbContextsCount;
        const auto* const found = std::lower_bound(first, last, index,
            [](const D3D12_DRED_BREADCRUMB_CONTEXT& context, uint32_t wanted) { return context.BreadcrumbIndex < wanted; });
        if (found == last || found->BreadcrumbIndex != index || found->pContextString == nullptr) {
            return {};
        }
        return util::StringUtils::ToNarrow(std::wstring(found->pContextString));
    }

    /// @brief GPU が止まった時点で、始まっていて終わっていない PIX の区間を外側から並べる。
    [[nodiscard]] std::string OpenScopes() const
    {
        // 終わった命令を先頭から再生し、始まりで積み、終わりで降ろす。
        std::vector<std::string> scopes;
        for (uint32_t index = m_oldest; index < m_completed; ++index) {
            const auto operation = Operation(index);
            if (operation == D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT) {
                const std::string label = Label(index);
                scopes.push_back(label.empty() ? "?" : label);
            }
            else if (operation == D3D12_AUTO_BREADCRUMB_OP_ENDEVENT && !scopes.empty()) {
                scopes.pop_back();
            }
        }
        if (scopes.empty()) {
            return "(outside every marker)";
        }

        std::string path;
        for (const auto& scope : scopes) {
            if (!path.empty()) {
                path += " > ";
            }
            path += scope;
        }
        return path;
    }

private:
    const D3D12_AUTO_BREADCRUMB_NODE1& m_node; ///< 読む記録。D3D12 が所有する。
    uint32_t m_completed = 0; ///< GPU が終えた命令の数。
    uint32_t m_oldest = 0; ///< 残っている最も古い命令の番号。
};

/// @brief 終わっていない 1 本のコマンドリストを行にする。
void AppendUnfinishedList(const D3D12_AUTO_BREADCRUMB_NODE1& node, const ListHistory& history, std::vector<std::string>& lines)
{
    lines.push_back("  command list \"" + ObjectName(node.pCommandListDebugNameW, node.pCommandListDebugNameA)
        + "\" on queue \"" + ObjectName(node.pCommandQueueDebugNameW, node.pCommandQueueDebugNameA) + "\": "
        + std::to_string(history.Completed()) + " of " + std::to_string(history.Count()) + " operations finished");
    if (!history.HasOperations()) {
        return;
    }
    lines.push_back("    inside: " + history.OpenScopes());

    // 止まった場所の前後だけを出す。長いリストを全部出すと、クラッシュレポートに残るログの末尾から原因が押し出される。
    const uint32_t completed = history.Completed();
    const uint32_t shownBefore = (std::min)(SHOWN_FINISHED_OPERATIONS, completed);
    const uint32_t first = (std::max)(completed - shownBefore, history.Oldest());
    const uint32_t last = (std::min)(completed + SHOWN_UNFINISHED_OPERATIONS, history.Count());
    for (uint32_t index = first; index < last; ++index) {
        std::string line = index < completed ? "    finished     #" : "    not finished #";
        line += std::to_string(index);
        line += ' ';
        line += OperationName(history.Operation(index));
        const std::string label = history.Label(index);
        if (!label.empty()) {
            line += " \"" + label + "\"";
        }
        lines.push_back(std::move(line));
    }
}

/// @brief 不正なアドレスにあった資源の名前を並べる。
void AppendAllocations(const char* heading, const D3D12_DRED_ALLOCATION_NODE1* head, std::vector<std::string>& lines)
{
    uint32_t count = 0;
    for (const auto* node = head; node != nullptr && count < MAX_VISITED_NODES; node = node->pNext, ++count) {
        if (count < MAX_SHOWN_ALLOCATIONS) {
            lines.push_back(std::string("    ") + heading + " \"" + ObjectName(node->ObjectNameW, node->ObjectNameA) + "\" ("
                + AllocationTypeName(node->AllocationType) + ")");
        }
    }
    if (count > MAX_SHOWN_ALLOCATIONS) {
        lines.push_back(std::string("    ") + heading + " ... and " + std::to_string(count - MAX_SHOWN_ALLOCATIONS) + " more");
    }
}

/// @brief デバイスを作った GPU の名前とドライバーの版。
std::string DescribeAdapter(ID3D12Device& device)
{
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))
        || FAILED(factory->EnumAdapterByLuid(device.GetAdapterLuid(), IID_PPV_ARGS(&adapter)))) {
        // ドライバーを入れ替えた・GPU を外したときは、作ったときのアダプターがもう無い。
        return "the adapter is no longer available";
    }

    DXGI_ADAPTER_DESC1 desc{};
    adapter->GetDesc1(&desc);
    std::string text = util::StringUtils::ToNarrow(std::wstring(desc.Description));
    LARGE_INTEGER version{};
    /// @see https://learn.microsoft.com/windows/win32/api/dxgi/nf-dxgi-idxgiadapter-checkinterfacesupport pUMDVersion.
    if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version))) {
        text += ", driver " + std::to_string(HIWORD(version.HighPart)) + '.' + std::to_string(LOWORD(version.HighPart)) + '.'
            + std::to_string(HIWORD(version.LowPart)) + '.' + std::to_string(LOWORD(version.LowPart));
    }
    return text;
}

/// @brief このデバイスの記録を出す役目を、最初の 1 回だけ引き受ける。
bool ClaimReport(ID3D12Device& device)
{
    // 描画スレッドと読み込みスレッドが同時に気付くことがある。
    static std::mutex mutex;
    const std::lock_guard lock(mutex);
    UINT size = 0;
    if (SUCCEEDED(device.GetPrivateData(REPORTED_MARK, &size, nullptr)) && size > 0) {
        return false;
    }
    const uint8_t reported = 1;
    static_cast<void>(device.SetPrivateData(REPORTED_MARK, sizeof(reported), &reported));
    return true;
}

/// @brief D3D12 が覚えている記録を読み、行にする。
std::vector<std::string> CollectRecords(ID3D12Device& device)
{
    Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedData2> data;
    if (FAILED(device.QueryInterface(IID_PPV_ARGS(&data)))) {
        return {"  DRED is not supported by this D3D12 runtime"};
    }

    // 失ったと分かった直後は、呼び出しが成功しても記録が空だったという報告がある。読めるまで待つ。
    // 理由が DEVICE_RESET のときは、待っても空のままのことがある (RTX 4070 で確認)。
    /// @see https://github.com/microsoft/DirectX-Graphics-Samples/issues/679 失った直後に読むと空になるという報告。
    D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 breadcrumbs{};
    HRESULT breadcrumbResult = S_OK;
    const auto start = std::chrono::steady_clock::now();
    const bool finished = WaitForRecord(
        [&] {
            breadcrumbs = {};
            breadcrumbResult = data->GetAutoBreadcrumbsOutput1(&breadcrumbs);
            // 記録を切っているなどの失敗は、待っても変わらない。
            const bool pending = breadcrumbResult == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE
                || (SUCCEEDED(breadcrumbResult) && breadcrumbs.pHeadAutoBreadcrumbNode == nullptr);
            return !pending;
        },
        [](std::chrono::milliseconds duration) { std::this_thread::sleep_for(duration); });
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);

    // どれだけ待ったかも残す。空のときに、待ちが足りないのか、記録そのものが無いのかを見分ける手がかりになる。
    std::vector<std::string> lines;
    char text[LINE_CAPACITY]{};
    if (SUCCEEDED(breadcrumbResult)) {
        std::snprintf(text, sizeof(text), "  command progress: %s after %lld ms", finished ? "read" : "still empty",
                      static_cast<long long>(waited.count()));
        lines.emplace_back(text);
        const auto progress = DescribeBreadcrumbs(breadcrumbs.pHeadAutoBreadcrumbNode);
        lines.insert(lines.end(), progress.begin(), progress.end());
    }
    else {
        std::snprintf(text, sizeof(text), "  no command progress is available (HRESULT=0x%08X)", static_cast<unsigned int>(breadcrumbResult));
        lines.emplace_back(text);
    }

    D3D12_DRED_PAGE_FAULT_OUTPUT2 fault{};
    if (SUCCEEDED(data->GetPageFaultAllocationOutput2(&fault))) {
        const auto faultLines = DescribePageFault(fault);
        lines.insert(lines.end(), faultLines.begin(), faultLines.end());
    }
    return lines;
}

/// @brief この起動で使う細かさを決める。記録しない場合は、その理由をログへ出す。
Mode ReadMode()
{
    wchar_t value[MODE_TEXT_CAPACITY]{};
    const DWORD length = GetEnvironmentVariableW(L"FBZZ_DRED", value, static_cast<DWORD>(std::size(value)));
    const bool readable = length > 0 && length < std::size(value);
    const Mode mode = ParseMode(readable ? std::wstring_view(value, length) : std::wstring_view());
    if (mode == Mode::OFF) {
        FBZZ_LOG_INFO("DRED: off (FBZZ_DRED=0). D3D12 will not record command progress or page faults");
        return Mode::OFF;
    }
    // PIX の計測に、進み具合を書く命令の分を混ぜない。
    if (GetModuleHandleW(L"WinPixGpuCapturer.dll") != nullptr) {
        FBZZ_LOG_INFO("DRED: off while the PIX GPU capturer is loaded");
        return Mode::OFF;
    }
    return mode;
}

/// @brief これから作るデバイスに、進み具合とページフォルトを記録させる。
void ApplySettings(Mode mode)
{
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nn-d3d12-id3d12deviceremovedextendeddatasettings2 ID3D12DeviceRemovedExtendedDataSettings2
    Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedDataSettings2> settings;
    if (FAILED(D3D12GetDebugInterface(IID_PPV_ARGS(&settings)))) {
        FBZZ_LOG_WARN("DRED: unavailable in this D3D12 runtime. Command progress and page faults will not be recorded");
        return;
    }
    settings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    settings->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    settings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);

    // すべての命令を記録すると GPU の時間が 2〜5% 延びる (公式の目安)。既定では、パスの境目にある区間の印だけにする。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/use-dred Auto-breadcrumbs の負荷。
    const bool markersOnly = mode == Mode::MARKERS;
    settings->UseMarkersOnlyAutoBreadcrumbs(markersOnly ? TRUE : FALSE);
    FBZZ_LOG_INFO("DRED: recording %s and page faults (FBZZ_DRED=0 turns it off, FBZZ_DRED=full records every operation)",
                  markersOnly ? "pass markers" : "every operation");
}

} // namespace

Mode ParseMode(std::wstring_view value)
{
    if (value == L"0") {
        return Mode::OFF;
    }
    if (value == L"full") {
        return Mode::ALL_OPERATIONS;
    }
    return Mode::MARKERS;
}

void Enable()
{
    // 設定はプロセス全体に効き、作った後のデバイスには反映されないので、最初の 1 回だけ行う。
    static std::once_flag once;
    std::call_once(once, [] {
        const Mode mode = ReadMode();
        if (mode != Mode::OFF) {
            ApplySettings(mode);
        }
    });
}

bool WaitForRecord(const std::function<bool()>& tryRead, const std::function<void(std::chrono::milliseconds)>& sleep)
{
    for (uint32_t attempt = 0; attempt < RECORD_POLL_LIMIT; ++attempt) {
        if (tryRead()) {
            return true;
        }
        sleep(RECORD_POLL_INTERVAL);
    }
    return tryRead();
}

std::vector<std::string> DescribeBreadcrumbs(const D3D12_AUTO_BREADCRUMB_NODE1* head)
{
    if (head == nullptr) {
        return {"  D3D12 left no command progress"};
    }

    // 終わったリストは原因ではないので、終わっていないものだけを出す。
    std::vector<std::string> lines;
    uint32_t visited = 0;
    uint32_t unfinished = 0;
    for (const auto* node = head; node != nullptr && visited < MAX_VISITED_NODES; node = node->pNext, ++visited) {
        const ListHistory history(*node);
        if (history.Completed() == history.Count()) {
            continue;
        }
        if (unfinished < MAX_SHOWN_LISTS) {
            AppendUnfinishedList(*node, history, lines);
        }
        ++unfinished;
    }

    if (unfinished == 0) {
        lines.emplace_back("  every recorded command list had finished");
    }
    if (unfinished > MAX_SHOWN_LISTS) {
        lines.push_back("  ... and " + std::to_string(unfinished - MAX_SHOWN_LISTS) + " more unfinished command lists");
    }
    return lines;
}

std::vector<std::string> DescribePageFault(const D3D12_DRED_PAGE_FAULT_OUTPUT2& fault)
{
    const bool hasAllocations = fault.pHeadExistingAllocationNode != nullptr || fault.pHeadRecentFreedAllocationNode != nullptr;
    if (fault.PageFaultVA == 0 && !hasAllocations) {
        return {"  no GPU page fault was recorded"};
    }

    char heading[LINE_CAPACITY]{};
    std::snprintf(heading, sizeof(heading), "  page fault at GPU address 0x%016llX", static_cast<unsigned long long>(fault.PageFaultVA));
    std::vector<std::string> lines{heading};
    AppendAllocations("live: ", fault.pHeadExistingAllocationNode, lines);
    AppendAllocations("freed:", fault.pHeadRecentFreedAllocationNode, lines);
    if (!hasAllocations) {
        lines.emplace_back("    no named object was at this address");
    }
    return lines;
}

RecordSource::RecordSource(ID3D12Device* device, Describe describe)
    : m_device(device != nullptr ? IdentityOf(*device) : nullptr), m_describe(std::move(describe))
{
    auto& registry = Registry();
    const std::lock_guard lock(registry.mutex);
    registry.sources.push_back(this);
}

RecordSource::~RecordSource()
{
    auto& registry = Registry();
    const std::lock_guard lock(registry.mutex);
    std::erase(registry.sources, this);
}

std::vector<std::string> DescribeSources(ID3D12Device* device)
{
    if (device == nullptr) {
        return {};
    }
    const IUnknown* const identity = IdentityOf(*device);

    // 同じ GPU で作ったデバイスは 1 つを共有するので、登録が複数見つかることがある。
    std::vector<std::string> lines;
    auto& registry = Registry();
    const std::lock_guard lock(registry.mutex);
    for (const RecordSource* const source : registry.sources) {
        if (source->m_device != identity) {
            continue;
        }
        auto described = source->m_describe();
        std::move(described.begin(), described.end(), std::back_inserter(lines));
    }
    return lines;
}

bool ReportIfDeviceRemoved(ID3D12Device* device, const char* operation)
{
    if (device == nullptr) {
        return false;
    }
    const HRESULT reason = device->GetDeviceRemovedReason();
    if (SUCCEEDED(reason)) {
        return false;
    }
    if (!ClaimReport(*device)) {
        return true;
    }

    FBZZ_LOG_ERROR("DX12: the GPU device was lost (noticed at %s): %s (0x%08X)", operation, ReasonName(reason), static_cast<unsigned int>(reason));
    FBZZ_LOG_ERROR("  GPU: %s", DescribeAdapter(*device).c_str());
    // 自前の目印はすぐ読める。D3D12 の記録は最大で約 3 秒待つので、その間に終了させられても残るように先に出す。
    for (const auto& line : DescribeSources(device)) {
        FBZZ_LOG_ERROR("%s", line.c_str());
    }
    for (const auto& line : CollectRecords(*device)) {
        FBZZ_LOG_ERROR("%s", line.c_str());
    }
    return true;
}

} // namespace fbzz::renderer::dred
