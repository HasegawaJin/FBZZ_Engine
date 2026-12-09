/// @file    DX12ConstantBuffer.cpp
/// @brief   Update ごとに Upload Arena の新しい CBV スライスへコピーする。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12ConstantBuffer.hpp"

#include "../Commands/DX12UploadArena.hpp"
#include <Core/Logger/Logger.hpp>
#include <cstring>

namespace fbzz::renderer {

// 定数バッファ (シェーダーへ渡す小さな設定値の塊) の CPU 側の入れ物を作る。
// GPU 側のメモリは持たず、描画のたびに Upload Arena (毎フレーム使い回す転送用メモリ) へ書き出す方式なので、ここでは大きさとアリーナの参照だけを決める。
bool DX12ConstantBuffer::Init(DX12UploadArena* arena, size_t sizeBytes)
{
    if (!arena || sizeBytes == 0) {
        return false;
    }
    m_arena = arena;
    // 256 バイトの倍数へ切り上げる。D3D12 の定数バッファは 256 バイト単位でしか確保・参照できない決まりのため。
    m_size = (sizeBytes + 255) & ~size_t(255);
    // CPU 側の控え (shadow) を確保する。GPU のメモリはフレームごとに入れ替わるので、最新の内容をここへ保持しておく。
    m_cpuData.resize(m_size, 0);
    return true;
}

// 新しい値を CPU 側の控えへ書き込むだけで、GPU への転送はまだ行わない。
// 実際の転送は、描画コマンドを提出する直前の PrepareForSubmit で行う。同じフレーム内で何度 Update しても転送は 1 回で済む。
void DX12ConstantBuffer::Update(const void* data, size_t sizeBytes)
{
    if (!data || sizeBytes > m_size) {
        FBZZ_LOG_ERROR("DX12ConstantBuffer: invalid update size (%zu / %zu)", sizeBytes, m_size);
        return;
    }
    std::memcpy(m_cpuData.data(), data, sizeBytes);
    // 256 バイト境界へ切り上げた余白だけをゼロで埋める。直後に sizeBytes 分を上書きする
    // ので、ゼロにする意味があるのは末尾の余白だけ。全域をゼロにすると、
    // ShadowConstants (464B→512B) のように実体が大きい CB ほど無駄な書き込みが増える。
    if (sizeBytes < m_size) {
        std::memset(m_cpuData.data() + sizeBytes, 0, m_size - sizeBytes);
    }
    // 次の PrepareForSubmit で新しいスライスへ転送が要ることを覚えておく。
    m_hasData = true;
    m_dirty = true;
}

// 描画コマンドの提出直前に呼ばれ、このフレームで使う定数バッファの GPU アドレスを返す。
// 内容が変わっていれば Upload Arena の新しい領域 (スライス) へ控えをコピーし、変わっていなければ前回のアドレスを使い回す。確保できなければ 0 を返す。
D3D12_GPU_VIRTUAL_ADDRESS DX12ConstantBuffer::PrepareForSubmit()
{
    if (!m_arena || !m_hasData) {
        return 0;
    }

    // 内容が変わっておらず、かつ同じフレーム (= アリーナが巻き戻っていない) なら、
    // 前回配られたスライスがそのまま生きている。確保も転送もせずアドレスだけ返す。
    const uint64_t epoch = m_arena->GetEpoch();
    if (!m_dirty && m_cachedGpuAddress != 0 && m_cachedArenaEpoch == epoch) {
        return m_cachedGpuAddress;
    }

    // アリーナから 256 バイト境界 (D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT) の領域を借りる。allocation.cpu は CPU から書くアドレス、allocation.gpu は GPU が読むアドレス。
    const auto allocation = m_arena->Allocate(
        m_size, D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (!allocation) {
        return 0;
    }
    // UploadArena はフレーム開始時に再利用されるため、過去フレームの GPU アドレスを
    // 保持できない。Submit 直前に CPU shadow から転送して記録済み Draw の値を安定させる。
    std::memcpy(allocation.cpu, m_cpuData.data(), m_size);

    m_cachedGpuAddress = allocation.gpu;
    m_cachedArenaEpoch = epoch;
    m_dirty = false;
    return allocation.gpu;
}

} // namespace fbzz::renderer
