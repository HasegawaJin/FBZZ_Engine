/// @file    VolumetricCloudPass.cpp
/// @brief   VolumetricCloudComponent をレイマーチして HDR へ合成する。
/// @author  Hasegawa Jin
/// @date    2026-07-01

/// @note 事前ベイクした 3D ノイズ (Shape + Detail / CloudNoiseBake) を使う本格ボリューメトリック雲。
/// @note 太陽方向ライトマーチのセルフシャドウ + 空白スキップで負荷を抑える。レンダー解像度は
/// @note kCloudResShift で Full/Half を切り替える (既定 Full)。
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "../Geometry/GeometryPipelineRequests.hpp"
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>

namespace fbzz::renderer {

namespace {

/// @brief 雲の深度コピー先の記述子。作成 (Ensure) と PSO の要求が同じ値を使う。
/// 深度だけを持つ描画先 (レンダーターゲット) の設定。レイマーチが「どこまで進むか」を判定するため、シーンの深度をここへコピーして読む。
constexpr RenderTargetDesc CLOUD_DEPTH_DESC = CameraDepthTargetDesc(0);
/// @brief 雲の散乱結果の記述子。作成 (Ensure) と PSO の要求が同じ値を使う。
/// 色 1 枚の描画先の設定。RGBA16F は 16 ビット浮動小数の 4 成分で、明るさの上限が無い HDR の雲の色 (rgb) と不透明度 (a) を保てる。
constexpr RenderTargetDesc CLOUD_COLOR_DESC{1, Format::RGBA16F, true, false};

} // namespace

bool UpdateVolumetricCloudConstants(const RenderViewInputs& ctx)
{
    // 雲の設定 (密度・高度など) を環境から取り出して定数バッファ (CPU から GPU へ値を渡す領域) へ書き込む。
    // 戻り値は雲を描くかどうか。バッファが無い、または環境で雲が無効なら false。
    // 呼ばれる時期: 雲パスの描画の最初。
    if (!ctx.handles.volumetricCloudCB.IsValid()) {
        return false;
    }
    const auto& environment = ctx.Environment();
    ctx.resources.Update(ctx.handles.volumetricCloudCB, &environment.cloud, sizeof(environment.cloud));
    return environment.cloudEnabled;
}

void ExecuteVolumetricCloudPass(const RenderViewInputs& ctx)
{
    // ボリューメトリッククラウド (雲を 3D の密度として扱い、視線に沿って少しずつ進みながら濃さを積み上げるレイマーチ描画) パスの本体。
    // 画面にどう効くか: 空に立体的で、光の当たり方で明暗が付く雲が描かれ、遠景や奥行きがそれらしく見える。
    // 読むもの: シーン深度 (雲が地形や建物の手前か奥かを判定)、雲の形と細部の 3D ノイズテクスチャ、カメラとライトの定数。
    // 書くもの: まず作業用の雲テクスチャ (散乱色と不透明度)、次にそれを拡大して HDR へアルファブレンドで合成する。
    // 呼ばれる時期: 不透明物が描き終わったあと、HDR へ空や霧を重ねる段階。
    // 雲が無効、またはシェーダーや合成用の PSO が無いときは何もしない。
    if (!UpdateVolumetricCloudConstants(ctx)
        || !ctx.handles.volumetricCloudShader.IsValid()
        || !ctx.handles.cloudUpscaleShader.IsValid()
        || !ctx.handles.volumetricCloudPremultipliedPSO.IsValid()) {
        return;
    }


    // レイ終端判定の depth は専用 RT へコピーしてから t7 で SRV として読む。hdrRT を同時に
    // RTV/DSV としても使う Forward では、同じ depth を t7 で直接読むと DX11 で競合する。
    // GBuffer depth には地形が含まれないため使わず、常に hdrRT の depth (全不透明込み) を使う。
    // 深度をコピーするためのシェーダーを取り出す。まだ読み込んでいなければここで読み込む (共有キャッシュなので 2 回目以降は即座に返る)。
    auto& depthCopyShader = ctx.resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>().depthCopyShader;
    if (!ctx.resources.Get(depthCopyShader)) {
        depthCopyShader = ctx.resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DepthCopy.hlsl");
    }
    // 作業 RT はビューが持つ (理由は AtmospherePassHandles::cloudRT を参照)。
    // 作業用の描画先が用意されていなければ描けないので終了する。
    if (!ctx.handles.cloudRT || !ctx.handles.cloudDepthRT) {
        return;
    }
    // 作業用の描画先 2 つ (深度コピー用・雲の色用) を参照する。Ensure は必要な大きさと形式で作り、既にあれば再利用する。
    renderer::SizedRenderTarget& cloudDepthRT = *ctx.handles.cloudDepthRT;
    renderer::SizedRenderTarget& cloudRT      = *ctx.handles.cloudRT;
    (void)cloudDepthRT.Ensure(ctx.resources, ctx.width, ctx.height, CLOUD_DEPTH_DESC);
    // 描画先を深度コピー用に切り替えて、前フレームの深度を消す。
    ctx.commands.SetRenderTarget(cloudDepthRT, ctx.resources);
    ctx.commands.ClearDepth();
    // 全画面三角形 (頂点 3 つ) を描き、シーンの深度を作業用の深度へ写す。
    if (depthCopyShader.IsValid()) {
        renderer::DrawCall depthDC;
        depthDC.shader = depthCopyShader;
        depthDC.pipelineState = ctx.handles.defaultPSO;
        depthDC.vertexCount = 3;
        depthDC.textures[srv::DEPTH] = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
        ctx.commands.Submit(depthDC, ctx.resources);
    }

    // 雲のレンダー解像度。0=フル解像度(くっきり), 1=ハーフ(高速・描画ピクセル 1/4)。
    // オフスクリーン RT(RGBA16F) に scatter.rgb + alpha を描き、後段でフル解像度へアップスケール合成する。
    // フル解像度時は 1:1 サンプル(ピクセル中心)になるため無損失。
    // 雲の描画解像度を決める。右シフト >> 1 は 2 で割ること (幅も高さも半分で、画素数は 1/4)。
    // ハーフ解像度にすると、重いレイマーチの負荷が大きく減る。
    const uint32_t kCloudResShift = ctx.Environment().cloudHalfResolution ? 1u : 0u;
    const uint32_t cloudW = (ctx.width  >> kCloudResShift) < 1u ? 1u : (ctx.width  >> kCloudResShift);
    const uint32_t cloudH = (ctx.height >> kCloudResShift) < 1u ? 1u : (ctx.height >> kCloudResShift);
    // 雲の色用の描画先を、決めた大きさで用意する。
    (void)cloudRT.Ensure(ctx.resources, cloudW, cloudH, CLOUD_COLOR_DESC);

    // 手順 1: 雲を作業用テクスチャへ描く。
    // 1) レイマーチをオフスクリーン RT へ描く (OPAQUE 書き込み・深度オフ)。
    // SetRenderTarget が RT サイズへビューポートを自動調整するため解像度に依らず同じ UV で走る。
    ctx.commands.SetRenderTarget(cloudRT, ctx.resources);
    // 透明な黒で塗りつぶす。雲が無い画素は透明のままになる。
    ctx.commands.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });

    // 全画面三角形を描き、ピクセルシェーダーが画素ごとにカメラから雲の中へ進んで濃さを積み上げる。
    renderer::DrawCall dc;
    dc.shader = ctx.handles.volumetricCloudShader;
    // OPAQUE / DEPTH_OFF (オフスクリーン書き込み)
    dc.pipelineState = ctx.handles.postprocPSO;
    dc.vertexCount = 3;
    dc.constantBuffers[cb::CAMERA] = ctx.handles.frameCB;
    dc.constantBuffers[cb::VOLUMETRIC_CLOUD] = ctx.handles.volumetricCloudCB;
    dc.constantBuffers[cb::LIGHT] = ctx.handles.lightCB;
    dc.textures[srv::DEPTH]  = ctx.resources.RenderTargets().GetDepthTexture(cloudDepthRT);
    // TEX_CLOUD_SHAPE
    dc.textures[srv::CLOUD_SHAPE] = ctx.handles.cloudShapeTex;
    // TEX_CLOUD_DETAIL
    dc.textures[srv::CLOUD_DETAIL] = ctx.handles.cloudDetailTex;
    // 雲の描画命令を GPU に送る。
    ctx.commands.Submit(dc, ctx.resources);

    // 手順 2: できた雲を HDR 画像へ重ねる。
    // 2) フル解像度 HDR へアップスケールし ALPHA_BLEND 合成する。
    // フル解像度時(kCloudResShift=0)は 1:1 サンプルで無損失、ハーフ時はバイリニア拡大。
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), ctx.resources);

    // 全画面三角形を描き、作業用の雲テクスチャを画面の大きさへ拡大して読み、HDR へ合成する。PSO は「乗算済みアルファ」のブレンドで、雲の色がすでに不透明度で掛け算された形で書かれている前提の混ぜ方。
    renderer::DrawCall up;
    up.shader = ctx.handles.cloudUpscaleShader;
    // PREMULTIPLIED / DEPTH_OFF
    up.pipelineState = ctx.handles.volumetricCloudPremultipliedPSO;
    up.vertexCount = 3;
    up.textures[srv::CLOUD_HALF] = ctx.resources.RenderTargets().GetColorTexture(cloudRT);
    // 合成の描画命令を GPU に送る。
    ctx.commands.Submit(up, ctx.resources);
}


