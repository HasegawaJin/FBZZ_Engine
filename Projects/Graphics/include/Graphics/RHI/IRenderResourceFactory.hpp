/// @file    IRenderResourceFactory.hpp
/// @brief   GPU 資源の生成・読み戻し・資源更新の直列化を表すインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer を 5 つに分けた 1 つ。生成の入口 (CreateNative*) は ResourceManager だけが呼べるよう非公開にしてある。
/// @note リソース生成は ResourceManager に閉じ、上位は ResourceManager 経由で資源を得る。
#pragma once
#include "Graphics/RHI/Resources/Buffers/IBuffer.hpp"
#include "Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp"
#include "Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp"
#include "Graphics/RHI/Resources/Format.hpp"
#include "Graphics/RHI/Resources/ResourceHandle.hpp"
#include "Graphics/RHI/Resources/Textures/IRenderTarget.hpp"
#include "Graphics/RHI/Resources/Textures/ITexture.hpp"
#include "Graphics/RHI/Resources/Textures/SamplerMode.hpp"
#include "Graphics/RHI/Resources/Textures/UploadStatus.hpp"
#include "Graphics/RHI/Shaders/IShader.hpp"
#include "Graphics/RHI/State/IPipelineState.hpp"
#include "Graphics/RHI/State/RenderState.hpp"
#include "Graphics/RHI/Resources/IIblBaker.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::renderer {

class BufferStore;
class PipelineStateStore;
class RenderTargetStore;
class ResourceManager;
class ShaderLibrary;
class TextureStore;

/// @note RenderTarget 内部 SRV のどちらを TextureTag 化するかを表す。
/// @note bool 引数では Color / Depth の意味が呼び出し側から読めず、誤指定に気づきにくいため。
enum class RenderTargetTextureKind : uint8_t {
    Color,
    Depth,
};

/// @brief 空キューブマップの畳み込み (BakeSkyLight) の出力寸法とサンプル数。
struct SkyLightBakeParams {
    uint32_t irradianceSize = 0; ///< 拡散用 irradiance キューブの一辺 [px]。
    uint32_t prefilterSize = 0; ///< 反射用 prefilter キューブの一辺 [px]。
    uint32_t prefilterMips = 0; ///< prefilter の mip 数 (粗さの段数)。
    uint32_t sampleCount = 0; ///< 畳み込み 1 画素あたりのサンプル数。
};

class IRenderResourceFactory {
public:
    virtual ~IRenderResourceFactory() = default;

    /// @note BakeSkyLight — キャプチャ済み空キューブマップ (envCubeRT) を irradiance / prefilter キューブへ
    /// @note 畳み込み、それぞれを ITexture (TextureCube SRV) として返す。空連動 IBL の runtime 畳み込み経路。
    /// @note 畳み込み Compute は面ごとの Texture2DArray UAV を要求するバックエンド固有処理のため、
    /// @note       抽象 IRenderer は入口だけ提供する。返した ITexture は呼び出し側が
    /// @note       TextureStore::Register で所有する。未対応なら false。
    virtual bool BakeSkyLight(ResourceHandle<RenderTargetTag>, ResourceManager&,
                              const SkyLightBakeParams&,
                              std::unique_ptr<ITexture>&,
                              std::unique_ptr<ITexture>&) { return false; }

    /// @note IBL ベイク処理の実装を返す (Editor 専用)。未対応のバックエンドは nullptr を返してよい。
    /// @note IblBaker はバックエンド固有の UAV 操作を必要とするため IRenderer の factory 経由で
    /// @note       提供し、Editor が具象レンダラーへ直接ダウンキャストしなくて済むようにする。
    virtual std::unique_ptr<IIblBaker> CreateIblBaker() { return nullptr; }

