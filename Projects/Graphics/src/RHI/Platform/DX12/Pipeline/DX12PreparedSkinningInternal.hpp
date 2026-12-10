/// @file    DX12PreparedSkinningInternal.hpp
/// @brief   事前スキニングの作業枠 (スロット)・プール・作業の生成を、プール管理と記録の 2 つの翻訳単位が共有するための src 内部の定義。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "DX12PreparedSkinning.hpp"
#include <Graphics/RHI/Resources/BindlessIndices.hpp>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace fbzz::renderer {

namespace dx12_skinning_detail {

/// 事前スキニングは、スキニング (骨の動きに合わせてメッシュの頂点を変形する処理) をコンピュートシェーダー (GPU 上の汎用計算) で先に済ませ、結果を頂点バッファとして描画へ渡す。
/// MAX_SLOTS は同時に貸し出せる作業枠 (スロット) の数。MAX_BYTES はプール全体、MAX_TICKET_BYTES は 1 回の依頼で使えるメモリの上限で、GPU メモリを使いすぎないための歯止め。
constexpr size_t MAX_SLOTS = 16;
constexpr size_t MAX_BYTES = 256u * 1024u * 1024u;
constexpr size_t MAX_TICKET_BYTES = 32u * 1024u * 1024u;

/// @note 分割 list の途中 fence ではなく、physical frame の最後の提出だけが値を確定する。
/// 1 フレーム分の「GPU が終わった目印」。フレームの最後の提出で確定した fence 値 (GPU の進行番号) を入れておき、この値まで GPU が進めばスロットを再利用してよい。
struct FrameRetirement {
    std::atomic<uint64_t> actualFence{0};  ///< physical frame の最後の提出で確定した fence 値。
};

/// スキニング結果を書き込む出力バッファ 1 つぶんの情報。スロットが借りて持ち続け、次の依頼で大きさが足りれば使い回す。
struct OutputLease {
    ResourceHandle<BufferTag> handle;  ///< 出力バッファのハンドル。
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;  ///< 出力バッファの D3D12 資源。
    std::shared_ptr<prepared_skinning_detail::BufferWriteVersion> version;  ///< 書き込みバージョンの共有状態。
    std::shared_ptr<prepared_skinning_detail::ResourceOwner> owner;  ///< 資源の所有者。寿命を保つために共有する。
    uint32_t bytes = 0, srv = INVALID_BINDLESS_INDEX;  ///< 出力のバイト数と SRV の bindless 番号。
};

/// @note Native 入力の完全一致世代だけを所有する。出力や GPU 成功状態は保持しない。
/// 変形前の頂点データ (CPU 側の複製)。元のバッファが変わっていなければ、同じ複製を使い回してコピーの手間を省く。
struct SourceSnapshot {
    ResourceHandle<BufferTag> source;  ///< 元頂点バッファのハンドル。
    uint64_t resourceInstance = 0, contentVersion = 0;  ///< 資源インスタンスと内容バージョン。
    ResourceEpoch resourceEpoch;  ///< 複製時点の資源世代。
    uint32_t vertexCount = 0, largestBone = 0;  ///< 頂点数と最大のボーン番号。
    std::vector<uint8_t> bytes;  ///< 複製した元頂点のバイト列。
};

/// 作業枠 1 つぶん。コマンドアロケーター・コマンドリスト・フェンス・アップロードバッファなど、1 回のスキニングに要る D3D12 のオブジェクトをまとめて持つ。
struct PreparedSlot {
    std::atomic<bool> leased{false};  ///< スロットを呼び出し側へ貸し出し中か。
    std::atomic<uint32_t> submitted{0};  ///< 提出済みの回数。
    uint64_t fenceValue = 0, nextFenceValue = 1;  ///< 待つ対象の fence 値と、次に使う fence 値。
    std::shared_ptr<prepared_skinning_detail::ResourceOwner> owner;  ///< 資源の所有者。実行が終わるまで資源の寿命を保つ。
    std::shared_ptr<FrameRetirement> frameRetirement;  ///< フレーム終了時の fence 値を共有する印。
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;  ///< コマンドアロケーター。
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;  ///< スキニングを記録するコマンドリスト。
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;  ///< 完了を待つフェンス。
    Microsoft::WRL::ComPtr<ID3D12Resource> upload;  ///< ボーンパレットなどのアップロード資源。
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> descriptors;  ///< スキニング用のディスクリプタヒープ。
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;  ///< スキニングのコンピュート PSO。
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root;  ///< スキニングのルートシグネチャ。
    size_t uploadCapacity = 0;  ///< upload の容量 [byte]。
    std::array<SourceSnapshot, 4> sourceSnapshots;  ///< 元頂点の複製を保持する枠。
    size_t nextSourceSnapshot = 0;  ///< 次に使う sourceSnapshots の位置。
    uint32_t descriptorCapacity = 0;  ///< descriptors の容量 (ディスクリプタ数)。
    std::vector<OutputLease> outputs;  ///< このスロットが書き込む出力バッファ。
    std::vector<PreparedSkinningWrite> writes;  ///< このスロットの書き込み結果の記録。
};

} // namespace dx12_skinning_detail

/// @note Slot は ticket と描画 fence の両方が退役した後だけ再利用する。Prepare と停止は描画 executor 上で直列。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/CPUEfficiency.html Command lists do not retain resource references.
/// スロットの集まり。スキニングの依頼ごとに空いているスロットを 1 つ貸し出す。
/// スロットは、依頼の結果を使い終え (ticket)、かつ GPU の描画も終わったあとでないと再利用しない。
class DX12PreparedSkinningPool final {
public:
    /// @brief デバイスやキュー、フェンスなど、描画側の持ち物を借りてくる。フレームの目印は先に作っておく。
    /// @param[in] context 描画側の持ち物 (D3D12 デバイス・フレーム同期・ディスクリプター) を持つコンテキスト。
    explicit DX12PreparedSkinningPool(DX12Context& context);
    std::atomic<bool> alive{true};  ///< プールが稼働中か。停止後は新しい作業を受け付けない。
    Microsoft::WRL::ComPtr<ID3D12Device> device;  ///< D3D12 デバイス。
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;  ///< 直接キュー。
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> computeQueue;  ///< コンピュートキュー。
    Microsoft::WRL::ComPtr<ID3D12Fence> frameFence;  ///< フレーム終了を知らせるフェンス。
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;  ///< ディスクリプタヒープ。
    std::array<dx12_skinning_detail::PreparedSlot, dx12_skinning_detail::MAX_SLOTS> slots;  ///< 貸し出し用のスロット。
    std::array<std::shared_ptr<dx12_skinning_detail::FrameRetirement>, dx12_skinning_detail::MAX_SLOTS + 1> frameMarkers;  ///< フレームの終了印。スロットごとに 1 つ多く持つ。
    std::atomic<std::shared_ptr<dx12_skinning_detail::FrameRetirement>> currentFrame;  ///< 現在のフレームの終了印。
    std::atomic<bool> frameOpen{false};  ///< フレームが開いているか。
};

namespace dx12_skinning_detail {

/// @brief スロットの貸し出しを管理する作業 (NativeWork) を作る。作業が不要になると、スロットは貸し出し中でなくなる。
/// @param[in] pool 所属するプール。
/// @param[in] index プール内のスロット番号。
/// @return 作った作業。Submit で GPU へ送る。
std::unique_ptr<prepared_skinning_detail::NativeWork> CreatePreparedWork(
    std::shared_ptr<DX12PreparedSkinningPool> pool, size_t index);

} // namespace dx12_skinning_detail

} // namespace fbzz::renderer
