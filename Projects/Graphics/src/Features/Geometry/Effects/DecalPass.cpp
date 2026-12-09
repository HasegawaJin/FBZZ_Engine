/// @file    DecalPass.cpp
/// @brief   Deferred デカールパス
/// @author  Hasegawa Jin
/// @date    2026-08-23
/// @note 各 DecalComponent に対してフルスクリーントライアングルを 1 draw 発行する。
/// @note PS が深度バッファからワールド座標を復元し、デカール OBB 外のフラグメントを
/// @note discard することで表面への投影を実現する。
/// @note マテリアルは 2 経路ある:
/// @note materialPath 空  → 組み込み Decal.hlsl + コンポーネントの色・テクスチャ
/// @note materialPath 有り → .mat (render_path = "decal") のシェーダーとパラメータ
/// @note どちらの経路でも投影ボリューム・角度フェード・ライフタイムは b10 の
/// @note DecalConstants がエンジン側から埋める (DecalCommon.hlsli 参照)。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/Geometry/Effects/DecalDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/Effects/DecalPass.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "../RenderScenePassHelpers.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <algorithm>
namespace fbzz::renderer {
namespace {
bool ContainsLayer(uint32_t mask, uint32_t layer)
{
    // レイヤー番号 (0 から 31) が、ビットマスクに含まれるかを調べる。レイヤーは 32 個までなので、番号を 31 で切って 1 ビットへ変換する。
    return (mask & (1u << (layer & 31u))) != 0;
}
/// @brief スキンメッシュと同じ元の物体の静的なメッシュ (兄弟) が、すでにマスクの対象になっているか。
bool IsStaticSiblingMarked(const RenderViewInputs& ctx, const RenderInputs& input, const RenderObject& object)
{
    for (const auto& sibling : input.Objects()) {
        if (!sibling.skinned && sibling.sourceIndex == object.sourceIndex && MatchesView(ctx, sibling)) {
            const auto& mesh = input.items[sibling.firstItem];
            return mesh.Geometry().vertexBuffer.IsValid() && mesh.Geometry().indexBuffer.IsValid();
        }
    }
    return false;
}

/// @brief 物体のメッシュ項目ごとに、マスクへ描く命令を作って提出する。頂点かインデックスが無い項目、非表示のスキン項目は飛ばす。
void SubmitDecalMaskItems(const RenderViewInputs& ctx, const RenderInputs& input, const RenderObject& object,
                          ResourceHandle<TextureTag> depthTex)
{
    auto& h = ctx.handles;
    for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
        const auto& item = input.items[i];
        if (!item.Geometry().vertexBuffer.IsValid() || !item.Geometry().indexBuffer.IsValid() || (object.skinned && !item.slotVisible)) {
            continue;
        }
        renderer::DrawCall dc;
        dc.vertexBuffer = object.skinned ? item.Geometry().skinningVertexBuffer : item.Geometry().vertexBuffer;
        dc.indexBuffer = item.Geometry().indexBuffer;
        dc.indexCount = item.Geometry().indexCount;
        // スキンメッシュ用のマスクシェーダーと静的メッシュ用を使い分ける。深度テクスチャを読み、隠れる画素は描かない。
        dc.shader = object.skinned ? h.decalMaskSkinnedShader : h.decalMaskShader;
        dc.pipelineState = h.decalMaskPSO;
        dc.constantBuffers[cb::CAMERA] = h.frameCB;
        dc.constantBuffers[cb::OBJECT] = h.objectCB;
        if (object.skinned) {
            dc.constantBuffers[cb::SKINNING] = object.skinningPalette;
            BindGpuBonePalette(dc, object);
        }
        dc.constantBuffers[cb::DECAL] = h.decalReceiverCB;
        dc.textures[srv::DEPTH] = depthTex;
        ctx.commands.Submit(dc, ctx.resources);
    }
}

bool RenderDecalReceiverLayers(const RenderViewInputs& ctx, uint32_t markMask)
{
    // デカールを受ける物体のレイヤーを、専用のマスクテクスチャ (decalMaskRT) へ描く関数。デカールが「特定のレイヤーの物体にだけ貼る」設定のときに使う。
    // 物体ごとにレイヤー番号を色として書き、デカール描画時にそれを読んで貼る・貼らないを判断する。描けたら true。
    auto& r         = ctx.commands;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    // マスク用の描画先・シェーダー・PSO (描画設定の一式)・定数バッファーがそろっていなければ描けないので false。
    if (!h.decalMaskRT.IsValid() || !h.decalMaskShader.IsValid() ||
        !h.decalMaskPSO.IsValid() || !h.decalReceiverCB.IsValid()) {
        return false;
    }

    // デカール用にコピーした深度テクスチャ。マスクの描画でも、手前の物体に隠れる画素を判定するために読む。
    const auto depthTex = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::DECAL_DEPTH));
    if (!depthTex.IsValid()) {
        return false;
    }

    // 描画先をマスクのテクスチャに切り替え、0 でクリアする (レイヤー無し)。
    r.SetRenderTarget(h.decalMaskRT, resources);
    r.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });

    const auto& input = SceneInput(ctx);
    // シーンの物体を 1 つずつ見て、マスクに描く対象かを決める。
    for (const auto& object : input.Objects()) {
        // このビューに映らない物体は飛ばす。
        if (!MatchesView(ctx, object)) {
            continue;
        }
        const auto bounds = RenderBounds(ctx, object);
        if (IsViewOccluded(ctx, bounds.center, bounds.radius)) {
            continue;
        }
        // スキンしない物体は、固定のレイヤー 9 として、マスクの対象かどうかを調べる。
        const bool markStatic = !object.skinned && ContainsLayer(markMask, 9);
        // スキンメッシュには、同じ元の物体の静的なメッシュ (兄弟) が既に対象なら、重複して描かない。
        const bool staticSiblingMarked = object.skinned && ContainsLayer(markMask, 9)
            && IsStaticSiblingMarked(ctx, input, object);
        const bool markSkinned = object.skinned && !staticSiblingMarked &&
            h.decalMaskSkinnedShader.IsValid() && ContainsLayer(markMask, object.layer);
        if (!markStatic && !markSkinned) {
            continue;
        }
        // 物体の定数 (ワールド行列など) と、書き込むレイヤー番号の定数を更新する。レイヤーは 0 を「無し」にするため +1 して保存する。
        auto constants = ObjectConstants(object);
        constants.objectParams.x = 0.0f;
        resources.Update(h.objectCB, &constants, sizeof(constants));
        DecalReceiverCB layerData{};
        const int receiverLayer = markStatic ? 9 : static_cast<int>(object.layer);
        layerData.layerEncoded = static_cast<float>((receiverLayer & 31) + 1);
        resources.Update(h.decalReceiverCB, &layerData, sizeof(layerData));
        SubmitDecalMaskItems(ctx, input, object, depthTex);
    }
    return true;
}
}
/// デカール (壁や床などへ貼る絵やひび割れ) を描くパス。HDR バッファーへ重ねて描く。
/// デカールごとに全画面三角形を 1 回描き、ピクセルシェーダーが深度から世界の位置を復元して、デカールの箱の外の画素を捨てる。
void ExecuteDecalPass(const RenderViewInputs& ctx, RenderPassOutputs& out) {
    auto& r = ctx.commands;
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    r.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    // 必要な資源がそろっていなければ戻る。
    if (!ctx.renderInputs || !h.decalShader.IsValid() || !h.decalPSO.IsValid() || !h.decalCB.IsValid() || !h.decalMaterialCB.IsValid()) {
        return;
    }
    const auto depthTex = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::DECAL_DEPTH));
    if (!depthTex.IsValid()) {
        return;
    }
    // 描画するデカールを集める。alwaysReceive は、すべてのデカールが受け入れるレイヤーの共通部分 (ビットマスク)。
    std::vector<const RenderDecalInput*> pending;
    uint32_t alwaysReceive = ~0u;
    bool anyFiltered = false;
    // デカールを 1 つずつ見て、描くものを選ぶ。カリングマスクに無いレイヤーのデカールは飛ばし、他は統計の総数を増やす。
    for (const auto& input : ctx.renderInputs->View().decals) {
        if (!ContainsLayer(ctx.cullingMask, input.layer)) {
            continue;
        }
        ++out.statsTotalObjects;
        // デカールの箱 (1 の立方体をデカールの行列で変換したもの) が、他の物体に完全に隠れているなら描かない。
        if (IsViewAabbOccluded(ctx, math::Matrix4::Inverse(input.projection.invDecalWorld),
                {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f})) {
            ++out.statsOcclusionCulled;
            continue;
        }
        // 受けるレイヤーを絞っているデカールがあれば、その印を付け、全デカールが受けるレイヤーを求める。
        if (input.projection.receiverLayerMask != ~0u) {
            alwaysReceive &= input.projection.receiverLayerMask;
            anyFiltered = true;
        }
        pending.push_back(&input);
    }
    // sortOrder が小さい順に描く。同じ値なら元の順序を保つ (stable)。後から描いたものが上に重なる。
    std::stable_sort(pending.begin(), pending.end(), [](const auto* a, const auto* b) { return a->sortOrder < b->sortOrder; });
    // 絞り込みを使うデカールがあるときだけ、マスクを作る。作った後は描画先を HDR に戻す。
    const bool receiverBufferReady = anyFiltered && RenderDecalReceiverLayers(ctx, ~alwaysReceive);
    if (receiverBufferReady) {
        r.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    }
    // デカールを 1 つずつ描く。
    for (const auto* input : pending) {
        auto projection = input->projection;
        const bool filtered = receiverBufferReady && projection.receiverLayerMask != ~0u;
        // 受けるレイヤーを絞るデカールなら、シェーダーにマスクを使わせるフラグを立てる。
        projection.flags = filtered ? kDecalFlagReceiverFilter : 0u;
        resources.Update(h.decalCB, &projection, sizeof(projection));
        // デカールが持つ描画命令 (シェーダー・材質のバインド) に、頂点数 3 (全画面三角形)、カメラ・ライト・デカールの定数、深度、(必要なら) マスクを足す。
        auto drawCall = input->binding;
        drawCall.vertexCount = 3;
        drawCall.constantBuffers[cb::CAMERA] = h.frameCB;
        drawCall.constantBuffers[cb::LIGHT] = h.lightCB;
        drawCall.constantBuffers[cb::DECAL] = h.decalCB;
        drawCall.textures[srv::DEPTH] = depthTex;
        if (filtered) {
            drawCall.textures[srv::DECAL_MASK] = resources.RenderTargets().GetColorTexture(h.decalMaskRT, 0);
        }
        // 組み込みのデカールシェーダーなら、組み込み用の材質定数を書く。.mat のシェーダーなら、そのパラメーターを書く。
        if (!input->customMaterial) {
            resources.Update(h.decalMaterialCB, &input->material, sizeof(input->material));
        }
        else if (!input->materialParameters.empty()) {
            resources.Update(drawCall.constantBuffers[cb::MATERIAL], input->materialParameters.data(), input->materialParameters.size());
        }
        SubmitCounted(ctx, out, drawCall);
    }
}
void ExecuteDecalDepthCopyPass(const RenderViewInputs& ctx)
{
    // デカール用に、シーンの深度を別のテクスチャへコピーするパス。デカールは深度を読みながら HDR へ描くので、同じ深度バッファーを読み書きしないようにコピーが要る。
    auto& r         = ctx.commands;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    r.SetRenderTarget(ctx.Res().Target(resname::DECAL_DEPTH), resources);
    r.ClearDepth();
    if (!h.depthCopyShader.IsValid()) {
        return;
    }

    // 全画面三角形で、元の深度 (Deferred なら GBuffer、そうでなければ HDR の深度) を書き写す。
    renderer::DrawCall dc;
    dc.shader        = h.depthCopyShader;
    dc.pipelineState = h.defaultPSO;
    dc.vertexCount   = 3;
    dc.textures[srv::DEPTH]   = ctx.isDeferred ? resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::GBUFFER))
                                      : resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
    r.Submit(dc, resources);
}