std::string_view VolumetricCloudPass::Name() const
{
    // レンダーグラフや診断で使うパスの名前。
    return "VolumetricCloud";
}

void VolumetricCloudPass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // レンダーグラフへの申告: HDR を読み書きする (空の色を読み、雲を重ねて書く)。
    builder.ReadWrite(resname::HDR);
}

void VolumetricCloudPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // 描画の前に必要な PSO を要求する。PSO は描画先の形式ごとに作る必要があるので、初回フレームから必要なものを先に伝える。
    const auto& h = ctx.handles;
    // フル解像度 HDR へのアップスケール合成。描画先は常にグラフの HDR。
    RequestDrawPipeline(sink, h.cloudUpscaleShader, h.volumetricCloudPremultipliedPSO, ctx.resourceRegistry.Target(resname::HDR));

    // 作業用の 2 枚はビューが持つ描画ターゲットで、最初の Execute の Ensure まで存在しない。
    // 資源を引かず、Ensure と同じ記述子から描画先の構成を明示して、初回フレームから要求する。
    auto& depthCopyShader = ctx.resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>().depthCopyShader;
    if (!ctx.resources.Get(depthCopyShader)) {
        depthCopyShader = ctx.resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DepthCopy.hlsl");
    }
    // 深度コピー用の PSO の要求。
    PipelineRequest depthCopy;
    depthCopy.shader = depthCopyShader;
    depthCopy.pipelineState = h.defaultPSO;
    depthCopy.layout = PipelineTargetLayout::FromDesc(CLOUD_DEPTH_DESC);
    sink.Add(depthCopy);

    // 雲のレイマーチ用の PSO の要求。
    PipelineRequest march;
    march.shader = h.volumetricCloudShader;
    march.pipelineState = h.postprocPSO;
    march.layout = PipelineTargetLayout::FromDesc(CLOUD_COLOR_DESC);
    sink.Add(march);
}

void VolumetricCloudPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // レンダーグラフから呼ばれる実行本体。
    ExecuteVolumetricCloudPass(ctx);
}

} // namespace fbzz::renderer
