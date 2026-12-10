/// @file    IRenderResourceOperations.hpp
/// @brief   GPU 資源の読み戻し・空の畳み込み・資源更新の直列化を表すインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer を分けた 1 つ。資源の生成は種類ごとのインターフェース (IBufferFactory・ITextureFactory・IRenderTargetFactory・IShaderFactory・IPipelineStateFactory) にあり、ここには持たない。
/// @note 資源の生成は ResourceManager に閉じ、上位は ResourceManager 経由で資源を得る。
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

class ResourceManager;

/// @brief 空キューブマップの畳み込み (BakeSkyLight) の出力寸法とサンプル数。
struct SkyLightBakeParams {
    uint32_t irradianceSize = 0; ///< 拡散用 irradiance キューブの一辺 [px]。
    uint32_t prefilterSize = 0; ///< 反射用 prefilter キューブの一辺 [px]。
    uint32_t prefilterMips = 0; ///< prefilter の mip 数 (粗さの段数)。
    uint32_t sampleCount = 0; ///< 畳み込み 1 画素あたりのサンプル数。
};

/// @brief 資源の読み戻し (PNG・線形 RGBA)・空の畳み込み・IBL ベイカー・資源更新の直列化を持つ。生成は持たない。
/// @note 全メソッドの既定は未対応 (false / nullptr) か、その場で実行する。
class IRenderResourceOperations {
public:
    virtual ~IRenderResourceOperations() = default;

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
};

} // namespace fbzz::renderer
