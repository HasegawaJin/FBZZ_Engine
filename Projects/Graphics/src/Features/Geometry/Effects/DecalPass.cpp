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
#include <Graphics/Features/Geometry/Effects/DecalResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <algorithm>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
namespace fbzz::renderer {
namespace {
bool ContainsLayer(uint32_t mask, uint32_t layer)
{
    // レイヤー番号 (0 から 31) が、ビットマスクに含まれるかを調べる。レイヤーは 32 個までなので、番号を 31 で切って 1 ビットへ変換する。
    return (mask & (1u << (layer & 31u))) != 0;
}
/// @brief スキンメッシュと同じ元の物体の静的なメッシュ (兄弟) が、すでにマスクの対象になっているか。
bool IsStaticSiblingMarked(const GeometryDrawParts& parts, const RenderInputs& input, const RenderObject& object)
{
    for (const auto& sibling : input.Objects()) {
        if (!sibling.skinned && sibling.sourceIndex == object.sourceIndex && MatchesView(parts.visibility.core.CullingMask(), sibling)) {
            const auto& mesh = input.items[sibling.firstItem];
            return mesh.Geometry().vertexBuffer.IsValid() && mesh.Geometry().indexBuffer.IsValid();
        }
    }
    return false;
}

/// @brief 物体のメッシュ項目ごとに、マスクへ描く命令を作って提出する。頂点かインデックスが無い項目、非表示のスキン項目は飛ばす。
void SubmitDecalMaskItems(const GeometryDrawParts& parts, const RenderInputs& input, const RenderObject& object,
                          ResourceHandle<TextureTag> depthTex)
{
    const auto& common = parts.visibility.core.Owner<CommonRenderResources>();
    const auto& decal = parts.visibility.core.Owner<DecalResources>();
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
        dc.shader = object.skinned ? decal.decalMaskSkinnedShader : decal.decalMaskShader;
        dc.pipelineState = decal.decalMaskPso;
        dc.constantBuffers[cb::CAMERA] = common.frameCB;
        dc.constantBuffers[cb::OBJECT] = common.objectCB;
        if (object.skinned) {
            dc.constantBuffers[cb::SKINNING] = object.skinningPalette;
            BindGpuBonePalette(dc, object);
        }
        dc.constantBuffers[cb::DECAL] = decal.decalReceiverCB;
        dc.textures[srv::DEPTH] = depthTex;
        parts.visibility.core.Commands().Submit(dc, parts.visibility.core.Resources());
    }
}

bool RenderDecalReceiverLayers(const GeometryDrawParts& parts, uint32_t markMask)
{
    // デカールを受ける物体のレイヤーを、専用のマスクテクスチャ (decalMaskRT) へ描く関数。デカールが「特定のレイヤーの物体にだけ貼る」設定のときに使う。
    // 物体ごとにレイヤー番号を色として書き、デカール描画時にそれを読んで貼る・貼らないを判断する。描けたら true。
    auto& r         = parts.visibility.core.Commands();
    auto& resources = parts.visibility.core.Resources();
    const auto& common = parts.visibility.core.Owner<CommonRenderResources>();
    const auto& decal = parts.visibility.core.Owner<DecalResources>();
    // マスクの描画先はグラフの一時資源 (DECAL_MASK)。DecalPass がこの間だけ使う。
    const auto decalMask = parts.visibility.core.Res().Target(resname::DECAL_MASK);

    // マスク用の描画先・シェーダー・PSO (描画設定の一式)・定数バッファーがそろっていなければ描けないので false。
    if (!decalMask.IsValid() || !decal.decalMaskShader.IsValid() ||
        !decal.decalMaskPso.IsValid() || !decal.decalReceiverCB.IsValid()) {
        return false;
    }

    // デカール用にコピーした深度テクスチャ。マスクの描画でも、手前の物体に隠れる画素を判定するために読む。
    const auto depthTex = resources.RenderTargets().GetDepthTexture(parts.visibility.core.Res().Target(resname::DECAL_DEPTH));
    if (!depthTex.IsValid()) {
        return false;
    }

    // 描画先をマスクのテクスチャに切り替え、0 でクリアする (レイヤー無し)。
    r.SetRenderTarget(decalMask, resources);
    r.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });

    const auto& input = SceneInput(parts.visibility.core.PassInputs());
    // シーンの物体を 1 つずつ見て、マスクに描く対象かを決める。
    for (const auto& object : input.Objects()) {
        // このビューに映らない物体は飛ばす。
        if (!MatchesView(parts.visibility.core.CullingMask(), object)) {
            continue;
        }
        const auto bounds = RenderBounds(parts.visibility.culling, object);
        if (IsViewOccluded(parts.visibility, bounds.center, bounds.radius)) {
            continue;
        }
        // スキンしない物体は、固定のレイヤー 9 として、マスクの対象かどうかを調べる。
        const bool markStatic = !object.skinned && ContainsLayer(markMask, 9);
        // スキンメッシュには、同じ元の物体の静的なメッシュ (兄弟) が既に対象なら、重複して描かない。
        const bool staticSiblingMarked = object.skinned && ContainsLayer(markMask, 9)
            && IsStaticSiblingMarked(parts, input, object);
        const bool markSkinned = object.skinned && !staticSiblingMarked &&
            decal.decalMaskSkinnedShader.IsValid() && ContainsLayer(markMask, object.layer);
        if (!markStatic && !markSkinned) {
            continue;
        }
        // 物体の定数 (ワールド行列など) と、書き込むレイヤー番号の定数を更新する。レイヤーは 0 を「無し」にするため +1 して保存する。
        auto constants = ObjectConstants(object);
        constants.objectParams.x = 0.0f;
        resources.Update(common.objectCB, &constants, sizeof(constants));
        DecalReceiverCB layerData{};
        const int receiverLayer = markStatic ? 9 : static_cast<int>(object.layer);
        layerData.layerEncoded = static_cast<float>((receiverLayer & 31) + 1);
        resources.Update(decal.decalReceiverCB, &layerData, sizeof(layerData));
        SubmitDecalMaskItems(parts, input, object, depthTex);
    }
    return true;
}
}
namespace {
/// デカール (壁や床などへ貼る絵やひび割れ) を描くパス。HDR バッファーへ重ねて描く。
/// デカールごとに全画面三角形を 1 回描き、ピクセルシェーダーが深度から世界の位置を復元して、デカールの箱の外の画素を捨てる。
void ExecuteDecalPass(const GeometryDrawParts& parts, RenderPassOutputs& out) {
    auto& r = parts.visibility.core.Commands();
    auto& resources = parts.visibility.core.Resources();
    const auto& common = parts.visibility.core.Owner<CommonRenderResources>();
    const auto& decal = parts.visibility.core.Owner<DecalResources>();
    r.SetRenderTarget(parts.visibility.core.Res().Target(resname::HDR), resources);
    // 必要な資源がそろっていなければ戻る。
    if (!parts.visibility.core.PassInputs().renderInputs || !decal.decalShader.IsValid() || !decal.decalPSO.IsValid() || !decal.decalCB.IsValid() || !decal.decalMaterialCB.IsValid()) {
        return;
    }
    const auto depthTex = resources.RenderTargets().GetDepthTexture(parts.visibility.core.Res().Target(resname::DECAL_DEPTH));
    if (!depthTex.IsValid()) {
        return;
    }
    // 描画するデカールを集める。alwaysReceive は、すべてのデカールが受け入れるレイヤーの共通部分 (ビットマスク)。
    std::vector<const RenderDecalInput*> pending;
    uint32_t alwaysReceive = ~0u;
    bool anyFiltered = false;
    // デカールを 1 つずつ見て、描くものを選ぶ。カリングマスクに無いレイヤーのデカールは飛ばし、他は統計の総数を増やす。
    for (const auto& input : parts.visibility.core.PassInputs().renderInputs->View().decals) {
        if (!ContainsLayer(parts.visibility.core.CullingMask(), input.layer)) {
            continue;
        }
        ++out.stats.totalObjects;
        // デカールの箱 (1 の立方体をデカールの行列で変換したもの) が、他の物体に完全に隠れているなら描かない。
        if (IsViewAabbOccluded(parts.visibility, math::Matrix4::Inverse(input.projection.invDecalWorld),
                {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f})) {
            ++out.stats.occlusionCulled;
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
    const bool receiverBufferReady = anyFiltered && RenderDecalReceiverLayers(parts, ~alwaysReceive);
    if (receiverBufferReady) {
        r.SetRenderTarget(parts.visibility.core.Res().Target(resname::HDR), resources);
    }
    // デカールを 1 つずつ描く。
    for (const auto* input : pending) {
        auto projection = input->projection;
        const bool filtered = receiverBufferReady && projection.receiverLayerMask != ~0u;
        // 受けるレイヤーを絞るデカールなら、シェーダーにマスクを使わせるフラグを立てる。
        projection.flags = filtered ? kDecalFlagReceiverFilter : 0u;
        resources.Update(decal.decalCB, &projection, sizeof(projection));
        // デカールが持つ描画命令 (シェーダー・材質のバインド) に、頂点数 3 (全画面三角形)、カメラ・ライト・デカールの定数、深度、(必要なら) マスクを足す。
        auto drawCall = input->binding;
        drawCall.vertexCount = 3;
        drawCall.constantBuffers[cb::CAMERA] = common.frameCB;
        drawCall.constantBuffers[cb::LIGHT] = common.lightCB;
        drawCall.constantBuffers[cb::DECAL] = decal.decalCB;
        drawCall.textures[srv::DEPTH] = depthTex;
        if (filtered) {
            drawCall.textures[srv::DECAL_MASK] = resources.RenderTargets().GetColorTexture(parts.visibility.core.Res().Target(resname::DECAL_MASK), 0);
        }
        // 組み込みのデカールシェーダーなら、組み込み用の材質定数を書く。.mat のシェーダーなら、そのパラメーターを書く。
        if (!input->customMaterial) {
            resources.Update(decal.decalMaterialCB, &input->material, sizeof(input->material));
        }
        else if (!input->materialParameters.empty()) {
            resources.Update(drawCall.constantBuffers[cb::MATERIAL], input->materialParameters.data(), input->materialParameters.size());
        }
        SubmitCounted(parts.visibility.core, out, drawCall);
    }
}
} // namespace

void DecalDepthCopyPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // デカール用の深度コピーが、シーンの深度 (Deferred なら G-buffer、そうでなければ HDR) の深度の面だけを読み、デカール用の深度へ書くことを、レンダーグラフへ宣言する。
    builder.Read(plan.layout.isDeferred ? resname::GBUFFER : resname::HDR, PassBuilder::Purpose::DEPTH_READ).Write(resname::DECAL_DEPTH);
}

void DecalDepthCopyPass::Run(PassResources&, const Inputs& in, RenderPassOutputs&)
{
    // デカール用に、シーンの深度を別のテクスチャへコピーするパス。デカールは深度を読みながら HDR へ描くので、同じ深度バッファーを読み書きしないようにコピーが要る。
    auto& r         = in.core.Commands();
    auto& resources = in.core.Resources();
    PassResources res = in.core.Res();

    r.SetRenderTarget(res.Target(resname::DECAL_DEPTH), resources);
    r.ClearDepth();
    if (!in.common.depthCopyShader.IsValid()) {
        return;
    }

    // 全画面三角形で、元の深度 (Deferred なら GBuffer、そうでなければ HDR の深度) を書き写す。
    renderer::DrawCall dc;
    dc.shader        = in.common.depthCopyShader;
    dc.pipelineState = in.common.defaultPSO;
    dc.vertexCount   = 3;
    dc.textures[srv::DEPTH]   = in.layout.isDeferred ? resources.RenderTargets().GetDepthTexture(res.Target(resname::GBUFFER))
                                      : resources.RenderTargets().GetDepthTexture(res.Target(resname::HDR));
    r.Submit(dc, resources);
}

FBZZ_DEFINE_PASS_WITH(DecalDepthCopyPass, FBZZ_GRAPHICS_API);

void DecalPass::Setup(PassBuilder& builder, const Inputs& in) const
{
    // デカールのパスが、デカール用の深度を読み、HDR バッファーを読み書き (重ねて描く) することを宣言する。
    builder.Read(resname::DECAL_DEPTH).ReadWrite(resname::HDR);
    // 受けるレイヤーを絞るデカール用のマスク (DECAL_MASK) は、このパスの中で描いて、このパスの中で読む一時資源。
    // 絞るデカールが 1 つも無ければマスクを描かない (ExecuteDecalPass の anyFiltered) ので、申告もしない (使わない描画先を切り替えない)。
    // ここでは描画を許すレイヤーや遮蔽で除く前の一覧を見る。描くときに絞るデカールが残らなくても、申告が多めになるだけで食い違いはしない。
    const auto& renderInputs = in.core.PassInputs().renderInputs;
    if (!renderInputs) {
        return;
    }
    const auto& decals = renderInputs->View().decals;
    const bool anyFiltered = std::any_of(decals.begin(), decals.end(),
        [](const RenderDecalInput& decal) { return decal.projection.receiverLayerMask != ~0u; });
    if (anyFiltered) {
        builder.Write(resname::DECAL_MASK);
    }
}

void DecalPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // パス実行の入口。実処理は ExecuteDecalPass に任せる。
    ExecuteDecalPass(in.Parts(), out);
}

FBZZ_DEFINE_PASS_WITH(DecalPass, FBZZ_GRAPHICS_API);
} // namespace fbzz::renderer
