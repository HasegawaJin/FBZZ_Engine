/// @file    BloomPass.cpp
/// @brief   Bloom — ミップ連鎖でダウンサンプルし、逆順に足し戻して広いにじみを作る
/// @author  Hasegawa Jin
/// @date    2026-08-25

/// @note HDR を閾値+縮小しながら chain0..4 へダウンサンプル (kBloomMipCount=5)、逆順に
/// @note 拡大+加算して chain0 へ戻し bloomFull へ拡大・上書きする。段を積むのは、1 段だけ
/// @note だとぼけ半径が全解像度で ±4px 程度しかなく、光らせるには発光を強くして白クリップ
/// @note させるしかないため。段を積み面積でにじませると彩度を保ったまま光って見せられる。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <algorithm>

namespace fbzz::renderer {

namespace {

/// @brief ブルームの 1 段が読み書きするテクスチャと、その寸法。
struct BloomImage {
    renderer::ResourceHandle<renderer::TextureTag> texture; ///< テクスチャ。
    uint32_t width = 0; ///< 幅 [px]。
    uint32_t height = 0; ///< 高さ [px]。
};

/// @note 1 段ぶんのディスパッチ。src を読んで dst へ書く。
/// @note add が有効なら、dst と同じ寸法のテクスチャを t9 から読んで足す
/// @note (dst を読むと RGBA16F の typed UAV load になり D3D11 で未定義動作)。
/// ブルーム 1 段ぶんの処理。src のテクスチャを読み、dst のテクスチャへ書く Compute Shader を 1 回実行する。
/// 段ごとに「どのテクスチャから読み、どの大きさのテクスチャへ書くか」だけが違うので、共通の処理をここに集めている。
/// 呼ばれる時期: BloomPass::Run の中で、ダウンサンプル・アップサンプル・全解像度化の各段から呼ばれる。
/// 引数: applyThreshold は「輝度の閾値を掛けるか」(最初の 1 段だけ true)、add が有効なら読み込んだ値を結果に足す。
void BloomStep(const BloomPass::Inputs& in,
               renderer::ResourceHandle<renderer::ShaderTag> shader,
               const BloomImage& src,
               const BloomImage& dst,
               bool applyThreshold,
               renderer::ResourceHandle<renderer::TextureTag> add = {})
{
    const uint32_t srcW = src.width, srcH = src.height, dstW = dst.width, dstH = dst.height;
    // add に有効なテクスチャが渡されたときだけ「足し合わせモード」にする。
    const bool additive = add.IsValid();
    const auto& bloom = in.postProcess.bloom;

    // シェーダーへ渡す定数を作る。texelSize は書き込み先の 1 画素の大きさ、bloomSrcTexel は読み込み元の 1 画素の大きさ。
    PostProcCB data = MakeScreenPostProcCB(dstW, dstH);
    data.screenSize[0] = static_cast<float>(in.layout.width);
    data.screenSize[1] = static_cast<float>(in.layout.height);
    data.bloomSrcTexel[0] = 1.0f / static_cast<float>((std::max)(1u, srcW));
    data.bloomSrcTexel[1] = 1.0f / static_cast<float>((std::max)(1u, srcH));
    // 閾値 (これより明るい部分だけを光らせる) と、閾値の境目をなめらかにするソフトニーの設定値。
    data.bloomThreshold   = bloom.threshold;
    data.bloomSoftKnee    = bloom.softKnee;
    // BloomDownsample は bloomIntensity <= 0 を「無効」と見なして出力をゼロ埋めする。
    // 合成側の強度は Composite が別途 b5 に載せるため、ここでは有効フラグとしてのみ使う。
    data.bloomIntensity      = bloom.intensity;
    data.bloomApplyThreshold = applyThreshold ? 1.0f : 0.0f;
    data.bloomAdditive       = additive ? 1.0f : 0.0f;
    // 作った定数を定数バッファ (CPU から GPU へ値を渡す領域) に書き込む。
    in.core.Resources().Update(in.postProcessResources.postprocCB, &data, sizeof(PostProcCB));

    // Compute Shader (GPU で画面を並列計算するプログラム) の呼び出し設定。定数バッファ・読み取りテクスチャ (SRV)・書き込みテクスチャ (UAV) を結び付ける。
    renderer::ComputeCall dc;
    dc.shader = shader;
    dc.constantBuffers[cb::POSTPROC] = in.postProcessResources.postprocCB;
    dc.srvInputs[srv::BLOOM]      = src.texture;
    // t9 = TEX_BLOOM_ADD
    if (additive) {
        dc.srvInputs[srv::BLOOM_ADD] = add;
    }
    dc.uavOutputs[uav::OUTPUT]      = dst.texture;
    // 書き込み先を 8x8 スレッドのグループで覆う数。(n + 7) / 8 は切り上げ割り算。
    dc.dispatchX = (dstW + 7) / 8;
    dc.dispatchY = (dstH + 7) / 8;
    dc.dispatchZ = 1;
    // GPU に実行させる。
    in.core.Commands().Dispatch(dc, in.core.Resources());
}

/// @brief ミップ連鎖のうち、実際に使える段数を数える。
/// @param[in] layout ビューの内部解像度。
/// @return 使える段数。解像度が小さいと下の段が 1px に潰れるので、潰れた段は積まない。
uint32_t CountUsableBloomMips(const RenderViewLayout& layout)
{
    uint32_t mips = 0;
    for (uint32_t i = 0; i < kBloomMipCount; ++i) {
        if (i > 0 && BloomMipExtent(layout.width, i) <= 1 && BloomMipExtent(layout.height, i) <= 1) {
            break;
        }
        ++mips;
    }
    return mips;
}

} // namespace

void BloomPass::Run(PassResources& res, const Inputs& in, RenderPassOutputs&)
{
    // ブルーム (明るい部分が周囲ににじんで光って見える効果) パスの本体。
    // 画面にどう効くか: 太陽・発光する物・ハイライトなど、明るい部分のまわりにやわらかい光のにじみが広がる。
    // 読むもの: HDR カラー。書くもの: BLOOM テクスチャ (全解像度のにじみ画像)。Composite がこれを使って最終画像を作る。
    // 呼ばれる時期: HDR の描画が終わったあと、合成 (Composite) より前。
    // 手順: (1) 縮小しながら小さなテクスチャの連鎖 (ミップ連鎖) を作る、(2) 小さい方から順に拡大して足し戻す、(3) 全解像度へ拡大して書く。
    // 小さくしてからぼかすと、広い範囲のにじみが少ない計算で作れる。
    // post: ポストプロセスのシェーダー、view: ビュー専用のブルーム連鎖、layout: ビューの内部解像度。
    // 設定の有効・無効は、このパスをグラフへ載せるかどうかで決まる (登録する側が見る)。
    const auto& post = in.postProcessResources;
    const auto& layout = in.layout;

    // シェーダーや結果テクスチャが無いときは何もしない。
    if (!post.bloomDownShader.IsValid() || !post.bloomUpShader.IsValid()
        || !res.Texture(resname::BLOOM).IsValid()) {
        return;
    }

    // 使える段数 mips を数える。ダウンサンプル用とアップサンプル用の両方のテクスチャが有効な段まで進む。
    const uint32_t mips = CountUsableBloomMips(layout);
    // 1 段も使えないなら何もしない。
    if (mips == 0) {
        return;
    }

    // ダウンサンプルの連鎖の i 段目を、テクスチャと寸法の組として返す。
    // 連鎖のテクスチャはグラフの一時資源なので、連鎖 (番号付きの並び) の段の番号から ID を作って引く。
    const auto chainTexture = [&res](const GraphResourceSeries<TextureTag>& chain, uint32_t i) {
        return res.Texture(chain.At(i));
    };
    const auto bloomLevel = [&](uint32_t i) {
        return BloomImage{chainTexture(resname::BLOOM_CHAIN, i), BloomMipExtent(layout.width, i), BloomMipExtent(layout.height, i)};
    };

    // ダウンサンプル = 画像を縮小すること。縮めるたびに 1 画素が広い範囲を代表するので、後で拡大すると広くにじむ。
    // 1. ダウンサンプル
    // 1 段目だけ HDR から読み、輝度閾値で「何を光らせるか」を選別する。
    BloomStep(in, post.bloomDownShader,
              {in.core.Resources().RenderTargets().GetColorTexture(res.Target(resname::HDR), 0), layout.width, layout.height},
              bloomLevel(0), /*applyThreshold=*/true);

    // 2 段目以降は 1 つ前の段を読み、さらに小さな段へ縮小する。閾値はもう掛けない。
    for (uint32_t i = 1; i < mips; ++i) {
        BloomStep(in, post.bloomDownShader, bloomLevel(i - 1), bloomLevel(i), false);
    }

    // アップサンプル = 拡大すること。小さい段から順に拡大し、同じ大きさのダウンサンプル結果を足していく。
    // 2. アップサンプルして足し戻す
    // up[mips-1] = chain[mips-1]              (最小段はぼかす相手がいない)
    // up[i]      = tent(up[i+1]) + chain[i]
    // 読むのは up[i+1] と chain[i]、書くのは up[i] で、すべて別のテクスチャ。
    uint32_t srcIdx = mips - 1;
    // 最小段はダウンサンプル結果そのもの
    auto     srcTex = chainTexture(resname::BLOOM_CHAIN, mips - 1);
    // 最小段の 1 つ上から最大段 (添字 0) まで順に拡大・加算する。
    for (int i = static_cast<int>(mips) - 2; i >= 0; --i) {
        const uint32_t u = static_cast<uint32_t>(i);
        BloomStep(in, post.bloomUpShader,
                  {srcTex, BloomMipExtent(layout.width, srcIdx), BloomMipExtent(layout.height, srcIdx)},
                  {chainTexture(resname::BLOOM_UP_CHAIN, u), BloomMipExtent(layout.width, u), BloomMipExtent(layout.height, u)},
                  false, /*add=*/chainTexture(resname::BLOOM_CHAIN, u));
        // 今書いた段を、次のループで読み込む元にする。
        srcTex = chainTexture(resname::BLOOM_UP_CHAIN, u);
        srcIdx = u;
    }

    // 最後に画面と同じ大きさの BLOOM テクスチャへ拡大して書く。
    // 3. 全解像度へ
    // ここは足さずにそのまま書く。bloomFull は前フレームの内容を持っているので、
    // 加算にすると毎フレーム明るさが積み上がって発散する。
    BloomStep(in, post.bloomUpShader,
              {srcTex, BloomMipExtent(layout.width, srcIdx), BloomMipExtent(layout.height, srcIdx)},
              {res.Texture(resname::BLOOM), layout.width, layout.height},
              false);
}


void BloomPass::Setup(PassBuilder& builder) const
{
    // レンダーグラフ (パスの読み書きから実行順を決める仕組み) への申告: HDR の色を読み、BLOOM へ書く。HDR の深度は読まない。
    // ミップ連鎖 (ダウンサンプル用と足し戻し用) も一時資源で、このパスの間だけ生きる。足し戻し用は最小段を持たない (kBloomUpChainCount 段)。
    builder.Read(resname::HDR, PassBuilder::Purpose::COLOR_READ).Write(resname::BLOOM);
    for (uint32_t i = 0; i < kBloomMipCount; ++i) {
        builder.Write(resname::BLOOM_CHAIN.At(i));
    }
    for (uint32_t i = 0; i < kBloomUpChainCount; ++i) {
        builder.Write(resname::BLOOM_UP_CHAIN.At(i));
    }
}

FBZZ_DEFINE_PASS_WITH(BloomPass, FBZZ_GRAPHICS_API);
} // namespace fbzz::renderer
