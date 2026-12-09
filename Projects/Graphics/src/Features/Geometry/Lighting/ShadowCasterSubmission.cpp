/// @file    ShadowCasterSubmission.cpp
/// @brief   収集済みの影 caster を、メッシュ・切り抜き・スキン・メッシュレットの別で DrawCall へ組み立てて提出する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 切り抜き・風のある材質の影が使う GPU 資源 (MaskedShadowResources) もここで作る。
#include "ShadowCaster.hpp"
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "../RenderScenePassHelpers.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include "Graphics/RHI/Commands/DrawCall.hpp"
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <span>
#include <vector>

namespace fbzz::renderer::shadow_detail {

void MaskedShadowResources::CreateResources(ResourceManager& resources)
{
    // 切り抜き (アルファ) や風のある材質の影に使うシェーダーと定数バッファーを作る。
    // シェーダーは、通常・インスタンス描画・スキンメッシュの 3 種類。
    constexpr std::array<const char*,3> paths{"Assets/Shaders/Pipeline/Shadow/AlphaShadow.hlsl",
        "Assets/Shaders/Pipeline/Shadow/AlphaShadowInstanced.hlsl","Assets/Shaders/Pipeline/Shadow/AlphaShadowSkinned.hlsl"};
    for (size_t i=0; i<3; ++i) {
        shaders[i]=resources.Shaders().Load(paths[i]);
    }
    // 材質の値 (GBuffer 用のパラメーター) を渡す定数バッファー。サイズは 96 バイト。
    material=resources.Buffers().CreateConstant(96);
}

void MaskedShadowResources::ReleaseResources(ResourceManager& resources)
{
    // 作った定数バッファーを解放し、記録していた直前の材質の内容も捨てる。
    resources.Release(material);
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    shaders={};
    material={};
    lastMaterial={};
    hasMaterial=false;
}

MaskedShadowResources& MaskedShadows(ResourceManager& resources)
{
    // ResourceManager ごとに 1 つ持つ切り抜き影用の資源を取り出す。無ければ作られる。
    return resources.Lifetime().AcquireOwnedSystem<MaskedShadowResources>();
}

/// @note b1 は 1 本を使い回すため更新と Submit は交互に行う。同一オブジェクトの連続 submesh は
/// @note world が同じなので InstanceBatcher が載せ直しを省く。
/// @note 方向光の動的な不透明メッシュ以外は、収集時の深度順を使う。
void EmitShadowCasters(RenderPassContext& ctx,
                       const std::vector<ShadowCaster>& casters,
                       int viewIndex, bool punctual,
                       const math::Matrix4& viewProjection, uint32_t viewportSize,
                       ShadowCasterFilter filter,
                       std::span<const DirectionalShadowBatchEntry> directionalBatchOrder)
{
    // 集めた影 caster を、1 つの影のビュー (カスケード 1 枚、またはライトの 1 面) へ描く命令にして提出する関数。影の描画パスの中で、ビューごとに呼ばれる。
    // 定数バッファー b1 (物体ごとの値) は 1 本を使い回すので、更新と提出を交互に行う。
    auto& h = ctx.handles;

    // このビューを表すビット。caster が持つマスクとこのビットの AND で、この影ビューに映るかを調べる。
    const uint32_t viewBit = 1u << viewIndex;
    // メッシュシェーダー描画 (メッシュレット) で、クラスターを間引くための視点情報。
    const MeshletClusterView clusterView{viewProjection, viewportSize, viewportSize};

    // 変種を渡すのは静的メッシュ用のシェーダーで描く caster だけ。VS スキニングへ落ちた
    // caster は shader が違うので prototype が一致せず、束ねられずに 1 件ずつ出る。
    // この影ビューの視錐台。インスタンス描画で、見えない物体を除くのに使う。
    const auto gpuFrustum = math::Frustum::FromViewProjection(viewProjection);
    auto& masked=MaskedShadows(ctx.resources);
    // インスタンス描画のまとめ役 (InstanceBatcher) を 2 つ作る。1 つは切り抜き材質用、もう 1 つは通常の材質用。
    // 同じメッシュと材質の描画を束ね、1 回の命令で複数個を描けるようにする。GPU インスタンシングの設定が無効なら、インスタンス用シェーダーは渡さない。
    InstanceBatcher maskedBatch(ctx,masked.shaders[0],ctx.settings.gpuInstancing ? masked.shaders[1] : ResourceHandle<ShaderTag>{},true,&gpuFrustum);
    InstanceBatcher batcher(ctx, h.shadowShader,
                            ctx.settings.gpuInstancing
                                ? h.shadowInstancedShader
                                : renderer::ResourceHandle<renderer::ShaderTag>{},
                            true, &gpuFrustum);

    auto nextBatch = directionalBatchOrder.begin();
    // caster を 1 つずつ見て、このビューに映るものだけ描く。
    for (const auto& casterSlot : casters) {
        // 方向光 (カスケード) か点光源かで、見るマスクを切り替える。ビットが立っていなければ、このビューには映らない。
        const uint32_t mask = punctual ? casterSlot.punctualMask : casterSlot.cascadeMask;
        if ((mask & viewBit) == 0) {
            continue;
        }
        const bool cacheable = punctual ? casterSlot.punctualCache : casterSlot.staticCache;
        // フィルターが静的キャッシュ用 (STATIC_ONLY) か動的のみ用かで、キャッシュ対象かどうかが合わない caster は飛ばす。キャッシュする影と毎フレーム描く影を別パスで描き分けるため。
        if (filter != ShadowCasterFilter::ALL && (filter == ShadowCasterFilter::STATIC_ONLY) != cacheable) {
            continue;
        }

        // アルファや風などを持つ形状の位置は維持し、差し替え可能な位置だけをこのタイルの順序で埋める。
        // まとめて描ける caster は、事前に作った並び順 (directionalBatchOrder) で取り出す。同じキーの caster が隣り合い、束ねやすくなる。
        // まとめられない caster は元の位置のまま。
        const auto* orderedCaster = &casterSlot;
        if (!directionalBatchOrder.empty() && casterSlot.directionalBatchable) {
            const auto next = std::find_if(nextBatch, directionalBatchOrder.end(), [&](const auto& entry) {
                return (casters[entry.casterIndex].cascadeMask & viewBit) != 0;
            });
            assert(next != directionalBatchOrder.end());
            orderedCaster = &casters[next->casterIndex];
            nextBatch = next + 1;
        }
        const auto& caster = *orderedCaster;

        // 物体ごとの定数 (ワールド行列・LOD ディザ・GPU 骨の有無とオフセット) を作る。
        PerObjectCB objData{};
        objData.world          = caster.world;
        objData.objectParams.x = caster.lodDither;
        objData.objectParams.z = caster.gpuBones.current.IsValid() ? 1.0f : 0.0f;
        objData.objectParams.w = static_cast<float>(caster.gpuBones.currentOffset);

        // ここから 1 件ぶんの描画命令 (DrawCall) を組み立てる。頂点・インデックス・シェーダー・PSO (描画設定の一式) などを設定する。
        renderer::DrawCall dc;
        dc.vertexBuffer       = caster.vertexBuffer;
        dc.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = caster.gpuBones.current;
        // スキンメッシュは、準備済みのスキニング結果を束縛する。結果が使えなければ描けないので飛ばす。
        if (caster.skinned && caster.item && !BindPreparedSkinningOutput(*caster.item, dc)) {
            continue;
        }
        // 変形済みの頂点バッファーがあり、頂点シェーダーのスキニングも使わない場合は、変形の元になる頂点バッファーを指定する。
        if (caster.skinned && caster.item && caster.item->Geometry().deformedVertexBuffer.IsValid()
            && !caster.skinningCB.IsValid()) {
            dc.deformationSource = caster.item->Geometry().skinningVertexBuffer;
        }
        dc.indexBuffer        = caster.indexBuffer;
        dc.indexCount         = caster.indexCount;
        dc.shader             = caster.shader;
        dc.pipelineState      = h.defaultPSO;
        dc.constantBuffers[cb::CAMERA] = h.frameCB;
        // アルファ切り抜き、または風で揺れる材質かを調べる。この 2 つは通常の深度のみの描画ができず、材質専用の処理が要る (maskedSurface)。
        const bool alpha = caster.item && caster.item->material.alphaCutoff > 0.0f;
        const float windStrength = caster.item ? ReadShadowWindStrength(caster.item->material) : 0.0f;
        const bool maskedSurface = alpha || windStrength > 0.0f;
        // 風の材質には、風の動きを表す定数を渡す。
        if (windStrength > 0.0f) {
            dc.constantBuffers[cb::POSTPROC] = MeshletWindFrame(ctx);
        }
        if (caster.item) {
            const auto& material = caster.item->material;
            // 通常の影 PS は LOD 遷移時の画素破棄だけを行う。
            // 色を出さず深度だけを描ける条件か。切り抜きではない・スキンではない・LOD ディザ中ではない・CPU 描画モードのとき。
            const bool depthOnly = !maskedSurface && !caster.skinned && caster.lodDither == 0.0f
                && ctx.settings.geometryDrawMode == GeometryDrawMode::CPU;
            if (depthOnly) {
                dc.pipelineState = GetOrCreateOpaqueShadowPSO(ctx.resources, material.doubleSided,
                    material.depthBias, material.depthBiasSlope);
            } else {
                dc.pipelineState = GetOrCreateMaterialPSO(ctx.resources, BlendMode::OPAQUE_BLEND,
                    material.doubleSided, material.depthBias, material.depthBiasSlope, false);
            }
        }
        // 切り抜き・風の材質の描画準備。通常の束ねを先に提出 (Flush) してから、切り抜き用シェーダーに切り替える。
        if (maskedSurface) {
            batcher.Flush();
            const auto& material=caster.item->material;
            dc.shader=caster.skinningCB.IsValid() ? masked.shaders[2] : masked.shaders[0];
            if (!ctx.resources.Get(dc.shader) || !ctx.resources.Get(masked.material)) {
                continue;
            }
            // 材質の値が直前と違うときだけ、定数バッファーを更新する。更新前に、古い値の描画を提出して順序を守る。
            if (!masked.hasMaterial || masked.lastMaterial!=material.gbufferParams) {
                maskedBatch.Flush();
                ctx.resources.Update(masked.material,material.gbufferParams.data(),material.gbufferParams.size());
                masked.lastMaterial=material.gbufferParams;
                masked.hasMaterial=true;
            }
            dc.constantBuffers[cb::MATERIAL]=masked.material;
            for (size_t i=0; i<material.textures.size(); ++i) {
                dc.textures[i]=material.textures[i];
            }
        // 切り抜きではない caster が来たら、切り抜き側で溜まっている描画を先に提出する。
        } else {
            maskedBatch.Flush();
        }
        // 頂点シェーダー用のスキニング定数 (骨の行列) を渡す。
        if (caster.skinningCB.IsValid() && !caster.gpuBones.current.IsValid()) {
            dc.constantBuffers[cb::SKINNING] = caster.skinningCB;
        }
        // VS スキニングの caster は b1 の world も使うが、束ねないので従来どおり載る。
        // メッシュシェーダー描画のモードでは、メッシュレット (メッシュを小さな塊に分けたもの) として描く。準備できれば束ねの待ちを先に提出し、
        // 物体の定数を書いて専用の命令で描く。ここで描いたものは束ね (batcher) へは入れない。
        if (ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && caster.item) {
            renderer::DrawCall meshCall = dc;
            auto objectClusterView = clusterView;
            if (caster.skinned) {
                objectClusterView.skinDisplacement = caster.skinClusterDisplacement;
            }
            const auto meshPass = maskedSurface ? MeshletDrawPass::SHADOW_MASKED : MeshletDrawPass::SHADOW;
            if (TryPrepareMeshletDraw(ctx.resources, ctx.info, ctx.resourceOps, viewProjection, caster.world,
                meshPass, *caster.item, caster.skinned, meshCall, true, false,
                !caster.staticCache && caster.lodDither == 0.0f ? &objectClusterView : nullptr)) {
                batcher.Flush();
                maskedBatch.Flush();
                ctx.resources.Update(h.objectCB, &objData, sizeof(objData));
                meshCall.constantBuffers[cb::OBJECT] = h.objectCB;
                SubmitMeshletDraw(ctx, meshCall, meshPass);
                // バッチ側が覚えている物体定数 (b1) は、ここで上書きしたので無効にして、次に必ず書き直させる。
                batcher.InvalidateObjectConstants();
                maskedBatch.InvalidateObjectConstants();
                continue;
            }
        }
        // 通常の描画は、束ね (バッチ) へ追加する。実際の提出は Flush で行う。切り抜き材質は専用のバッチに入れる。
        if (maskedSurface) {
            maskedBatch.Add(dc,objData,caster.worldSphere);
        }
        else {
            batcher.Add(dc, objData, caster.worldSphere);
        }
    }
    // 最後に、溜まっている描画をすべて提出する。
    batcher.Flush();
    maskedBatch.Flush();
}

} // namespace fbzz::renderer::shadow_detail
