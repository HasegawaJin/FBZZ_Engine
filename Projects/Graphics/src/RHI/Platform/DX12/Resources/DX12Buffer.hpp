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
#include <string>
#include <string_view>

namespace fbzz::renderer {

class DX12Context;
class DX12UploadArena;

class DX12StateTracker;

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

    /// @brief 今ある実体 (初期データを格納したもの、または GPU 書き込み用) を返す。CPU 更新後の内容は描画ビューから読む。
    /// @return 中身なしで予約したバッファは、EnsureResource で作るまで nullptr。
    ID3D12Resource*             GetResource() const { return m_resource.Get(); }
    /// @brief 実体が無ければ UPLOAD に作って返す。書き込む前のバッファを GPU へ見せるときと、番地だけが要るときに使う。
    /// @return 作れなければ nullptr。
    /// @note 描画スレッドか、描画スレッドが止まっている間だけ呼ぶ。
    FBZZ_GRAPHICS_API ID3D12Resource* EnsureResource();
    bool                        IsGpuWritable() const { return m_uavCpuIndex != INVALID_BINDLESS_INDEX; }
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetUav() const;

    /// @brief UAV 側の永続 bindless 添字。GPU 書き込み不可のバッファは INVALID を返す。
    /// @see  Docs/design/bindless.md
    FBZZ_GRAPHICS_API uint32_t GetBindlessUavIndex() const override;
    /// @note CPU 更新後だけ immutable 読取り snapshot を作り、旧実体と descriptor はフェンス経由で退役する。
    FBZZ_GRAPHICS_API uint32_t GetBindlessSrvIndex() const override;
    FBZZ_GRAPHICS_API uint64_t GetContentVersion() const override;
    FBZZ_GRAPHICS_API void NotifyGpuWrite() override;
    /// @pre GetBindlessSrvIndex が成功した直後に使う。
    ID3D12Resource* GetSrvResource() const { return m_srvResource.Get(); }
    FBZZ_GRAPHICS_API bool CopyData(size_t offset, size_t sizeBytes, void* output) const override;
    FBZZ_GRAPHICS_API void ReleaseCpuCopy() override;
    FBZZ_GRAPHICS_API void ShareCpuCopy(std::shared_ptr<const void> content) override;
    /// @note 実体を後から作るバッファもあるので、名前を控えて、作った時に付ける。
    FBZZ_GRAPHICS_API void SetDebugName(std::string_view name) override;
    /// @brief 自分で持っているコピーの大きさ [byte]。手放した後・作った側と共有している間・もともと残さない小さいバッファ・書き込む前の予約では 0。
    size_t GetCpuCopyBytes() const { return m_cpuData.size(); }

private:
    /// @brief CPU から読み返せる今の内容の先頭を返す。どこにも残していなければ nullptr。
    const uint8_t* ReadableContent() const;
    /// @brief CPU から直接書けるヒープに m_size バイトの実体を作り、Map したままにする。失敗したら何も変えない。
    bool CreateMapped(D3D12_HEAP_TYPE type);
    FBZZ_GRAPHICS_API D3D12_GPU_VIRTUAL_ADDRESS PrepareForSubmit(DX12UploadArena& arena);
    FBZZ_GRAPHICS_API bool CreateRawReadSnapshot(size_t readableBytes, Microsoft::WRL::ComPtr<ID3D12Resource>& readable) const;
    std::vector<uint8_t> m_cpuData;  ///< GPU_UPLOAD・DEFAULT に置いた初期値の読み取り用コピー、または CPU 更新後の最新内容。空でなければ m_dataSize バイト。
    std::shared_ptr<const void> m_sharedContent;  ///< 作った側が持つ初期値。m_cpuData の代わりに読み返す。CPU から更新したら手放す。
    size_t m_dataSize = 0;  ///< 有効な内容のバイト数。予約した大きさ (m_size) ではなく、書かれた一番後ろまで。
    uint64_t m_cachedEpoch = 0;  ///< m_cachedAddress を配ったアップロードアリーナの世代。
    D3D12_GPU_VIRTUAL_ADDRESS m_cachedAddress = 0;  ///< 前回配られた GPU アドレス。同じ世代なら使い回す。
    bool m_dirty = false;  ///< GPU へ未転送の変更があるか。
    bool m_cpuUpdated = false; ///< 初回の CPU 更新以降は初期データの実体と異なる領域へ描画用データを転送する。
    Microsoft::WRL::ComPtr<ID3D12Resource> m_resource;  ///< GPU 側のバッファ資源。中身なしで予約した間は空。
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
    DX12StateTracker* m_tracker = nullptr;  ///< 所有しないリソース状態トラッカー。
    uint8_t* m_mapped = nullptr;  ///< CPU から直接書けるときのマップ済みアドレス。
    size_t m_size = 0;  ///< バッファのサイズ [byte]。
    uint32_t m_stride = 0;  ///< 要素のストライド [byte]。
    Kind m_kind = Kind::Vertex;  ///< バッファの用途 (頂点・インデックスなど)。
    DX12Context* m_context = nullptr;  ///< 所有しない DX12 コンテキスト。
    std::string m_debugName;  ///< 調査道具に出す名前。後から作る実体と、読み取り用の写しにも付ける。
};

} // namespace fbzz::renderer
