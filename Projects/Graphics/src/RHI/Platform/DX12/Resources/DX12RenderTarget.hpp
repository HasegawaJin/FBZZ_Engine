/// @file    DX12RenderTarget.hpp
/// @brief   MRTカラー、深度、RTV/DSV/SRVを所有するDirectX 12描画先。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <array>
#include <d3d12.h>
#include <wrl/client.h>

namespace fbzz::renderer {

class DX12Context;
class DX12StateTracker;

class DX12RenderTarget final : public IRenderTarget {
public:
    static constexpr uint32_t MAX_COLOR = 8;  ///< 同時に束縛できるカラー面の最大数。
    FBZZ_GRAPHICS_API ~DX12RenderTarget() override;
    FBZZ_GRAPHICS_API bool Init(DX12Context* context, DX12StateTracker* tracker,
              uint32_t width, uint32_t height, const RenderTargetDesc& desc);
    FBZZ_GRAPHICS_API bool InitCubemap(DX12Context* context, DX12StateTracker* tracker,
                     uint32_t size, uint32_t mipCount);
    /// @brief Init のヒープへ置く版。色の面を先頭から順に、続けて深度を、ヒープの offset から並べて置く。作った直後は未活性。
    /// @param[in] heap 置き先のヒープ。
    /// @param[in] offset ヒープ先頭からの位置 [byte]。QueryAllocation の alignment の倍数。
    /// @note 最初に使う前に ActivatePlaced が要る (配置リソースは作った直後と、同じ領域の別の資源に使われたあとは中身が未定義)。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-createplacedresource ID3D12Device::CreatePlacedResource
    FBZZ_GRAPHICS_API bool InitPlaced(DX12Context* context, DX12StateTracker* tracker, uint32_t width, uint32_t height,
                                      const RenderTargetDesc& desc, ID3D12Heap* heap, uint64_t offset);
    /// @brief 描画先をヒープへ置くのに要る大きさと位置の単位を、デバイスへ問い合わせる (InitPlaced と同じ並びで数える)。
    /// @param[out] sizeBytes 色の面と深度を並べた全体の大きさ [byte]。
    /// @param[out] alignment 置く位置の単位 [byte]。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-getresourceallocationinfo ID3D12Device::GetResourceAllocationInfo
    FBZZ_GRAPHICS_API static bool QueryAllocation(const DX12Context* context, uint32_t width, uint32_t height,
                                                  const RenderTargetDesc& desc, uint64_t& sizeBytes, uint64_t& alignment);
    /// @brief 置いた描画先を使えるようにする。色と深度の資源ごとに aliasing barrier を出し、RT / DS の状態へ遷移して DiscardResource する。
    /// @param[in,out] commands 発行先のコマンドリスト (DIRECT)。
    /// @note DiscardResource は DIRECT キューでは RENDER_TARGET / DEPTH_WRITE 状態の資源にしか使えないので、遷移してから呼ぶ。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-discardresource ID3D12GraphicsCommandList::DiscardResource
    FBZZ_GRAPHICS_API void ActivatePlaced(ID3D12GraphicsCommandList* commands);
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }
    uint32_t GetColorCount() const override { return m_colorCount; }
    FBZZ_GRAPHICS_API void* GetNativeSRV(int slot = 0) const override;
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetRtv(uint32_t index) const;
    /// @note 同じ mip のキューブ面は深度を共有する。呼び出し元がキャプチャ面を選ぶたびに深度をクリアする。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_tex2d_dsv DSV mip selection.
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetDsv(uint32_t mip = 0) const;
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetColorSrv(uint32_t index) const;
    FBZZ_GRAPHICS_API D3D12_GPU_DESCRIPTOR_HANDLE GetColorSrvGpu(uint32_t index) const;
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetDepthSrv() const;
    FBZZ_GRAPHICS_API ID3D12Resource* GetColorResource(uint32_t index) const;
    ID3D12Resource* GetDepthResource() const { return m_depth.Get(); }
    bool            HasDepth() const { return m_depth != nullptr; }
    /// @brief 深度が Reversed-Z か。深度を持たない RT では false。
    bool            IsReversedZ() const override { return m_reversedZ; }
    bool HasStencil() const override { return m_withStencil; }
    D3D12_CLEAR_FLAGS GetDepthClearFlags() const { return m_withStencil ? D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL : D3D12_CLEAR_FLAG_DEPTH; }
    DXGI_FORMAT GetDepthSrvFormat() const { return m_withStencil ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : DXGI_FORMAT_R32_FLOAT; }
    DXGI_FORMAT GetColorFormat() const { return m_colorFormat; }
    FBZZ_GRAPHICS_API void TransitionColorForRead(ID3D12GraphicsCommandList* commands, uint32_t index);
    bool IsCubemap() const { return m_isCubemap; }
    uint32_t GetMipCount() const { return m_mipCount; }
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetFaceRtv(uint32_t face, uint32_t mip) const;
    D3D12_CPU_DESCRIPTOR_HANDLE GetCubeSrv() const { return m_srvHeap->GetCPUDescriptorHandleForHeapStart(); }
    ID3D12Resource* GetCubeResource() const { return m_cube.Get(); }

private:
    /// @brief Init と InitPlaced の共通部分。heap が nullptr なら通常の確保。
    bool InitCommon(DX12Context* context, DX12StateTracker* tracker, uint32_t width, uint32_t height,
                    const RenderTargetDesc& desc, ID3D12Heap* heap, uint64_t offset);
    /// @brief 各ディスクリプターヒープの記述子 1 個あたりのバイト数をデバイスへ問い合わせて覚える。
    /// @param[in] device 問い合わせ先のデバイス。
    void QueryDescriptorIncrements(ID3D12Device* device);
    /// @brief キューブマップ用の RTV・SRV・DSV ヒープを作る。
    /// @param[in] device ヒープを作るデバイス。
    /// @return 全て作れたら true。
    bool CreateCubemapHeaps(ID3D12Device* device);
    /// @brief キューブマップのカラー本体・面ごとの RTV・全体の SRV を作る。
    /// @param[in] device 資源を作るデバイス。
    /// @param[in] size 1 面の辺の長さ [px]。
    /// @param[out] desc 作ったカラー本体の記述 (深度の作成で寸法を写す)。
    /// @return 作れたら true。
    bool CreateCubemapColor(ID3D12Device* device, uint32_t size, D3D12_RESOURCE_DESC& desc);
    /// @brief キューブマップの 6 面で共有する深度バッファ・ミップごとの DSV・SRV を作る。
    /// @param[in] device 資源を作るデバイス。
    /// @param[in] colorDesc カラー本体の記述。
    /// @return 作れたら true。
    bool CreateCubemapDepth(ID3D12Device* device, const D3D12_RESOURCE_DESC& colorDesc);
    /// @brief 通常の 2D ターゲットの RTV・DSV・SRV ヒープを作る。
    /// @param[in] device ヒープを作るデバイス。
    /// @param[in] colorCount カラー面の数。
    /// @param[in] withDepth 深度を持つか。
    /// @return 全て作れたら true。
    bool CreateTargetHeaps(ID3D12Device* device, uint32_t colorCount, bool withDepth);
    /// @brief カラー面ごとのテクスチャ・RTV・SRV を作って状態追跡へ登録する。
    /// @param[in] device 資源を作るデバイス。
    /// @param[in] colorDesc カラー面の記述。
    /// @param[in] colorCount カラー面の数。
    /// @return 作れたら true。
    bool CreateColorTargets(ID3D12Device* device, const D3D12_RESOURCE_DESC& colorDesc, uint32_t colorCount);
    /// @brief 深度 (・ステンシル) バッファ・DSV・SRV を作って状態追跡へ登録する。
    /// @param[in] device 資源を作るデバイス。
    /// @param[in] colorDesc 寸法を写すカラー面の記述。
    /// @param[in] desc ターゲットの設定 (Reversed-Z とステンシルの有無)。
    /// @return 作れたら true。
    bool CreateDepthTarget(ID3D12Device* device, const D3D12_RESOURCE_DESC& colorDesc, const RenderTargetDesc& desc);