void DecalDepthCopyPass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
{
    // デカール用の深度コピーが、シーンの深度 (Deferred なら G-buffer、そうでなければ HDR) を読み、デカール用の深度へ書くことを、レンダーグラフへ宣言する。
    builder.Read(ctx.isDeferred ? resname::GBUFFER : resname::HDR).Write(resname::DECAL_DEPTH);
}

void DecalDepthCopyPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // デカール用の深度コピーに使う PSO を、描画前に作らせる。描画先はデカール用の深度。
    RequestDrawPipeline(sink, ctx.handles.depthCopyShader, ctx.handles.defaultPSO,
                        ctx.resourceRegistry.Target(resname::DECAL_DEPTH));
}

void DecalDepthCopyPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // パス実行の入口。実処理は ExecuteDecalDepthCopyPass に任せる。
    ExecuteDecalDepthCopyPass(ctx);
}

void DecalPass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // デカールのパスが、デカール用の深度を読み、HDR バッファーを読み書き (重ねて描く) することを宣言する。
    builder.Read(resname::DECAL_DEPTH).ReadWrite(resname::HDR);
}

void DecalPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // デカールの PSO を、描画前に作らせる。デカールごとの描画設定と、受けるレイヤーのマスク用の PSO が対象。
    if (!ctx.renderInputs) {
        return;
    }
    // 各デカールは自分の束縛 (組み込み Decal.hlsl または .mat のシェーダー) をそのまま描く。
    const auto hdr = ctx.resourceRegistry.Target(resname::HDR);
    for (const auto& input : ctx.renderInputs->View().decals) {
        RequestDrawPipeline(sink, input.binding.shader, input.binding.pipelineState, hdr);
    }
    // 受光レイヤーの絞り込みに使うマスクの書き込み (RenderDecalReceiverLayers)。
    const auto& h = ctx.handles;
    if (h.decalMaskRT.IsValid()) {
        RequestDrawPipeline(sink, h.decalMaskShader, h.decalMaskPSO, h.decalMaskRT);
        RequestDrawPipeline(sink, h.decalMaskSkinnedShader, h.decalMaskPSO, h.decalMaskRT);
    }
}

void DecalPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // パス実行の入口。実処理は ExecuteDecalPass に任せる。
    ExecuteDecalPass(ctx, out);
}
} // namespace fbzz::renderer
