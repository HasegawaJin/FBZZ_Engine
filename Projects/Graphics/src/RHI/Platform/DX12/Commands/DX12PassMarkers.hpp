/// @file    DX12PassMarkers.hpp
/// @brief   GPU に、始めたパスと終えたパスの番号を書かせる。GPU が落ちた後も読めるので、止まったパスが分かる。
/// @author  Hasegawa Jin
/// @date    2026-12-30
/// @note DRED (DX12DeviceRemovedReport) は、失った理由が DEVICE_RESET のときに進み具合を残さないことがある。その場合でも場所が分かるようにする。
/// @see Docs/design/gpu-diagnostics.md
#pragma once
#include <Graphics/Api.hpp>

#include <cstdint>
#include <d3d12.h>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include <wrl/client.h>
#include "DX12PassMarkerTrack.hpp"

namespace fbzz::renderer {

namespace dred {
class RecordSource;
}

/// @brief 1 つのキューの目印。書き込み先は CPU のメモリをそのまま GPU に見せたもので、デバイスを失っても消えない。
/// @note 環境変数 FBZZ_PASS_MARKERS=0 で止められる。PIX で GPU をキャプチャーしている間も使わない。
/// @note 描画スレッド専用。報告だけは、デバイスを失ったことに気付いたスレッドから来る。
class DX12PassMarkers final {
public:
    FBZZ_GRAPHICS_API DX12PassMarkers();
    /// @pre GPU が書き込みを終えているか、デバイスを失っていること。
    FBZZ_GRAPHICS_API ~DX12PassMarkers();
    DX12PassMarkers(const DX12PassMarkers&) = delete;
    DX12PassMarkers& operator=(const DX12PassMarkers&) = delete;

    /// @brief 書き込み先を作り、デバイスを失ったときの報告に加わる。
    /// @param[in] device 作成に使うデバイス。Shutdown まで生存していること。
    /// @param[in] commands 目印を積むリスト。Reset して使い回すリストを 1 つだけ渡す。
    /// @param[in] queueName 報告に出すキューの名前。
    /// @note 止めてあるとき・この GPU で使えないときは理由をログへ出し、以降の Begin / End は何もしない。描画には影響しない。
    void Initialize(ID3D12Device* device, ID3D12GraphicsCommandList* commands, std::string_view queueName);
    /// @brief 報告から外れ、書き込み先を手放す。冪等。
    /// @pre GPU が書き込みを終えているか、デバイスを失っていること。
    void Shutdown();

    /// @brief パスの始まりを積む。
    /// @param[in] name パスの名前。
    void Begin(std::string_view name);
    /// @brief 最も内側のパスの終わりを積む。
    void End();

private:
    /// @brief 書き込み先のメモリとバッファを作る。
    /// @return 作れたら true。途中で失敗したときの後始末は呼び出し側が行う。
    [[nodiscard]] bool CreateBuffer(ID3D12Device& device);
    /// @brief 目印を 1 つ、リストへ積む。
    /// @param[in] slot 書き込み先の中の位置。uint32_t 何個目かで表す。
    /// @param[in] value 書かせる番号。
    /// @param[in] mode 前の命令の始まりを待つか、終わりを待つか。
    void Write(uint32_t slot, uint32_t value, D3D12_WRITEBUFFERIMMEDIATE_MODE mode);
    /// @return GPU が書いた番号から分かる、止まったパスの行。
    /// @pre 書き込み先があること。
    [[nodiscard]] std::vector<std::string> Describe() const;

    void* m_memory = nullptr; ///< GPU が書く CPU のメモリ。VirtualAlloc で取る。デバイスより長く残る。
    Microsoft::WRL::ComPtr<ID3D12Heap> m_heap; ///< m_memory を GPU から見えるようにしたヒープ。
    Microsoft::WRL::ComPtr<ID3D12Resource> m_buffer; ///< m_heap に置いた、書き込み先のバッファ。
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList2> m_commands; ///< 目印を積むリスト。
    std::string m_queueName; ///< 報告に出すキューの名前。
    mutable std::mutex m_mutex; ///< m_track を守る。記録は描画スレッド、報告はデバイスを失ったと気付いたスレッドが行う。
    DX12PassMarkerTrack m_track; ///< 番号とパスの名前の対応。
    std::unique_ptr<dred::RecordSource> m_source; ///< 報告への登録。生きている間だけ Describe が呼ばれるので、ほかのメンバーより後に作り、先に壊す。
};

} // namespace fbzz::renderer