    /// @note CaptureRenderTargetToPng — 指定 RenderTarget のカラーを PNG バイト列として CPU へ読み戻す。
    /// @note AI 連携 (MCP viewport.capture) が Scene View を Claude に見せるために使う。GPU 読み戻し・
    /// @note       PNG エンコードはバックエンド固有 (DX12: CommandQueue + DirectXTex) のため入口だけ提供する。
    /// @note 未対応バックエンドは false。outPng は PNG 全体のバイト列、out{Width,Height} は
    /// @note       実 RT サイズ (要求サイズではない)。
    virtual bool CaptureRenderTargetToPng(ResourceHandle<RenderTargetTag>, ResourceManager&,
                                          std::vector<uint8_t>&,
                                          uint32_t&, uint32_t&) { return false; }

    /// @note CaptureRenderTargetToLinearRGBA — 同じ RT を「絵」ではなく「数値」として読み戻す。
    /// @note PNG は 8bit UNORM へクランプされ、白飛びか単に明るいのかがエンコード時点で失われる。
    /// @note       露出・画面占有・動きの量を機械的に判定するには HDR の線形値が要る (vfx.previewMetrics が使う)。
    /// @note outRgba は width*height*4 の行優先 float 列。トーンマップもガンマ変換も行わない。
    virtual bool CaptureRenderTargetToLinearRGBA(ResourceHandle<RenderTargetTag>, ResourceManager&,
                                                 std::vector<float>&,
                                                 uint32_t&, uint32_t&) { return false; }

    /// @note ResourceManager の構造変更と native 資源寿命を直列化する。戻る前に operation が完了する。
    virtual void ExecuteResourceOperation(const std::function<void()>& operation) { operation(); }
    /// @return 更新を所有済み入力へ取り込んだら true。false なら呼び出し元が同期実行する。
    /// @note operation が参照する転送元は operation 自身が所有すること。
    virtual bool RecordResourceUpdate(std::function<void()>) { return false; }

private:
    /// @note 生成の入口は、実体を作って登録簿へ載せる種類ごとの窓口だけが呼べる。ResourceManager 自体は呼ばない。
    friend class TextureStore;
    friend class ShaderLibrary;
    friend class BufferStore;
    friend class RenderTargetStore;
    friend class PipelineStateStore;
    friend class ThreadedRendererResources;
    friend struct RendererInterfaceProbe; ///< 表の各行がこのインターフェースの宣言であることを確かめるテスト用。

