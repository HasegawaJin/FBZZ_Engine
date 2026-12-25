/// @file    IBufferFactory.hpp
/// @brief   頂点・インデックス・定数・構造化バッファの生成を表すインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer を資源の種類ごとに分けた 1 つ。生成の入口 (CreateNative*) は BufferStore だけが呼べるよう非公開にしてある。
#pragma once
#include "Graphics/RHI/Resources/Buffers/IBuffer.hpp"
#include "Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp"
#include "Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>

namespace fbzz::renderer {

class IBufferFactory {
public:
    virtual ~IBufferFactory() = default;

private:
    /// @note 生成の入口は、実体を作って登録簿へ載せる BufferStore だけが呼べる。ResourceManager 自体は呼ばない。
    friend class BufferStore;
    friend class ThreadedRendererResources;
    friend struct RendererInterfaceProbe; ///< 表の各行がこのインターフェースの宣言であることを確かめるテスト用。

    virtual std::unique_ptr<IBuffer> CreateNativeVertexBuffer(const void* data, size_t sizeBytes, uint32_t stride) = 0;
    /// @note CS が書き込み、IA が頂点として読むバッファ。コンピュートスキニングの出力先。
    /// @note スキニング結果を 1 度だけ計算してシャドウ・GBuffer・Forward で共有するため、同じ
    /// @note       バッファに UAV 書き込みと頂点入力の両方を許す。未対応バックエンドは nullptr を
    /// @note       返してよい (呼び出し側は VS スキニングへフォールバックする)。
    virtual std::unique_ptr<IBuffer> CreateNativeGpuWritableVertexBuffer(size_t, uint32_t) { return nullptr; }
    virtual std::unique_ptr<IBuffer> CreateNativeIndexBuffer(const void* data, uint32_t count) = 0;
    /// @note 描画スレッドが止まっている間に、記録側のスレッドからも呼ばれる。コマンドリストと、積まれた命令の結果に頼らずに作ること。
    virtual std::unique_ptr<IConstantBuffer> CreateNativeConstantBuffer(size_t sizeBytes) = 0;
    /// @brief CPU が書き換える、シェーダーからは読み取り専用の配列を作る。
    /// @note 呼ばれるスレッドと守ることは、CreateNativeConstantBuffer と同じ。
    virtual std::unique_ptr<IStructuredBuffer> CreateNativeStructuredBuffer(const void* data, uint32_t elementCount, uint32_t stride) = 0;
    /// @note 初期データだけを持つ GPU ローカル SRV。専用経路がないバックエンドは通常の SRV へ縮退する。
    virtual std::unique_ptr<IStructuredBuffer> CreateNativeGpuLocalStructuredBuffer(
        const void* data, uint32_t elementCount, uint32_t stride)
    {
        return CreateNativeStructuredBuffer(data, elementCount, stride);
    }
    virtual std::unique_ptr<IStructuredBuffer> CreateNativeRWStructuredBuffer(const void* data, uint32_t elementCount, uint32_t stride) = 0;
};

} // namespace fbzz::renderer
