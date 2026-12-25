/// @file    DX12UploadQueue.hpp
/// @brief   DirectX 12 のテクスチャ・バッファの GPU への転送 (専用コピーキューを含む)、転送完了の判定、転送資源の保持。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <d3d12.h>
#include <span>
#include <vector>
#include <wrl/client.h>
#include <Graphics/RHI/Resources/Textures/UploadStatus.hpp>
#include "Commands/DX12UploadArena.hpp"
#include "DX12FrameSync.hpp"

namespace fbzz::renderer {

/// @brief 静的なテクスチャ・バッファを GPU へ送り、完了を判定する。DX12Context の部品の 1 つ。
/// @note 持つもの: 専用コピーキューとそのフェンス、投入済みの転送 (PendingUpload)、コピー後に描画側で行う遷移の待ち、
/// @note       フレームスロットごとの保持資源、バッファ転送の常駐アリーナ。
/// @note 描画キューの提出・フェンス値・記録中のリストは DX12FrameSync を借用して使う (転送の退役は描画フェンスと同じ時間軸で行う)。
/// @note 転送の GPU 実行を待つ処理 (同期転送) はデバイス上でしか意味を持たないため、GPU なしの単体テストは無い。
/// @note 描画スレッド専用。StageTexture2DMips だけは、どのスレッドから呼んでもよい。
class DX12UploadQueue final {
    /// @note 投入済みで GPU がまだ読んでいるかもしれない転送 1 件。
    struct PendingUpload {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator; ///< この提出で使ったコマンド用メモリ。
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list; ///< GPU に提出したコマンド列。
        Microsoft::WRL::ComPtr<ID3D12Resource> upload; ///< GPU が転送元を読み取るステージングバッファ。
        Microsoft::WRL::ComPtr<ID3D12Resource> destination; ///< 転送または読み取り遷移の完了まで保持する転送先。
        uint64_t fenceValue = 0; ///< 選択したキューでこの提出を回収できる最小の値。
        bool onCopyQueue = false; ///< コピーキューに提出した場合に true。
    };

public:
    /// @note 転送する 1 段ぶん。BC7 の 1 行は縦 4 画素ぶんのブロックの並び。
    struct TextureMip {
        const uint8_t* pixels = nullptr; ///< 呼び出し中だけ借用する、この段の先頭画素 (BC7 では先頭ブロック)。
        uint32_t width = 0; ///< この段の横幅 [px]。
        uint32_t height = 0; ///< この段の高さ [px]。
        std::size_t rowPitch = 0; ///< 入力の隣接する行の先頭間隔 [byte]。
    };
    /// @brief 確保・画素のコピー・命令の記録まで終えて、投入だけを残したコピーキュー用の転送。
    /// @note GPU はまだ何も知らないので、投入しないまま、どのスレッドで捨ててもよい。
    class StagedTexture {
        friend class DX12UploadQueue;
        PendingUpload m_upload; ///< 閉じたコマンド列と、転送元・転送先。
    };
    /// @note UploadTexture2DMipsAsync が返す値のうち、コピーキューで転送したことを表す印。
    static constexpr uint64_t kCopyQueueTokenBit = 1ull << 63;

    /// @brief コピーキューとバッファ転送のアリーナを作る。コピーキューを作れなくても true (描画キューへ縮退する)。
    /// @param[in] device 作成に使うデバイス。借用し、Shutdown まで生存していること。
    /// @param[in] frameSync 描画キュー・フェンス・記録中のリストの借用元。Shutdown まで生存していること。
    FBZZ_GRAPHICS_API bool Initialize(ID3D12Device* device, DX12FrameSync& frameSync);
    /// @brief コピーキューの完了を待ち、保持している転送資源・キュー・アリーナを解放する。冪等。
    /// @pre FrameSync の Flush が済んでいること。
    FBZZ_GRAPHICS_API void Shutdown();

    /// @brief フレームの先頭で、スロットの保持資源を手放し、コピー完了した転送先の読み取り遷移をリストへ積む。
    /// @param[in] frameIndex 開始するフレームスロット。
    /// @pre フレーム用リストが Reset 済みであること。
    FBZZ_GRAPHICS_API void BeginFrame(uint32_t frameIndex);
    /// @brief 描画 (またはコピー) フェンスを通過した転送を回収する。
    FBZZ_GRAPHICS_API void CollectCompletedUploads();