    virtual std::unique_ptr<IBuffer> CreateNativeVertexBuffer(const void* data, size_t sizeBytes, uint32_t stride) = 0;
    /// @note CS が書き込み、IA が頂点として読むバッファ。コンピュートスキニングの出力先。
    /// @note スキニング結果を 1 度だけ計算してシャドウ・GBuffer・Forward で共有するため、同じ
    /// @note       バッファに UAV 書き込みと頂点入力の両方を許す。未対応バックエンドは nullptr を
    /// @note       返してよい (呼び出し側は VS スキニングへフォールバックする)。
    virtual std::unique_ptr<IBuffer> CreateNativeGpuWritableVertexBuffer(size_t, uint32_t) { return nullptr; }
    virtual std::unique_ptr<IBuffer> CreateNativeIndexBuffer(const void* data, uint32_t count) = 0;
    virtual std::unique_ptr<IConstantBuffer> CreateNativeConstantBuffer(size_t sizeBytes) = 0;
    virtual std::unique_ptr<IShader> CreateNativeShader(const std::string& path) = 0;
    virtual std::unique_ptr<ITexture> CreateNativeTexture(const std::string& path) = 0;
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromData(const uint8_t* rgba, uint32_t width, uint32_t height) = 0;
    /// @note CPU で焼いたミップ連鎖からテクスチャを作る。未対応バックエンドは nullptr を返してよい。
    /// @note 引数は 0 段目から順に並んだ RGBA8 (各段の行ピッチは width*4 固定)。ドライバの自動生成に
    /// @note       任せないのは、勾配を格納したテクスチャのように «どう縮小すれば正しいか» を呼び出し側
    /// @note       しか知らない場合があるため。
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromDataMips(
        const TextureMipData*, uint32_t) { return nullptr; }
    /// @note CreateNativeTextureFromDataMips の待たない版。転送を投入して戻る。
    /// @param[out] outUploadToken 転送完了の判定に IsUploadComplete へ渡す値。0 は完了済み。
    /// @note mips は戻った時点で手放してよい (転送元は内部の upload メモリへ複製済み)。
    /// @note 既定は同期版へ倒す。非同期転送を持たないバックエンドもそのまま動く。
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromDataMipsAsync(
        const TextureMipData* mips, uint32_t mipCount, uint64_t& outUploadToken)
    {
        outUploadToken = 0;
        return CreateNativeTextureFromDataMips(mips, mipCount);
    }
    /// @note 非同期転送が GPU 上で完了したか。CPU は待たない。
    virtual bool IsUploadComplete(uint64_t) const { return true; }
    /// @brief 同期バックエンドは即時完了。非同期バックエンドはデバイス削除などの失敗も返す。
    virtual UploadStatus GetUploadStatus(uint64_t token) const
    {
        return IsUploadComplete(token) ? UploadStatus::COMPLETE : UploadStatus::PENDING;
    }
    virtual std::unique_ptr<ITexture> CreateNativeTexture3DFromData(
        const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t depth) = 0;
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromRenderTarget(
        IRenderTarget& rt,
        uint32_t index,
        RenderTargetTextureKind kind) = 0;
    virtual std::unique_ptr<IPipelineState> CreateNativePipelineState(const PipelineStateDesc& desc) = 0;
    virtual std::unique_ptr<IRenderTarget> CreateNativeRenderTarget(uint32_t width, uint32_t height,
                                                                    const RenderTargetDesc& desc) = 0;
    /// @note 6 面キューブマップ描画先。未対応バックエンドは nullptr を返してよい。
    virtual std::unique_ptr<IRenderTarget> CreateNativeCubemapRenderTarget(uint32_t, uint32_t) { return nullptr; }
    /// @note キューブマップ RT の TextureCube SRV を ITexture 化する (TextureTag として束縛可能にする)。
    virtual std::unique_ptr<ITexture> CreateNativeCubeTextureFromRenderTarget(IRenderTarget&) { return nullptr; }
    virtual std::unique_ptr<ITexture> CreateNativeComputeTexture(uint32_t width, uint32_t height) = 0;
    /// @note CS が RWTexture3D として書き、後段が Texture3D として読むボリューム (フロクセル霧)。
    /// @note 未対応バックエンドは nullptr を返してよい。呼び出し側は機能そのものを落とすこと。
    virtual std::unique_ptr<ITexture> CreateNativeComputeTexture3D(
        uint32_t, uint32_t, uint32_t) { return nullptr; }
    /// @note CPU から矩形単位で書き換えられるテクスチャ。ITexture::UpdateRegion と対で使う。
    /// @note 中身は未初期化ではなくゼロクリアされた状態で返すこと。
    /// @note フォントの動的アトラス (使われたグリフだけを実行時にラスタライズして貼る) が要求する。
    /// @note       Immutable な CreateNativeTextureFromData だと 1 グリフ増えるたびに全体を作り直し
    /// @note       ハンドルも毎回変わる。未対応バックエンドは nullptr でよい (呼び出し側は静的アトラスへ縮退)。
    virtual std::unique_ptr<ITexture> CreateNativeDynamicTexture(
        uint32_t, uint32_t, DynamicTextureFormat) { return nullptr; }
    virtual std::unique_ptr<IStructuredBuffer> CreateNativeStructuredBuffer(const void* data, uint32_t elementCount, uint32_t stride) = 0;
    /// @note 初期データだけを持つ GPU ローカル SRV。専用経路がないバックエンドは通常の SRV へ縮退する。
    virtual std::unique_ptr<IStructuredBuffer> CreateNativeGpuLocalStructuredBuffer(
        const void* data, uint32_t elementCount, uint32_t stride)
    {
        return CreateNativeStructuredBuffer(data, elementCount, stride);
    }
    virtual std::unique_ptr<IStructuredBuffer> CreateNativeRWStructuredBuffer(const void* data, uint32_t elementCount, uint32_t stride) = 0;

    /// @note 旧シェーダーの破棄前に GPU 使用と依存キャッシュを解消する。安全に切り替えられなければ false。
    virtual bool PrepareShaderReload() { return true; }
};

} // namespace fbzz::renderer
