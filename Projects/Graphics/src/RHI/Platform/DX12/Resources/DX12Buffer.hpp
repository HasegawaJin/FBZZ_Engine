/// @file    DX12Buffer.hpp
/// @brief   CPU 更新可能な DirectX 12 頂点・インデックスバッファ。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <d3d12.h>
#include <wrl/client.h>
#include <vector>
#include <memory>

namespace fbzz::renderer {

class DX12Context;
class DX12UploadArena;

class DX12StateTracker;
namespace prepared_skinning_detail { struct BufferWriteVersion; }

class DX12Buffer final : public IBuffer {
public:
    enum class Kind { Vertex, Index };
    FBZZ_GRAPHICS_API ~DX12Buffer() override;
    FBZZ_GRAPHICS_API bool Init(DX12Context* context, const void* data, size_t sizeBytes, uint32_t stride, Kind kind);

    /// @note CS が書き込み、IA が頂点として読むバッファを確保する (コンピュートスキニングの出力先)。
    /// @note DEFAULT ヒープ+ALLOW_UNORDERED_ACCESS で作り、UAV は Context の CPU staging ページで保持する。
    /// @note DX12 は状態遷移が明示的なため、書くとき UNORDERED_ACCESS、読むとき
    /// @note       VERTEX_AND_CONSTANT_BUFFER へ遷移させる必要がある。遷移は DX12Renderer の
    /// @note       Dispatch/Submit が StateTracker 経由で行う。
    FBZZ_GRAPHICS_API bool InitGpuWritableVertex(DX12Context* context, DX12StateTracker* tracker,
                               size_t sizeBytes, uint32_t stride);

    FBZZ_GRAPHICS_API void Update(const void* data, size_t sizeBytes) override;
    size_t GetSize() const override { return m_size; }
    uint32_t GetStride() const override { return m_stride; }
    Kind GetKind() const { return m_kind; }
    size_t GetDataSize() const { return IsGpuWritable() ? m_size : m_dataSize; }
    /// @note CPU-updated indices are checked against the same snapshot consumed by GetIndexView.
    FBZZ_GRAPHICS_API bool ValidateIndexRange(uint32_t firstIndex, uint32_t indexCount, uint32_t vertexCount) const;
    FBZZ_GRAPHICS_API D3D12_VERTEX_BUFFER_VIEW GetVertexView(DX12UploadArena& arena);
    FBZZ_GRAPHICS_API D3D12_INDEX_BUFFER_VIEW GetIndexView(DX12UploadArena& arena);

    /// @brief 初期データを格納した実体、または GPU 書き込み用の実体を返す。CPU 更新後の内容は描画ビューから読む。
    ID3D12Resource*             GetResource() const { return m_resource.Get(); }
    bool                        IsGpuWritable() const { return m_uavCpuIndex != INVALID_BINDLESS_INDEX; }
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetUav() const;

    /// @brief UAV 側の永続 bindless 添字。GPU 書き込み不可のバッファは INVALID を返す。
    /// @see  Docs/design/bindless.md
    FBZZ_GRAPHICS_API uint32_t GetBindlessUavIndex() const override;
    /// @note CPU 更新後だけ immutable 読取り snapshot を作り、旧実体と descriptor はフェンス経由で退役する。
    FBZZ_GRAPHICS_API uint32_t GetBindlessSrvIndex() const override;
    FBZZ_GRAPHICS_API uint64_t GetContentVersion() const override;
    FBZZ_GRAPHICS_API void NotifyGpuWrite() override;
    /// @note 未公開の出力だけに使い、wrapper 退役後も native ticket が内容版を所有する。
    FBZZ_GRAPHICS_API std::shared_ptr<prepared_skinning_detail::BufferWriteVersion> RetainPreparedWriteVersion();
    /// @pre GetBindlessSrvIndex が成功した直後に使う。
    ID3D12Resource* GetSrvResource() const { return m_srvResource.Get(); }
    FBZZ_GRAPHICS_API bool CopyData(size_t offset, size_t sizeBytes, void* output) const override;

private:
    FBZZ_GRAPHICS_API D3D12_GPU_VIRTUAL_ADDRESS PrepareForSubmit(DX12UploadArena& arena);
    FBZZ_GRAPHICS_API bool CreateRawReadSnapshot(size_t readableBytes, Microsoft::WRL::ComPtr<ID3D12Resource>& readable) const;
    std::vector<uint8_t> m_cpuData;  ///< GPU_UPLOAD・DEFAULT に置いた初期値の読み取り用コピー、または CPU 更新後の最新内容。
    size_t m_dataSize = 0;  ///< m_cpuData の有効なバイト数。
    uint64_t m_cachedEpoch = 0;  ///< m_cachedAddress を配ったアップロードアリーナの世代。
    D3D12_GPU_VIRTUAL_ADDRESS m_cachedAddress = 0;  ///< 前回配られた GPU アドレス。同じ世代なら使い回す。
    bool m_dirty = false;  ///< GPU へ未転送の変更があるか。
    bool m_cpuUpdated = false; ///< 初回の CPU 更新以降は初期データの実体と異なる領域へ描画用データを転送する。
    Microsoft::WRL::ComPtr<ID3D12Resource> m_resource;  ///< GPU 側のバッファ資源。
    uint32_t m_uavCpuIndex = INVALID_BINDLESS_INDEX;  ///< UAV の CPU 側記述子の番号。UAV が無ければ無効値。
    /// @note 下の 4 つの mutable は、添字と読み取り用スナップショットを初回参照まで確保しない遅延初期化のキャッシュ。
    /// @note       const の GetBindless*Index が返す添字は、内容バージョン (m_contentVersion) が同じ間は変わらない。
    /// @note       作り直すのは Update が内容バージョンを進めた後の最初の参照だけで、呼び出し側から見える内容は変わらない。
    /// @note       描画スレッド専用 (スロットの確保元 DX12DescriptorHeaps がスレッド安全でないため)。
    mutable uint32_t m_bindlessUavIndex = INVALID_BINDLESS_INDEX; ///< 永続 bindless 枠 (UAV)。初回参照で確保する。
    mutable uint32_t m_bindlessSrvIndex = INVALID_BINDLESS_INDEX;  ///< 永続 bindless 枠 (SRV)。初回参照と内容更新後の最初の参照で確保し直す。
    mutable uint64_t m_srvContentVersion = 0;  ///< m_srvResource を作った時点の内容バージョン。m_contentVersion と違えば作り直す。
    mutable Microsoft::WRL::ComPtr<ID3D12Resource> m_srvResource;  ///< SRV から読む資源。内容が変わったときに作り直し、旧資源はフェンス経由で退役する。
    uint64_t m_contentVersion = 0;  ///< 内容を更新するたびに増えるバージョン。
    std::shared_ptr<prepared_skinning_detail::BufferWriteVersion> m_preparedWriteVersion;  ///< PreparedSkinning が書いた内容のバージョン共有状態。
    DX12StateTracker* m_tracker = nullptr;  ///< 所有しないリソース状態トラッカー。
    uint8_t* m_mapped = nullptr;  ///< CPU から直接書けるときのマップ済みアドレス。
    size_t m_size = 0;  ///< バッファのサイズ [byte]。
    uint32_t m_stride = 0;  ///< 要素のストライド [byte]。
    Kind m_kind = Kind::Vertex;  ///< バッファの用途 (頂点・インデックスなど)。
    DX12Context* m_context = nullptr;  ///< 所有しない DX12 コンテキスト。
};

} // namespace fbzz::renderer