    /// @brief 静的なミップ・配列面・深度スライスを GPU に転送し、シェーダーから読める状態で返す。
    /// @param[in] description 転送先のサイズ・形式・ミップ数。
    /// @param[in] sources D3D12 のサブリソース順に並ぶ CPU 側のデータ。
    /// @param[out] texture 所有権を渡す転送先。失敗時は空。
    FBZZ_GRAPHICS_API bool UploadTextureSubresources(const D3D12_RESOURCE_DESC& description,
        std::span<const D3D12_SUBRESOURCE_DATA> sources, Microsoft::WRL::ComPtr<ID3D12Resource>& texture);
    /// @brief 0 段目から並べたミップの列を 2D テクスチャとして同期転送する。
    /// @param[in] mips 0 段目から順。全段が format の画素を持つ。
    /// @param[in] format RGBA8 (R8G8B8A8_UNORM) か BC7 (BC7_UNORM)。BC7 は 0 段目の幅と高さが 4 の倍数であること。
    /// @param[out] texture 所有権を渡す転送先。失敗時は空。
    FBZZ_GRAPHICS_API bool UploadTexture2DMips(std::span<const TextureMip> mips, DXGI_FORMAT format,
                                               Microsoft::WRL::ComPtr<ID3D12Resource>& texture);
    FBZZ_GRAPHICS_API bool UploadTexture2D(const uint8_t* rgba, uint32_t width, uint32_t height,
                         Microsoft::WRL::ComPtr<ID3D12Resource>& texture);
    /// @brief UploadTexture2DMips の待たない版。転送を投入して戻る。
    /// @param[out] outFenceValue 転送完了で通過するフェンス値。0 なら投入時に完了済み。
    /// @note upload バッファとアロケーターはフェンス通過まで内部で保持し、CollectCompletedUploads で返す。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management Fence-Based Resource Management
    FBZZ_GRAPHICS_API bool UploadTexture2DMipsAsync(std::span<const TextureMip> mips, DXGI_FORMAT format,
                                  Microsoft::WRL::ComPtr<ID3D12Resource>& texture,
                                  uint64_t& outFenceValue);
    /// @brief UploadTexture2DMipsAsync のうち、時間のかかる確保と画素のコピーを先に済ませる。コピーキューの転送だけに使える。
    /// @param[in] mips 0 段目から順。戻った時点で手放してよい。
    /// @param[out] staged SubmitStagedTexture へ渡す転送。
    /// @return 準備できたら true。
    /// @note 使うのは、どのスレッドから呼んでもよいデバイスの生成だけ。描画スレッドが転送を投入している間に呼んでよい。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nn-d3d12-id3d12device ID3D12Device はスレッドセーフ
    [[nodiscard]] FBZZ_GRAPHICS_API bool StageTexture2DMips(std::span<const TextureMip> mips, DXGI_FORMAT format,
                                                            StagedTexture& staged) const;
    /// @brief 準備を終えた転送をコピーキューへ投入する。待たずに戻る。
    /// @param[in,out] staged StageTexture2DMips の結果。中身を引き取る。
    /// @param[out] texture 所有権を渡す転送先。失敗時は空。
    /// @param[out] outFenceValue UploadTexture2DMipsAsync と同じ、転送完了の判定に使う値。
    [[nodiscard]] FBZZ_GRAPHICS_API bool SubmitStagedTexture(StagedTexture& staged, Microsoft::WRL::ComPtr<ID3D12Resource>& texture,
                                                             uint64_t& outFenceValue);
    /// @brief デバイス削除を失敗として返す。フレームの途中は読み取り遷移が記録済みになるまで保留する。
    [[nodiscard]] FBZZ_GRAPHICS_API UploadStatus GetUploadStatus(uint64_t token) const;

    /// @brief 静的テクスチャの同期・非同期転送に専用コピーキューを使うか。無効ならこれまでどおり描画キューで転送する。
    void SetUseCopyQueue(bool enabled) { m_useCopyQueue = enabled; }
    [[nodiscard]] bool UsesCopyQueue() const { return m_copyQueue && m_useCopyQueue; }

    FBZZ_GRAPHICS_API bool CreateDefaultBuffer(const void* data, size_t sizeBytes,
                             Microsoft::WRL::ComPtr<ID3D12Resource>& buffer);
    /// @brief 頂点・索引の初期値を DEFAULT へ転送する。CPU は完了を待たず、後続の描画から読める。
    /// @param[in] data 呼び出し中だけ借用する初期データ。
    /// @param[in] sizeBytes 初期データの大きさ [byte]。
    /// @param[out] buffer 成功時に渡す読み取り用の実体。失敗時は変更しない。
    /// @return 非同期コンピュートの記録中、または確保・提出に失敗した場合は false。
    [[nodiscard]] bool CreateDefaultMeshBuffer(const void* data, size_t sizeBytes,
        Microsoft::WRL::ComPtr<ID3D12Resource>& buffer);
    FBZZ_GRAPHICS_API bool StageBufferCopy(ID3D12Resource* destination, const void* data, size_t sizeBytes, size_t destinationOffset = 0);
    /// @brief 別リストに記録した矩形転送を描画キューへ投入する。
    /// @param[in] allocator 閉じたリストの記録メモリ。転送完了まで保持する。
    /// @param[in] list 閉じた DIRECT リスト。後続描画より先に転送を実行する。
    /// @param[in] upload 転送元のアップロードバッファ。
    /// @param[in] destination 転送先のテクスチャ。
    /// @return 転送を投入できた場合に true。フレーム外では退役用フェンスを投入した時点で戻る。
    /// @note フレーム内で別リストを使う場合は、既に提出済みの転送を同期フェンスで待つ。
    [[nodiscard]] bool SubmitTextureRegionUpload(Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator,
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list, Microsoft::WRL::ComPtr<ID3D12Resource> upload,
        Microsoft::WRL::ComPtr<ID3D12Resource> destination);

private:
    /// @brief コピー完了後に描画側で読み取り状態へ移すテクスチャ。
    struct PostCopyBarrier {
        Microsoft::WRL::ComPtr<ID3D12Resource> resource; ///< 遷移を記録するフレームへ所有権を渡す転送先。
        uint64_t copyFenceValue = 0; ///< 描画側で遷移を記録できるコピー完了値。
    };

