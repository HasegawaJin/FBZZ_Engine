/// @file    ForwardShadingBindings.hpp
/// @brief   前方描画のピクセルシェーダーへ共通のシェーディング資源を束縛する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
namespace fbzz::renderer {
/// @brief マテリアルを前方描画するピクセルシェーダーへ、共通のシェーディング資源を束縛する。
/// @note 束縛対象: ライト供給元 (b9/t29、t30 は Clustered のみ) は Legacy 以外の全経路、Spot/Point のシャドウアトラスと Cookie (b12/t28/t31) は供給経路によらず常に、画面空間 AO と接触影 (t23/t24) は GBuffer が用意できているときだけ。
/// @note DX11 は PSSetShaderResources、DX12 はピクセル SRV テーブルへ別々に渡すが、DrawCall に詰める契約は共通なので、この関数で各描画パスの束縛漏れを防ぐ。
/// @note Forward/Deferred は Linear、Forward+/Deferred+ は Clustered。同じ t29 を読むため絵は一致し、違いはクラスタで絞るかどうかだけ。Legacy は統合配列を用意できない経路で b3 を読む。
/// @note シャドウ束縛は Legacy の早期 return より前に置く。Legacy でも Spot/Point の影と Cookie は効かせたいため (スロット番号は b12 の legacyPunctualSlots から引く)。
/// @note forceLinearLights: メインビューのクラスタリストはメインカメラの視錐台で作るため、別視点のパスが読むとタイル座標も Z スライスも対応が取れず画面の別の場所のライトを拾う。そうしたパスは統合配列を全数走査する Linear へ落とす (カリングは効かないが顔ぶれは必ず正しい)。
/// @note 毎フレーム撮る鏡などの面撮影は、Linear を束縛した後で、撮影のカメラで振り分けたリストへ差し替える (BindProbeCaptureLightingResources)。
inline void BindForwardShadingResources(renderer::DrawCall& drawCall, const GeometryDrawParts& parts,
                                        bool forceLinearLights = false)
{
    const ViewCore& core = parts.visibility.core;
    const RenderViewResources& view = parts.view;
    const RenderEnvironmentState& environment = parts.environment;
    const RenderScreenSpaceState& screenSpace = parts.screenSpace;
    const auto& shadow = core.Owner<ShadowResources>();
    const auto& cluster = core.Owner<ClusterLightResources>();
    const bool mediumActive = IsWaterMediumActive(parts.visibility.water, parts.access);
    const auto mediumAtlas = mediumActive && view.waterMediumAtlasRT.IsValid()
        ? core.Resources().RenderTargets().GetColorTexture(view.waterMediumAtlasRT, 0)
        : renderer::ResourceHandle<renderer::TextureTag>{};
    if (mediumActive && view.waterMedium.table.IsValid() && mediumAtlas.IsValid()) {
        drawCall.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = view.waterMedium.table;
        drawCall.textures[srv::WATER_MEDIUM_ATLAS] = mediumAtlas;
    } else {
        drawCall.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = {};
        drawCall.textures[srv::WATER_MEDIUM_ATLAS] = {};
    }

    // t23 / t24: 画面空間 AO と接触影。Deferred は DeferredLighting が全画面でまとめて適用できるが Forward には合流点が無いため、各マテリアルが自分の画素で引く。
    // Deferred の中の半透明・エフェクトは DeferredLighting を通らないためここでも同じ遮蔽が要る。DeferredLighting 本体は自前で t9/t24 を宣言し共有ヘッダーをコンパイル時に外しているため二重適用にはならない。
    // Deferred の不透明の Forward は自分の深度が遮蔽の入力に無いので、RecordDeferredForwardOpaque が白 (遮蔽なし) を入れて渡す。
    if (screenSpace.screenAoTexture.IsValid()) {
        drawCall.textures[srv::SCREEN_AO] = screenSpace.screenAoTexture;
    }
    if (screenSpace.screenContactShadowTexture.IsValid()) {
        drawCall.textures[srv::CONTACT_SHADOW] = screenSpace.screenContactShadowTexture;
    }
    // t22 / t21: Light Probe Volume の SH (内側 / 外側)。引くかどうかは b8 の probeVolumes[i].intensity が決める。
    if (environment.lightProbeSH[0].IsValid()) {
        drawCall.textures[srv::LIGHT_PROBE_SH] = environment.lightProbeSH[0];
    }
    if (environment.lightProbeSH[1].IsValid()) {
        drawCall.textures[srv::LIGHT_PROBE_SH_OUTER] = environment.lightProbeSH[1];
    }
    drawCall.indirectReadTextures = { environment.lightProbeVisibility[0], environment.lightProbeVisibility[1] };

    if (!forceLinearLights && shadow.punctualShadowCB.IsValid()) {
        // b12
        drawCall.constantBuffers[cb::PUNCTUAL_SHADOW] = shadow.punctualShadowCB;
        drawCall.textures[srv::PUNCTUAL_SHADOW] =
            // t28
            core.Resources().RenderTargets().GetDepthTexture(core.Res().Target(resname::PUNCTUAL_SHADOW_MAP));
        drawCall.textures[srv::LIGHT_COOKIE] =
            // t31
            core.Resources().RenderTargets().GetColorTexture(core.Res().Target(resname::LIGHT_COOKIE_ATLAS), 0);
    }

    const ClusterLightMode clusterLightMode = core.PassInputs().Lighting().clusterLightMode;
    if (clusterLightMode == ClusterLightMode::Legacy) {
        return;
    }

    if (forceLinearLights) {
        drawCall.constantBuffers[cb::CLUSTER] = cluster.clusterLinearCB;
        drawCall.psBuffers[PixelBufferIndex(srv::PUNCTUAL_LIGHTS)]       = view.punctualLightBuffer;
        // t30 は束縛しない。Linear では読まれない
        return;
    }

    drawCall.constantBuffers[cb::CLUSTER] = cluster.clusterCB;
    drawCall.psBuffers[PixelBufferIndex(srv::PUNCTUAL_LIGHTS)]       = view.punctualLightBuffer;
    if (UsesClusterLightIndices(clusterLightMode)) {
        drawCall.psBuffers[PixelBufferIndex(srv::CLUSTER_INDICES)]   = cluster.clusterIndexBuffer;
    }
}
}
