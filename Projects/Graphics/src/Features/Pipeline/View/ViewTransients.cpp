/// @file    ViewTransients.cpp
/// @brief   ビューの中間資源の形を設定から決め、レンダーグラフへ一時資源として申告する。
/// @author  Hasegawa Jin
/// @date    2026-12-11
#include "ViewTransients.hpp"

#include "ViewPipelineInternal.hpp"
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

#include <algorithm>

namespace fbzz::renderer::view_pipeline_detail {

namespace {

/// 全画面ポストの中継先の形式。深度は持たない (描くのは全画面の 1 枚だけで、深度テストも深度書き込みもしない)。
constexpr RenderTargetDesc POST_CHAIN_TARGET{1, Format::RGBA16F, false};

/// AO と接触影は縦横半分の解像度で作る (計算量を 1/4 にするため)。描画解像度のパスで線形補間して使う。
constexpr uint32_t AO_RESOLUTION_DIVISOR = 2;

/// 体積光の積分を行う縮小率。ライトが多いときは 1/4、通常は 1/2。
uint32_t VolumetricDivisor(const RenderSettings& settings)
{
    const bool manyLights = settings.UsesClusteredLighting() && settings.clustered.manyLights
        && !settings.clustered.forceAllLights;
    return manyLights ? 4u : 2u;
}

/// 画面と同じ解像度の描画先 (HDR・マスク・速度・LDR・カスタムポスト・デカール) を申告する。
/// keepForDebugPreview が true なら、HDR と LDR は他の資源・他のビューと領域を共有しない。グラフの後にデバッグ表示 (パスビューア) が読むため。
void DeclareFullResolutionTargets(RenderPipeline& pipeline, const RenderViewResources& view, bool keepForDebugPreview)
{
    const uint32_t width = view.width;
    const uint32_t height = view.height;
    // カメラ視点の深度を持つ RT は Reversed-Z。GPU へ渡す射影 (Camera::GetGpuProjectionMatrix) と対。
    const auto cameraDepth = [&](uint32_t colorCount) {
        return TransientTargetDesc(width, height, CameraDepthTargetDesc(colorCount));
    };
    // HDR は必要ならステンシル (描画範囲の印を書ける面) も持つ。
    auto hdr = CameraDepthTargetDesc(1);
    hdr.withStencil = view.hdrStencil;
    auto hdrDesc = TransientTargetDesc(width, height, hdr);
    hdrDesc.allowAliasing = !keepForDebugPreview;
    pipeline.DeclareTransientTarget(resname::HDR, hdrDesc);
    // LDR は、確率照明と TAA を併用するときだけ色面を 2 枚 (露出済み HDR を追加) 持つ。
    auto ldrDesc = TransientTargetDesc(width, height, {view.ldrColorCount, Format::RGBA16F, false});
    ldrDesc.allowAliasing = !keepForDebugPreview;
    pipeline.DeclareTransientTarget(resname::LDR, ldrDesc);
    // 選択マスク・物体マスクはジオメトリを描き、深度も読まれる。
    pipeline.DeclareTransientTarget(resname::SELECTION_MASK, cameraDepth(1));
    pipeline.DeclareTransientTarget(resname::OBJECT_MASK, cameraDepth(1));
    pipeline.DeclareTransientTarget(resname::VELOCITY, cameraDepth(1));
    pipeline.DeclareTransientTarget(resname::OUTLINE, TransientTargetDesc(width, height, POST_CHAIN_TARGET));
    for (const auto name : resname::CUSTOM_POST_TARGETS) {
        pipeline.DeclareTransientTarget(name, TransientTargetDesc(width, height, POST_CHAIN_TARGET));
    }
    // デカールは深度のコピー (色面なし) と、1 枚のマスクを使う。マスクは深度を持つが Reversed-Z ではない。
    pipeline.DeclareTransientTarget(resname::DECAL_DEPTH, cameraDepth(0));
    // 接触影・照明・屈折が読む、不透明物すべての深度のコピー (色面なし)。書くパスが載らない構成では確保されない。
    pipeline.DeclareTransientTarget(resname::OPAQUE_DEPTH, cameraDepth(0));
    RenderTargetDesc decalMask;
    decalMask.colorCount = 1;
    pipeline.DeclareTransientTarget(resname::DECAL_MASK, TransientTargetDesc(width, height, decalMask));
}

/// ブルームのミップ連鎖と、同じ大きさのレンズフレアの入力を申告する。
void DeclareBloomTextures(RenderPipeline& pipeline, const RenderViewResources& view)
{
    pipeline.DeclareTransientTexture(resname::BLOOM, TransientTextureDesc(view.width, view.height));
    // 段 i の大きさは 1/2, 1/4, 1/8, 1/16, 1/32 (最小 1)。式は Bloom パスと共有する。
    // 足し戻しの連鎖は最小段を持たない (kBloomUpChainCount 段)。
    for (uint32_t i = 0; i < kBloomMipCount; ++i) {
        const auto desc = TransientTextureDesc(BloomMipExtent(view.width, i), BloomMipExtent(view.height, i));
        pipeline.DeclareTransientTexture(resname::BLOOM_CHAIN.At(i), desc);
        if (i < kBloomUpChainCount) {
            pipeline.DeclareTransientTexture(resname::BLOOM_UP_CHAIN.At(i), desc);
        }
    }
    pipeline.DeclareTransientTexture(resname::LENS_FLARE_SOURCE,
        TransientTextureDesc(BloomMipExtent(view.width, 0), BloomMipExtent(view.height, 0)));
}

/// AO・接触影の結果を半解像度の Compute 用テクスチャとして申告する。
void DeclareScreenSpaceTextures(RenderPipeline& pipeline, const RenderViewInputs& context,
    const RenderViewResources& view, bool screenSpaceReady)
{
    const auto& settings = context.settings;
    const uint32_t halfWidth = (std::max)(1u, view.width / AO_RESOLUTION_DIVISOR);
    const uint32_t halfHeight = (std::max)(1u, view.height / AO_RESOLUTION_DIVISOR);
    // 非同期コンピュートで走る AO の資源も共有ヒープへ置く。重なって走る間の寿命は計画が延ばして詰めるので、描画キューの資源と領域を取り合わない。
    const auto half = TransientTextureDesc(halfWidth, halfHeight);
    if (context.aoProvider == AoProvider::SSAO) {
        pipeline.DeclareTransientTexture(resname::SSAO, half);
        pipeline.DeclareTransientTexture(resname::SSAO_RAW, half);
    }
    if (screenSpaceReady && settings.IsGtaoActive()) {
        pipeline.DeclareTransientTexture(resname::GTAO_RESULT, half);
        pipeline.DeclareTransientTexture(resname::GTAO_RAW, half);
    }
    if (screenSpaceReady && settings.contactShadow.enabled) {
        pipeline.DeclareTransientTexture(resname::CONTACT_SHADOW_RESULT, TransientTextureDesc(halfWidth, halfHeight));
    }
}

} // namespace

RenderGraphResourceDesc TransientTargetDesc(uint32_t width, uint32_t height, const RenderTargetDesc& target)
{
    RenderGraphResourceDesc desc;
    desc.kind = RenderGraphResourceKind::RenderTarget;
    desc.width = width;
    desc.height = height;
    desc.format = target.format;
    desc.colorCount = target.colorCount;
    desc.withDepth = target.withDepth;
    desc.withStencil = target.withStencil;
    desc.reversedZ = target.reversedZ;
    return desc;
}

RenderGraphResourceDesc TransientTextureDesc(uint32_t width, uint32_t height)
{
    RenderGraphResourceDesc desc;
    desc.kind = RenderGraphResourceKind::Texture;
    desc.width = width;
    desc.height = height;
    desc.format = Format::RGBA16F;
    return desc;
}

void DeclareViewTransients(RenderPipeline& pipeline, const RenderViewInputs& context,
    const RenderViewResources& view, bool screenSpaceReady)
{
    // 内部解像度がまだ決まっていないビューは、確保する形が無いので何も申告しない。
    if (view.width == 0 || view.height == 0) {
        return;
    }
    const auto& settings = context.settings;
    // パスビューアが有効なときだけ、HDR・LDR をグラフの後も残す (デバッグ表示が読む)。無効なら全部を共有に回して省メモリにする。
    DeclareFullResolutionTargets(pipeline, view, settings.graph.passViewerEnabled);
    DeclareBloomTextures(pipeline, view);
    // SSR とモーションブラーの結果は、描画解像度の Compute 用テクスチャ (UAV で書けるテクスチャ) にする。
    pipeline.DeclareTransientTexture(resname::SSR_RESULT, TransientTextureDesc(view.width, view.height));
    pipeline.DeclareTransientTexture(resname::MOTION_BLUR_RESULT, TransientTextureDesc(view.width, view.height));
    // 体積光は有効なときだけ。積分は画面より小さな解像度で行い、結果は描画解像度で持つ。
    if (settings.IsVolumetricLightActive()) {
        const uint32_t divisor = VolumetricDivisor(settings);
        pipeline.DeclareTransientTexture(resname::VOLUMETRIC_RAW,
            TransientTextureDesc((view.width + divisor - 1u) / divisor, (view.height + divisor - 1u) / divisor));
        pipeline.DeclareTransientTexture(resname::VOLUMETRIC_RESULT, TransientTextureDesc(view.width, view.height));
    }
    DeclareScreenSpaceTextures(pipeline, context, view, screenSpaceReady);
}

} // namespace fbzz::renderer::view_pipeline_detail
