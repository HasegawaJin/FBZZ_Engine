/// @file    DX12ValidationMessages.hpp
/// @brief   D3D12 の検証メッセージを、起きた瞬間にログへ出す。
/// @author  Hasegawa Jin
/// @date    2026-12-30
/// @note 検証レイヤーが有効なときだけ働く。無効なら Attach は何もしない。
#pragma once
#include "../ValidationMessageFilter.hpp"
#include <Graphics/Api.hpp>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <wrl/client.h>

namespace fbzz::renderer {

/// @brief デバイスの検証メッセージの受け口。設定・受け取り・終了時の集計を持つ。
/// @note メッセージは、誤用した API を呼んだスレッドで、その呼び出しの途中に届く。直前のログと並べて読めば、どの処理が原因かが分かる。
/// @note デバイスへの参照を持つので、デバイスを手放す前に Detach する。
class DX12ValidationMessages final {
public:
    DX12ValidationMessages() = default;
    FBZZ_GRAPHICS_API ~DX12ValidationMessages();
    DX12ValidationMessages(const DX12ValidationMessages&) = delete;
    DX12ValidationMessages& operator=(const DX12ValidationMessages&) = delete;

    /// @brief 検証メッセージの種類と保管件数を設定し、受け取りを始める。
    /// @param[in] device メッセージを出すデバイス。
    /// @note 随時の受け取りに対応しない古い検証レイヤーでは、溜めておいて Detach でまとめて出す。
    void Attach(ID3D12Device& device);

    /// @brief 受け取りを止め、ログへ出さなかった繰り返しの件数を出す。冪等。
    void Detach();

private:
    /// @brief D3D12 が 1 件ごとに呼ぶ。
    /// @param[in] category 分類。使わない。
    /// @param[in] severity 重大さ。
    /// @param[in] id メッセージ番号。
    /// @param[in] description 本文。
    /// @param[in] context Attach した DX12ValidationMessages。
    static void __stdcall OnMessage(D3D12_MESSAGE_CATEGORY category, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id,
                                    LPCSTR description, void* context);
    /// @brief 保管するメッセージの種類・件数と、デバッガーを止める条件を決める。
    static void Configure(ID3D12InfoQueue& queue);

    Microsoft::WRL::ComPtr<ID3D12InfoQueue> m_queue; ///< 検証メッセージの保管庫。Attach から Detach まで持つ。
    Microsoft::WRL::ComPtr<ID3D12InfoQueue1> m_callbackQueue; ///< 随時の受け取りを登録した保管庫。登録できなければ空。
    DWORD m_callbackCookie = 0; ///< 登録を取り消すための番号。
    ValidationMessageFilter m_filter; ///< 同じメッセージの繰り返しを間引く。
};

} // namespace fbzz::renderer