    /// @brief 投入済みの DIRECT 転送を描画フェンスで退役させる。
    /// @param[in] upload GPU が参照する転送資源の所有権。Signal が失敗しても保持する。
    /// @return 退役用フェンス値。Signal 失敗時は 0。
    [[nodiscard]] uint64_t RetainDirectUpload(PendingUpload upload);
    /// @brief DEFAULT バッファを作り、初期値があれば独立した DIRECT リストで転送する。
    /// @param[in] data 初期値。nullptr なら確保だけ行う。
    /// @param[in] sizeBytes バッファの大きさ [byte]。
    /// @param[in] flags 転送先に許可する用途。
    /// @param[out] transfer 転送先と提出に使った資源。成功時は呼び出し側が完了まで保持する。
    [[nodiscard]] bool SubmitInitialBuffer(const void* data, size_t sizeBytes, D3D12_RESOURCE_FLAGS flags,
        PendingUpload& transfer);
    /// @brief 転送先と転送元を確保し、画素を写し、コピーの命令を記録して閉じる。キューへは投入しない。
    /// @param[in] onCopyQueue true ならコピーキュー用に記録する (遷移は記録しない)。コピーキューが無ければ失敗する。
    /// @note デバイスの生成だけを使い、メンバーを書き換えないので、どのスレッドから呼んでもよい。
    bool RecordTextureUpload(const D3D12_RESOURCE_DESC& textureDesc,
        std::span<const D3D12_SUBRESOURCE_DATA> sources, PendingUpload& outUpload, bool onCopyQueue) const;
    /// @brief 記録を終えた転送をコピーキューへ投入し、完了の目印を積む。
    /// @param[in,out] upload 投入する転送。目印の値を書く。目印を積めなければ、中身を退役待ちへ移す。
    /// @return 投入と目印の両方ができたら true。
    bool ExecuteOnCopyQueue(PendingUpload& upload);
    /// @brief コピーキューへ投入した転送を完了まで保持し、完了後に読み取り状態へ移す予約をする。
    /// @return 完了の判定に使う値。
    uint64_t RetainCopyUpload(PendingUpload upload);
    /// @brief 専用コピーキューを優先し、投入前に利用できなかった場合のみ描画キューで転送する。
    bool SubmitPreferredTextureUpload(const D3D12_RESOURCE_DESC& textureDesc,
        std::span<const D3D12_SUBRESOURCE_DATA> sources, Microsoft::WRL::ComPtr<ID3D12Resource>& texture,
        PendingUpload& upload);
    /// @brief 同期登録用。コピーを GPU 上で待ち、読み取り状態への遷移を描画キューへ提出する。
    bool SubmitTextureReadBarrier(const PendingUpload& copy, PendingUpload& transition);
    void FlushCopyQueue();
    /// @brief フレーム用コマンドリストの頭で、コピーを終えた転送先を PIXEL_SHADER_RESOURCE へ遷移させる。
    void RecordPostCopyBarriers();

    ID3D12Device* m_device = nullptr; ///< 借用したデバイス。所有は DX12Context。
    DX12FrameSync* m_frameSync = nullptr; ///< 描画キュー・フェンス・記録中のリストの借用元。所有は DX12Context。
    DX12UploadArena m_bufferCopyArena; ///< フレーム内のバッファ転送が使う常駐のアップロード領域。
    std::array<std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>>, DX12FrameSync::FRAME_COUNT> m_frameResources; ///< 転送または遷移を記録したフレームの描画完了まで保持する資源。
    std::vector<PendingUpload> m_pendingUploads; ///< 投入済みで GPU がまだ読むかもしれない転送。
    /// @note 静的テクスチャ転送用のコピーキュー。作れない機械では null で、描画キューへ倒す。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/user-mode-heap-synchronization «Asynchronous compute and graphics example» (キュー間の同期)
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> m_copyQueue; ///< 転送 (COPY) キュー。作れなければ null。
    Microsoft::WRL::ComPtr<ID3D12Fence> m_copyFence; ///< コピーキューの完了フェンス。
    uint64_t m_nextCopyFenceValue = 1; ///< 次に Signal するコピーフェンス値。
    bool m_useCopyQueue = true; ///< 専用コピーキューを使う設定。
    std::vector<PostCopyBarrier> m_pendingPostCopyBarriers; ///< コピー完了後に描画側で遷移を記録する転送先。コピーの Signal 順。
};

} // namespace fbzz::renderer
