/// @file    DX12ValidationMessages.cpp
/// @brief   検証メッセージの受け取りの登録と、ログへの出力。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "DX12ValidationMessages.hpp"

#include "../GpuValidation.hpp"
#include <Core/Logger/Logger.hpp>
#include <iterator>

namespace fbzz::renderer {

DX12ValidationMessages::~DX12ValidationMessages()
{
    Detach();
}

void DX12ValidationMessages::Attach(ID3D12Device& device)
{
    if (!gpuvalidation::IsActive() || FAILED(device.QueryInterface(IID_PPV_ARGS(&m_queue)))) {
        return;
    }
    Configure(*m_queue.Get());

    // 保管庫の件数を毎フレーム読むのではなく、起きたときに呼んでもらう。何も起きないフレームに費用がかからない。
    // 出力窓を止める設定 (SetMuteDebugOutput) は、絞り込みに従う受け取りまで止める。絞り込みを無視する指定で受け取り、重大さは OnMessage で選ぶ。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12sdklayers/nf-d3d12sdklayers-id3d12infoqueue1-registermessagecallback ID3D12InfoQueue1::RegisterMessageCallback
    Microsoft::WRL::ComPtr<ID3D12InfoQueue1> callbackQueue;
    if (FAILED(m_queue.As(&callbackQueue))
        || FAILED(callbackQueue->RegisterMessageCallback(&OnMessage, D3D12_MESSAGE_CALLBACK_IGNORE_FILTERS, this, &m_callbackCookie))) {
        FBZZ_LOG_WARN("DX12Context: this validation layer cannot report messages immediately; they are written at shutdown");
        return;
    }
    m_callbackQueue = std::move(callbackQueue);
}

void DX12ValidationMessages::Detach()
{
    if (!m_queue) {
        return;
    }
    // 随時の受け取りができていれば、保管庫に残っているのは出し終えたものだけ。できていなければ、ここでまとめて出す。
    if (m_callbackQueue) {
        static_cast<void>(m_callbackQueue->UnregisterMessageCallback(m_callbackCookie));
        m_callbackQueue.Reset();
        m_queue->ClearStoredMessages();
    }
    else {
        gpuvalidation::DrainStoredMessages(*m_queue.Get(), "DX12Context");
    }
    m_queue.Reset();

    for (const auto& suppressed : m_filter.TakeSuppressed()) {
        FBZZ_LOG_WARN("GpuValidation: message id=%d occurred %llu times; %llu were written to the log", suppressed.id,
                      static_cast<unsigned long long>(suppressed.total), static_cast<unsigned long long>(suppressed.shown));
    }
}

void __stdcall DX12ValidationMessages::OnMessage(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id,
                                                 LPCSTR description, void* context)
{
    // 資源の作成と破棄の実況は捨てる。絞り込みを無視して受け取っているので、保管庫の設定とは別にここでも選ぶ。
    if (severity == D3D12_MESSAGE_SEVERITY_INFO || severity == D3D12_MESSAGE_SEVERITY_MESSAGE) {
        return;
    }

    auto* const self = static_cast<DX12ValidationMessages*>(context);
    const char* const text = description != nullptr ? description : "(no description)";
    const auto decision = self->m_filter.Accept(static_cast<int>(id), text);
    if (decision == ValidationMessageFilter::Decision::COUNT_ONLY) {
        return;
    }

    gpuvalidation::LogMessage(static_cast<int>(severity), static_cast<int>(id), text);
    if (decision == ValidationMessageFilter::Decision::SHOW_LAST) {
        FBZZ_LOG_WARN("GpuValidation: further copies of id=%d are only counted; the total is written at shutdown", static_cast<int>(id));
    }
}

void DX12ValidationMessages::Configure(ID3D12InfoQueue& queue)
{
    // デバッガーの出力窓へは 1 件ごとに書かせない。デバッガー接続時はミリ秒級の費用がかかり、同じ内容はログへ出る。
    queue.SetMuteDebugOutput(TRUE);
    queue.SetMessageCountLimit(static_cast<UINT64>(gpuvalidation::kMaxStoredMessages));
    queue.ClearStoredMessages();

    // デバッガーで調べられるときだけ、誤用した呼び出しの場所で止める。
    const BOOL breakOnError = gpuvalidation::ShouldBreakOnError() ? TRUE : FALSE;
    queue.SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, breakOnError);
    queue.SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, breakOnError);
    queue.SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_WARNING, FALSE);
    queue.SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_INFO, FALSE);
    queue.SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_MESSAGE, FALSE);

    // 警告以上は残す (解放漏れ・状態違反はここに出る)。資源の作成と破棄の実況になる 2 つは、量が多く問題の発見に役立たないので止める。
    D3D12_MESSAGE_SEVERITY deniedSeverities[] = {
        D3D12_MESSAGE_SEVERITY_INFO,
        D3D12_MESSAGE_SEVERITY_MESSAGE,
    };
    D3D12_INFO_QUEUE_FILTER filter{};
    filter.DenyList.NumSeverities = static_cast<UINT>(std::size(deniedSeverities));
    filter.DenyList.pSeverityList = deniedSeverities;
    queue.AddStorageFilterEntries(&filter);
}

} // namespace fbzz::renderer
