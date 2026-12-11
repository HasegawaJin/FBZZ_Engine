/// @file    DX12StateTracker.hpp
/// @brief   DirectX 12 リソース状態を追跡して必要な遷移バリアだけを記録する。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Graphics/Api.hpp>

#include <cstdint>
#include <d3d12.h>
#include <unordered_map>
#include <vector>

namespace fbzz::renderer {

class DX12StateTracker final {
public:
    /// @brief リソースを追跡対象に加える。
    /// @param[in] resource 追跡する資源。
    /// @param[in] initialState 登録時点のリソース状態。
    FBZZ_GRAPHICS_API void Register(ID3D12Resource* resource, D3D12_RESOURCE_STATES initialState);
    /// @brief リソースを追跡対象から外す。
    /// @param[in] resource 外す資源。
    FBZZ_GRAPHICS_API void Remove(ID3D12Resource* resource);

    /// @note フレーム外の読み戻しは、現在の状態から遷移して同じ状態に復帰する。
    [[nodiscard]] bool ReadState(ID3D12Resource* resource, D3D12_RESOURCE_STATES& state) const
    {
        const auto found = m_states.find(resource);
        if (found == m_states.end()) {
            return false;
        }
        state = found->second;
        return true;
    }

    /// @note 単発の遷移。QueueTransition + FlushBarriers を即座に行う (1 リソース = 1 ResourceBarrier 呼び出し)。
    FBZZ_GRAPHICS_API void Transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource,
                    D3D12_RESOURCE_STATES requiredState);

    /// @note 複数リソースの遷移を溜め込み、FlushBarriers でまとめて 1 回の ResourceBarrier 呼び出しに一括化する。
    /// @note Submit/Dispatch/SetRenderTarget はバインド地点ごとに複数リソースを遷移させるが、
    /// @note       1 件ずつ発行すると draw/dispatch 回数分の API 呼び出しが積み重なるため。
    FBZZ_GRAPHICS_API void QueueTransition(ID3D12Resource* resource, D3D12_RESOURCE_STATES requiredState);
    /// @brief 保留中のバリアをコマンドリストへ発行して空にする。
    /// @param[in,out] commands 発行先のコマンドリスト。
    FBZZ_GRAPHICS_API void FlushBarriers(ID3D12GraphicsCommandList* commands);

    /// @brief 追跡中のリソースをすべて COMMON へ移す遷移を溜める。
    /// @note 非同期コンピュート区間へ入る前に、描画キュー側で呼ぶ。COMPUTE キューは
    /// @note       PIXEL_SHADER_RESOURCE / RENDER_TARGET / DEPTH_* を扱えず、その状態のまま渡すと
    /// @note       コンピュート側で遷移も使用もできない。COMMON はどのキューでも合法で、そこからなら
    /// @note       UNORDERED_ACCESS / NON_PIXEL_SHADER_RESOURCE へ自由に移せる。
    /// @note 「区間が触るリソースだけ」を宣言させないのは、宣言漏れが «たまに壊れる» 形でしか
    /// @note       現れず、絵から原因に辿りつけないため。
    /// @see Docs/design/async-compute.md §3
    FBZZ_GRAPHICS_API void QueueTransitionAllToCommon();

    /// @brief ヒープへ置いた資源を、追跡対象へ «未活性» で加える。最初の ActivateAliased までは、バリアも状態の変更も出さない。
    /// @param[in] resource 置いた資源。
    /// @param[in] heap 置いたヒープ。
    /// @param[in] offset ヒープ先頭からの位置 [byte]。
    /// @param[in] sizeBytes 資源が使う範囲の大きさ [byte]。
    /// @note 活性かどうかを持つのは、同じ領域を使う別の資源が使われているあいだ、こちらへバリアを出してはならないため (QueueTransitionAllToCommon が見る)。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/memory-aliasing-and-data-inheritance Memory Aliasing and Data Inheritance
    FBZZ_GRAPHICS_API void RegisterPlaced(ID3D12Resource* resource, ID3D12Heap* heap, uint64_t offset, uint64_t sizeBytes);

    /// @brief ヒープへ置いた資源を使えるようにする。aliasing barrier を出し、同じ領域を使う他の資源を未活性にし、状態を COMMON として扱う。
    /// @param[in,out] commands 発行先のコマンドリスト。
    /// @param[in] resource 活性にする資源。RegisterPlaced 済みであること。
    /// @note 溜めたバリアを先に発行する (aliasing barrier より前の遷移が、切り替え前の資源に対して出るように)。
    /// @note 活性にした直後の中身は未定義。RT / DS は呼び出し側が DiscardResource かクリアで初期化する。
    FBZZ_GRAPHICS_API void ActivateAliased(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource);

    /// @brief 追跡中の状態と保留中のバリアをすべて消す。
    FBZZ_GRAPHICS_API void Clear();

private:
    /// @brief ヒープへ置いた資源の位置と、いま使える状態か。
    struct PlacedInfo {
        ID3D12Heap* heap = nullptr; ///< 置いたヒープ。
        uint64_t begin = 0; ///< 使う範囲の先頭 [byte]。
        uint64_t end = 0; ///< 使う範囲の末尾 (含まない) [byte]。
        bool active = false; ///< 使える状態か。未活性の資源へ遷移バリアを出してはならない。
    };

    std::unordered_map<ID3D12Resource*, D3D12_RESOURCE_STATES> m_states;  ///< リソースごとの現在のリソース状態。
    std::unordered_map<ID3D12Resource*, PlacedInfo> m_placed;  ///< ヒープへ置いた資源の位置と活性。通常の資源は載らない。
    std::vector<D3D12_RESOURCE_BARRIER> m_pendingBarriers;  ///< FlushBarriers でまとめて発行する保留中のバリア。
};

} // namespace fbzz::renderer