    /// @brief 色・深度の資源を 1 つ作る。通常は確保、ヒープへ置くときは m_placedHeap の次の位置へ置く。
    /// @param[in] device 資源を作るデバイス。
    /// @param[in] resourceDesc 資源の記述。
    /// @param[in] committedState 通常の確保のときの初期状態 (配置のときは COMMON)。
    /// @param[in] clear 最適化されたクリア値。無ければ nullptr。
    /// @param[out] out 作った資源。作った資源は状態追跡へも登録する (配置は未活性で、通常は committedState で)。
    /// @return 作れたら true。
    bool CreateTargetResource(ID3D12Device* device, const D3D12_RESOURCE_DESC& resourceDesc,
                              D3D12_RESOURCE_STATES committedState, const D3D12_CLEAR_VALUE* clear,
                              Microsoft::WRL::ComPtr<ID3D12Resource>& out);

    DX12StateTracker* m_tracker = nullptr;  ///< 所有しないリソース状態トラッカー。
    ID3D12Heap* m_placedHeap = nullptr;  ///< 配置で作るときの置き先 (Init 中だけ使う。所有しない)。
    Microsoft::WRL::ComPtr<ID3D12Heap> m_heapRef;  ///< 置いたヒープへの参照。置いた資源より先にヒープの実体が消えないよう、解放も同じフェンスまで遅らせる。
    uint64_t m_placedBase = 0;  ///< 配置の先頭の位置 [byte]。
    uint64_t m_placedCursor = 0;  ///< 次の資源を置く先頭からの相対位置 [byte]。
    DX12Context* m_context = nullptr;  ///< 所有しない DX12 コンテキスト。
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, MAX_COLOR> m_colors;  ///< カラー面の資源。
    Microsoft::WRL::ComPtr<ID3D12Resource> m_depth;  ///< 深度面の資源。
    Microsoft::WRL::ComPtr<ID3D12Resource> m_cube;  ///< キューブマップの資源。
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_rtvHeap;  ///< RTV 用ディスクリプタヒープ。
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_dsvHeap;  ///< DSV 用ディスクリプタヒープ。
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_srvHeap;  ///< SRV 用ディスクリプタヒープ。
    uint32_t m_rtvIncrement = 0;  ///< RTV 記述子 1 個あたりのバイト数。
    uint32_t m_dsvIncrement = 0;  ///< DSV 記述子 1 個あたりのバイト数。
    uint32_t m_srvIncrement = 0;  ///< SRV 記述子 1 個あたりのバイト数。
    uint32_t m_width = 0;  ///< 幅 [px]。
    uint32_t m_height = 0;  ///< 高さ [px]。
    uint32_t m_colorCount = 0;  ///< カラー面の数。
    DXGI_FORMAT m_colorFormat = DXGI_FORMAT_UNKNOWN;  ///< カラー面のフォーマット。
    uint32_t m_mipCount = 1;  ///< mip 数。
    bool m_isCubemap = false;  ///< キューブマップか。
    bool m_reversedZ = false;  ///< 反転 Z の深度か。
    bool m_withStencil = false; ///< 深度面に S8 を併設しているか。
};

} // namespace fbzz::renderer
