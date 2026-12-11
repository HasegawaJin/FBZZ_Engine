/// @file    ParticleDrawInternal.hpp
/// @brief   パーティクル描画パス群が共有する内部の描画補助 (束縛・PSO 選択・エミッター単位の描画) の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note Graphics の外へは公開しない。ParticlePass・ParticleReactivePass・ParticleOverdrawPass の実装だけが include する。
#pragma once
#include "ParticleDrawOrder.hpp"
#include <Graphics/Frame/Constants/ParticleConstantsCB.hpp>
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/View/Settings/ParticleSettings.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderParticleInput.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer::particle_draw {

/// @brief ビルボード 1 枚 (四角形) を構成する三角形の頂点数。
inline constexpr uint32_t BILLBOARD_TRIANGLE_VERTICES = 6u;

/// @brief 1 回の ExecuteParticlePass の間だけ使い回す作業領域。
struct ParticlePassScratch {
    /// @param[in,out] target 屈折元の HDR を退避する、このビューの描画先 (RenderViewResources::particleSceneColorRT)。
    /// @param[in] particleSettings 粒子の設定 (重なり表示の有無)。
    ParticlePassScratch(renderer::SizedRenderTarget& target, const ParticleSettings& particleSettings)
        : sceneColorTarget(target), settings(particleSettings) {}

    renderer::SizedRenderTarget& sceneColorTarget; ///< 屈折元の HDR を退避する描画先。パスの Inputs から借りる。
    const ParticleSettings& settings; ///< 粒子の設定。
    ParticleOrderScratch ordering; ///< 現ビューの描画順を求める作業領域。
    std::vector<ParticleVertex> vertices; ///< 現エミッターの頂点。GPU へ転送後は次のエミッターで再利用する。
    std::vector<ParticleBillboardInstance> instances; ///< 同じ順で板 1 枚を 1 レコードにまとめる書き込み先。
    ResourceHandle<TextureTag> sceneColor; ///< 歪みシェーダーへ渡す直近の HDR 退避画像。
    int recaptureCount = 0; ///< 最初の退避後に HDR を取り直した回数。
    bool selfShadowCleared = false; ///< このパスで自己影の密度 RT をクリアしたか。
};

/// @brief 光源・IBL・フロクセル霧・点光源の束縛を DrawCall へ足す。
/// @param[in,out] dc 束縛を足す描画呼び出し。
/// @param[in] emitter 材質の設定と six-way テクスチャを持つエミッター。
/// @param[in] parts ビューの部品の束。
void BindParticleLighting(DrawCall& dc, const RenderParticleInput& emitter, const GeometryDrawParts& parts);

/// @brief 色パスで使った束縛を、後続パスへ渡す記録の形で読み出す。
/// @param[in] emitter 束縛を持つエミッター。
[[nodiscard]] ParticleViewDraws::Bindings ReadParticleBindings(const RenderParticleInput& emitter);

/// @brief CPU ビルボードの描画呼び出しを、記録と同じ形で組み立てる。
/// @param[in] record 色パスが残した頂点またはインスタンスのバッファと粒子数。
/// @param[in] core カメラ定数と共有インデックスバッファの持ち主を引く、ビューの共通部分。
/// @param[in] shader 描画に使うシェーダー。
/// @param[in] pipelineState 描画に使う PSO。
[[nodiscard]] DrawCall MakeParticleBillboardDraw(const ParticleViewDraws::Billboard& record,
    const ViewCore& core, ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> pipelineState);

/// @brief GPU 粒子の描画呼び出しを、記録と同じ形で組み立てる (頂点バッファなし、SV_VertexID で展開)。
/// @param[in] record 色パスが残した粒子バッファ・ソート結果・粒子数。
/// @param[in] core カメラ定数の持ち主を引く、ビューの共通部分。
/// @param[in] shader 描画に使うシェーダー。
/// @param[in] pipelineState 描画に使う PSO。
[[nodiscard]] DrawCall MakeGpuParticleBillboardDraw(const ParticleViewDraws::Gpu& record,
    const ViewCore& core, ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> pipelineState);

/// @brief 色パス専用の束縛 (材質定数・影・屈折元・深度・光源) を足す。
/// @param[in,out] draw 束縛を足す描画呼び出し。
/// @param[in] emitter 材質定数とテクスチャを持つエミッター。
/// @param[in] sceneColor 歪みシェーダーへ渡す HDR 退避画像。
/// @param[in] parts ビューの部品の束。
void BindParticleColorInputs(DrawCall& draw, const RenderParticleInput& emitter,
    ResourceHandle<TextureTag> sceneColor, const GeometryDrawParts& parts);

/// @brief ブラックボードの粒子描画記録が、現在のビュー・フレーム・資源世代のものか。
/// @param[in] core 記録を読むビューの共通部分。
[[nodiscard]] bool HasCurrentParticleDraws(const ViewCore& core);

/// @brief blendMode から PSO を選ぶ。CPU/GPU 双方の描画経路で同じ判定を使う。
/// @param[in] emitter 材質の blendMode と distortion を持つエミッター。
/// @param[in] additivePSO 加算の PSO。
/// @param[in] alphaPSO アルファの PSO。歪みのときもこれを返す。
/// @param[in] premultipliedPSO 乗算済みアルファの PSO。
[[nodiscard]] ResourceHandle<PipelineStateTag> SelectParticlePSO(const RenderParticleInput& emitter,
    ResourceHandle<PipelineStateTag> additivePSO, ResourceHandle<PipelineStateTag> alphaPSO,
    ResourceHandle<PipelineStateTag> premultipliedPSO);

/// @brief 屈折元として HDR を退避用の RT へコピーする。
/// @param[in] parts ビューの部品の束。
/// @param[in,out] target コピー先 (画面と同じ大きさで用意する)。
/// @return 退避した画像。退避先やシェーダーが用意できなければ無効なハンドル。
ResourceHandle<TextureTag> CaptureParticleSceneColor(const GeometryDrawParts& parts, renderer::SizedRenderTarget& target);

/// @brief 屈折する材質のとき、回数の上限まで HDR を取り直す。
/// @param[in] emitter 屈折の有無を持つエミッター。
/// @param[in] parts ビューの部品の束。
/// @param[in,out] scratch 取り直し回数と退避画像を保持する作業領域。
void RecaptureDistortionSource(const RenderParticleInput& emitter, const GeometryDrawParts& parts, ParticlePassScratch& scratch);

/// @brief 自己影の密度 RT を、このパスで最初の 1 回だけクリアし、光源視点の CB を書く。
/// @param[in] parts ビューの部品の束。
/// @param[in,out] inoutClearedThisPass このパスでクリア済みなら true。クリアしたら true にする。
/// @return 自己影を描ける資源が揃っていれば true。
bool PrepareParticleSelfShadowTarget(const GeometryDrawParts& parts, bool& inoutClearedThisPass);

/// @brief 1 エミッターぶんの密度を光源側 RT へ積む。
/// @param[in] emitter 密度を積むエミッター。
/// @param[in] quadCount 描く四角形の数。
/// @param[in] vertexBuffer 色パスと同じ板の頂点バッファ。
/// @param[in] parts ビューの部品の束。
void AccumulateParticleSelfShadowDensity(const RenderParticleInput& emitter, int quadCount,
    ResourceHandle<BufferTag> vertexBuffer, const GeometryDrawParts& parts);

/// @brief 1 エミッターぶんの per-particle Trail を、連続した帯 (リボン) として描く。
/// @param[in] emitter 色・幅・テクスチャを持つエミッター。
/// @param[in] particles 描画順の粒子。
/// @param[in] parts ビューの部品の束。
void DrawParticleTrailRibbons(const RenderParticleInput& emitter, ParticleDrawRange particles, const GeometryDrawParts& parts, RenderPassOutputs& out);

/// @brief GPU エミッター 1 つを進め、必要なら描く。
/// @param[in] emitter 対象のエミッター。
/// @param[in] sceneColor 歪みシェーダーへ渡す HDR 退避画像。
/// @param[in] parts ビューの部品の束。
/// @param[in] drawVisible false なら粒子プールを進めるだけで描かない。
void TickGpuEmitter(const RenderParticleInput& emitter, ResourceHandle<TextureTag> sceneColor,
    const GeometryDrawParts& parts, RenderPassOutputs& out, bool drawVisible = true);

/// @brief CPU エミッター 1 つの板を組み、自己影・色パス・リボンの順に描く。
/// @param[in] emitter 対象のエミッター。
/// @param[in] parts ビューの部品の束。
/// @param[in,out] scratch 描画順・頂点の作業領域。
void DrawCpuParticleEmitter(const RenderParticleInput& emitter, const GeometryDrawParts& parts, RenderPassOutputs& out, ParticlePassScratch& scratch);

} // namespace fbzz::renderer::particle_draw
