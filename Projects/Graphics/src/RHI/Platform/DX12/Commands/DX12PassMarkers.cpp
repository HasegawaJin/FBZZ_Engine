/// @file    DX12PassMarkers.cpp
/// @brief   目印の書き込み先の作成と、コマンドリストへの記録。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "DX12PassMarkers.hpp"

#include "../DX12DeviceRemovedReport.hpp"
#include "../DX12ObjectNaming.hpp"
#include <Core/Logger/Logger.hpp>
#include <iterator>

namespace fbzz::renderer {
namespace {

constexpr std::size_t MARKER_MEMORY_BYTES = 65536; ///< 書き込み先の大きさ。既存のメモリをヒープにできる最小の単位。
constexpr uint32_t BEGUN_SLOT = 0; ///< GPU が到達した、始まりの番号を書く場所。
constexpr uint32_t ENDED_SLOT = 1; ///< GPU が終えた、終わりの番号を書く場所。

/// @brief 目印を使う設定か。使わない場合は、その理由をログへ出す。
bool IsRequested()
{
    wchar_t value[2]{};
    const DWORD length = GetEnvironmentVariableW(L"FBZZ_PASS_MARKERS", value, static_cast<DWORD>(std::size(value)));
    if (length == 1 && value[0] == L'0') {
        FBZZ_LOG_INFO("Pass markers: off (FBZZ_PASS_MARKERS=0)");
        return false;
    }
    // PIX の計測に目印を書く命令の分を混ぜない。
    if (GetModuleHandleW(L"WinPixGpuCapturer.dll") != nullptr) {
        FBZZ_LOG_INFO("Pass markers: off while the PIX GPU capturer is loaded");
        return false;
    }
    return true;
}

/// @brief CPU のメモリをヒープにすることと、この種類のリストから即値を書くことの、両方ができる GPU か。
bool IsSupported(ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type)
{
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_existing_heaps D3D12_FEATURE_DATA_EXISTING_HEAPS
    D3D12_FEATURE_DATA_EXISTING_HEAPS heaps{};
    if (FAILED(device.CheckFeatureSupport(D3D12_FEATURE_EXISTING_HEAPS, &heaps, sizeof(heaps))) || !heaps.Supported) {
        return false;
    }
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_d3d12_options3 WriteBufferImmediateSupportFlags
    D3D12_FEATURE_DATA_D3D12_OPTIONS3 options{};
    if (FAILED(device.CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &options, sizeof(options)))) {
        return false;
    }
    const auto required = type == D3D12_COMMAND_LIST_TYPE_COMPUTE ? D3D12_COMMAND_LIST_SUPPORT_FLAG_COMPUTE : D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT;
    return (options.WriteBufferImmediateSupportFlags & required) != 0;
}

} // namespace

DX12PassMarkers::DX12PassMarkers() = default;

DX12PassMarkers::~DX12PassMarkers()
{
    Shutdown();
}

void DX12PassMarkers::Initialize(ID3D12Device* device, ID3D12GraphicsCommandList* commands, std::string_view queueName)
{
    Shutdown();
    if (device == nullptr || commands == nullptr || !IsRequested()) {
        return;
    }

    // 使えない GPU でも描画には影響しないので、DRED の記録だけに頼って続ける。
    m_queueName = queueName;
    const bool ready = IsSupported(*device, commands->GetType()) && SUCCEEDED(commands->QueryInterface(IID_PPV_ARGS(&m_commands)))
        && CreateBuffer(*device);
    if (!ready) {
        FBZZ_LOG_INFO("Pass markers: not available on \"%s\". GPU crashes on it are described from DRED only", m_queueName.c_str());
        Shutdown();
        return;
    }
    m_source = std::make_unique<dred::RecordSource>(device, [this] { return Describe(); });
}

bool DX12PassMarkers::CreateBuffer(ID3D12Device& device)
{
    // デバイスを失うと GPU のメモリの中身は消える。先に CPU のメモリを取り、それを GPU に見せることで、失った後も読めるようにする。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device3-openexistingheapfromaddress ID3D12Device3::OpenExistingHeapFromAddress
    m_memory = VirtualAlloc(nullptr, MARKER_MEMORY_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (m_memory == nullptr) {
        return false;
    }
    Microsoft::WRL::ComPtr<ID3D12Device3> device3;
    if (FAILED(device.QueryInterface(IID_PPV_ARGS(&device3)))
        || FAILED(device3->OpenExistingHeapFromAddress(m_memory, IID_PPV_ARGS(&m_heap)))) {
        return false;
    }
    SetPartObjectName(m_heap.Get(), m_queueName, "Pass Marker Heap");

    // ヒープは複数の GPU で共有できる種類になるので、置くバッファにも同じ指定が要る。
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = MARKER_MEMORY_BYTES;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
    if (FAILED(device.CreatePlacedResource(m_heap.Get(), 0, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_buffer)))) {
        return false;
    }
    SetPartObjectName(m_buffer.Get(), m_queueName, "Pass Markers");
    return true;
}

void DX12PassMarkers::Shutdown()
{
    // 報告から先に外す。外し終えれば、別のスレッドが Describe を呼んでいることはない。
    m_source.reset();
    m_buffer.Reset();
    m_heap.Reset();
    m_commands.Reset();
    if (m_memory != nullptr) {
        VirtualFree(m_memory, 0, MEM_RELEASE);
        m_memory = nullptr;
    }
}

void DX12PassMarkers::Begin(std::string_view name)
{
    if (!m_buffer) {
        return;
    }
    uint32_t value = 0;
    {
        const std::lock_guard lock(m_mutex);
        value = m_track.Begin(name);
    }
    // 始まりは、GPU がこの位置の命令を読み始めた時点で書かせる。前のパスの完了は待たない。
    Write(BEGUN_SLOT, value, D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN);
}

void DX12PassMarkers::End()
{
    if (!m_buffer) {
        return;
    }
    uint32_t value = 0;
    {
        const std::lock_guard lock(m_mutex);
        if (!m_track.End(value)) {
            return;
        }
    }
    // 終わりは、ここまでの命令がすべて終わった時点で書かせる。
    Write(ENDED_SLOT, value, D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT);
}

std::vector<std::string> DX12PassMarkers::Describe() const
{
    // GPU が書く場所なので、コンパイラーに読み取りを省かせない。
    const volatile uint32_t* const slots = static_cast<const volatile uint32_t*>(m_memory);
    const uint32_t begun = slots[BEGUN_SLOT];
    const uint32_t ended = slots[ENDED_SLOT];
    const std::lock_guard lock(m_mutex);
    return m_track.Describe(m_queueName, begun, ended);
}

void DX12PassMarkers::Write(uint32_t slot, uint32_t value, D3D12_WRITEBUFFERIMMEDIATE_MODE mode)
{
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_writebufferimmediate_mode D3D12_WRITEBUFFERIMMEDIATE_MODE
    const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER parameter{m_buffer->GetGPUVirtualAddress() + slot * sizeof(uint32_t), value};
    m_commands->WriteBufferImmediate(1, &parameter, &mode);
}

} // namespace fbzz::renderer
