/// @file    CustomPostProcessPass.cpp
/// @brief   ユーザーシェーダーのパス。HDR (Composite 前) と PostProcess (後) の 2 系統。
/// @author  Hasegawa Jin
/// @date    2026-06-18
///
/// @note PostProcess 段は最終画を作り直す直列チェーン (トーンマップ後の LDR) で、足した光は
/// @note 1 で頭打ちのため滲まず露出とも噛み合わない。HDR の段 (AfterOpaque/SceneHDR) は
/// @note トーンマップ前で、書いた値がそのままブルームと露出へ流れる。
/// @note 「置き換え」だけ 1 パス余計に掛かるのは描き先を読みながら書けないため (一度写して
/// @note 描き戻す)。加算は入力を読まないので 1 パスで済む。縮小・反復は途中経過を置く RT が
/// @note 要り、HDR 段の ping-pong 用 2 枚は借りられるが PostProcess 段はその 2 枚を入出力に
/// @note 使い切っていて 3 枚目が無いため HDR 段限定にする。
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Core/Logger/Logger.hpp>
namespace fbzz::renderer {
namespace {
constexpr int kMaxCustomIterations = 8;
constexpr int kMaxCustomDownscale = 8;
/// @name 共通の組み立て

/// @note b5 をカスタムパスの内容で埋める。段が変わっても «同じ名前で同じ意味» にする。
PostProcCB MakeCustomPostProcCB(const renderer::CustomPostProcessSettings& custom,
                                float time, uint32_t width, uint32_t height,
                                float uvScaleX, float uvScaleY, int iteration, int iterationCount)
{
    PostProcCB postData = MakeScreenPostProcCB(width, height);
    postData.time = time;
    postData.customIntensity = custom.intensity;
    postData.customBlend = custom.blend;
    for (int i = 0; i < 4; ++i) {
        postData.customParameters[i]  = custom.parameters[i];
        postData.customParameters2[i] = custom.parameters[i + 4];
    }
    postData.customPassInfo[0] = uvScaleX;
    postData.customPassInfo[1] = static_cast<float>(iteration);
    postData.customPassInfo[2] = static_cast<float>(iterationCount);
    // 縮小した RT の幅と高さは別々に切り捨てられるので、縦の倍率は横と一致しない。
    postData.customPassInfo[3] = uvScaleY;
    return postData;
}

/// @brief 速度バッファが今回のビューで更新済みかどうか。
/// @note 速度の生成より前に走る段 (HDR のカスタム効果) は速度を申告しないので、未更新として扱う。グラフの外では申告の有無を問わず値を読む。
bool IsVelocityWritten(RenderPassContext& ctx)
{
    if (ctx.passResources && !ctx.passResources->IsBlackboardDeclared(bbkey::VELOCITY_WRITTEN.name)) {
        return false;
    }
    return ctx.Res().Blackboard(bbkey::VELOCITY_WRITTEN);
}

/// @brief 宣言された追加入力だけを束ねる。
/// @note 全部を無条件に渡さないのは、Velocity/GBuffer が有効なフレームにしか存在しない
/// @note リソースで、無条件束縛は「たまたま動いていた」依存を生むため。宣言させれば足りない
/// @note ものが設定から読み取れる。
/// @note HDR の段では深度を渡さない。その段の描き先は hdrRT で深度は描画先として束縛済み
/// @note のため、同じリソースを同時に SRV で読めない (API が黙って外し「読めているつもりで
/// @note 全部 0」という壊れ方をする)。遮蔽判定が要るならマスク側 (ObjectMaskPass) で済ませる。
void BindDeclaredInputs(renderer::DrawCall& dc, RenderPassContext& ctx,
                        uint32_t inputs, bool allowDepth)
{
    auto& h = ctx.handles;
    auto& resources = ctx.resources;

    if ((inputs & renderer::CUSTOM_PASS_INPUT_OBJECT_MASK) != 0u
        && ctx.objectMaskEnabled && ctx.Res().Target(resname::OBJECT_MASK).IsValid()) {
        dc.textures[srv::MASK_COLOR] = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::OBJECT_MASK), 0);
        if (allowDepth) {
            dc.textures[srv::MASK_DEPTH] = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::OBJECT_MASK));
        }
    }
    if ((inputs & renderer::CUSTOM_PASS_INPUT_SCENE_DEPTH) != 0u && allowDepth) {
        dc.textures[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
    }
    if ((inputs & renderer::CUSTOM_PASS_INPUT_SSAO) != 0u && ctx.Res().Texture(resname::SSAO).IsValid()) {
        dc.textures[srv::SSAO] = ctx.Res().Texture(resname::SSAO);
    }
    if ((inputs & renderer::CUSTOM_PASS_INPUT_BLOOM) != 0u && ctx.Res().Texture(resname::BLOOM).IsValid()) {
        dc.textures[srv::BLOOM] = ctx.Res().Texture(resname::BLOOM);
    }
    if ((inputs & renderer::CUSTOM_PASS_INPUT_VELOCITY) != 0u && IsVelocityWritten(ctx) && ctx.Res().Target(resname::VELOCITY).IsValid()) {
        dc.textures[srv::CUSTOM_VELOCITY] = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::VELOCITY), 0);
    }
    if ((inputs & renderer::CUSTOM_PASS_INPUT_NORMAL) != 0u && ctx.Res().Target(resname::GBUFFER).IsValid()) {
        dc.textures[srv::CUSTOM_NORMAL] = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::GBUFFER), 1);
    }
}

/// @note blendMode ごとの全画面 PSO。深度は常に切る (全画面三角形に深度の意味が無い)。
renderer::ResourceHandle<renderer::PipelineStateTag> CustomPassPSO(
    const RenderPassContext& ctx, renderer::BlendMode blend)
{
    if (blend == renderer::BlendMode::OPAQUE_BLEND) {
        return ctx.handles.postprocPSO;
    }

    auto& states = ctx.resources.Lifetime().AcquireOwnedSystem<PostProcessResources>().customPassPSO;
    const auto slot = static_cast<std::size_t>(blend);
    if (slot >= 4) {
        return ctx.handles.postprocPSO;
    }
    if (!ctx.resources.Get(states[slot])) {
        states[slot] = ctx.resources.Pipelines().Create(
            { renderer::RasterizerMode::SOLID, blend, renderer::DepthMode::DEPTH_OFF });
    }
    return states[slot];
}

using ResolvedCustomPass = RenderCustomPostInput;
ResolvedCustomPass ResolveCustomPass(const RenderPassContext& ctx, uint32_t index)
{
    if (!ctx.renderInputs || index >= ctx.renderInputs->View().customPost.size()) {
        return {};
    }
    return ctx.renderInputs->View().customPost[index];
}
void BindMaterial(DrawCall& dc, const ResolvedCustomPass& input, ResourceManager& resources)
{
    dc.constantBuffers[cb::MATERIAL] = input.paramsBuffer;
    if (input.paramsBuffer.IsValid() && !input.parameters.empty()) {
        resources.Update(input.paramsBuffer, input.parameters.data(), input.parameters.size());
    }
    for (size_t i = 0; i < input.textures.size(); ++i) {
        dc.textures[i] = input.textures[i];
    }
}
}
void RequestCustomPostProcessPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx,
    ResourceHandle<RenderTargetTag> hdr, std::span<const uint32_t> hdrEffectIndices,
    std::span<const uint32_t> postProcessIndices)
{
    const auto& h = ctx.handles;
    const auto& effects = ctx.settings.postProcess.customEffects;
    const auto add = [&sink](ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state,
                             ResourceHandle<RenderTargetTag> target) {
        PipelineRequest request;
        request.shader = shader;
        request.pipelineState = state;
        request.target = target;
        sink.Add(request);
    };

    // HDR 段。ExecuteCustomHdrPass の分岐 (置き換え・縮小) ごとに、描画先と PSO の組み合わせが変わる。
    for (const uint32_t index : hdrEffectIndices) {
        if (index >= effects.size()) {
            continue;
        }
        const ResolvedCustomPass resolved = ResolveCustomPass(ctx, index);
        if (!resolved.IsValid()) {
            continue;
        }
        const bool replaces = resolved.blendMode == renderer::BlendMode::OPAQUE_BLEND;
        const bool reduced = effects[index].downscale > 1;
        const auto scratchA = h.customPostProcessRT[0];
        const auto scratchB = h.customPostProcessRT[1];
        // Execute が資源の不足で描かない組み合わせは要求しない (無効なハンドルはバックバッファを意味してしまう)。
        if ((replaces || reduced) && (!scratchA.IsValid() || !h.copyColorShader.IsValid())) {
            continue;
        }
        if (reduced && (!scratchB.IsValid() || !h.customComposeShader.IsValid())) {
            continue;
        }
        if (!reduced) {
            if (replaces) {
                add(h.copyColorShader, h.postprocPSO, scratchA);
            }
            add(resolved.shader, CustomPassPSO(ctx, resolved.blendMode), hdr);
            continue;
        }
        add(h.copyColorShader, h.postprocPSO, scratchA);
        add(resolved.shader, h.postprocPSO, scratchA);
        add(resolved.shader, h.postprocPSO, scratchB);
        add(h.customComposeShader, CustomPassPSO(ctx, resolved.blendMode), hdr);
    }

    // LDR 段。描画先は中間の 2 枚かチェーンの出力で、位置で決まるので 3 つとも要求する。
    for (const uint32_t index : postProcessIndices) {
        if (index >= effects.size()) {
            continue;
        }
        const ResolvedCustomPass resolved = ResolveCustomPass(ctx, index);
        if (!resolved.IsValid()) {
            continue;
        }
        for (const auto intermediate : h.customPostProcessRT) {
            if (intermediate.IsValid()) {
                add(resolved.shader, h.postprocPSO, intermediate);
            }
        }
        add(resolved.shader, h.postprocPSO, ctx.chainOutputRT);
    }
}

void ExecuteCustomPostProcessPass(RenderPassContext& ctx, uint32_t customIndex, uint32_t outputIndex)
{
    auto& h = ctx.handles;
    const auto& pp = ctx.settings.postProcess;
    if (customIndex >= pp.customEffects.size()) {
        return;
    }

    const auto& custom = pp.customEffects[customIndex];
    const ResolvedCustomPass resolved = ResolveCustomPass(ctx, customIndex);
    if (!resolved.IsValid()) {
        // シェーダーも .mat も解決できない要求は、今までここで黙って捨てていた。
        // 症状が «その効果だけ何も起きない» なので、パス名を名指しで出す。
        static std::string sLastUnresolved;
        if (sLastUnresolved != custom.name) {
            sLastUnresolved = custom.name;
            FBZZ_LOG_WARN("CustomPostProcess: '%s' のシェーダーを解決できません "
                          "(shaderPath='%s' materialPath='%s')",
                          custom.name.c_str(), custom.shaderPath.c_str(),
                          custom.materialPath.c_str());
        }
        return;
    }

    const bool needsIntermediate = outputIndex < 2;
    if (needsIntermediate && !h.customPostProcessRT[outputIndex].IsValid()) {
        return;
    }

    auto& r = ctx.renderer;
    auto& resources = ctx.resources;
    r.SetRenderTarget(needsIntermediate ? h.customPostProcessRT[outputIndex] : ctx.chainOutputRT, resources);

    // 縮小も反復もこの段では効かない (理由はファイル冒頭を参照)。uvScale は常に 1。
    const PostProcCB postData = MakeCustomPostProcCB(custom, ctx.time, ctx.width, ctx.height, 1.0f, 1.0f, 0, 1);
    resources.Update(h.postprocCB, &postData, sizeof(PostProcCB));

    renderer::DrawCall customDC;
    customDC.shader = resolved.shader;
    customDC.pipelineState = h.postprocPSO;
    customDC.vertexCount = 3;
    customDC.constantBuffers[cb::POSTPROC] = h.postprocCB;
    customDC.textures[srv::POST_COLOR] = h.postProcessInput.IsValid()
        ? h.postProcessInput
        : resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::LDR), 0);
    BindMaterial(customDC, resolved, resources);
    BindDeclaredInputs(customDC, ctx, custom.inputs, true);
    r.Submit(customDC, resources);

    if (needsIntermediate) {
        h.postProcessInput = resources.RenderTargets().GetColorTexture(h.customPostProcessRT[outputIndex], 0);
        h.fxaaInput = h.postProcessInput;
    }
}

void ExecuteCustomHdrPass(RenderPassContext& ctx, uint32_t customIndex)
{
    auto& h = ctx.handles;
    const auto& pp = ctx.settings.postProcess;
    if (customIndex >= pp.customEffects.size() || !ctx.Res().Target(resname::HDR).IsValid()) {
        return;
    }

    const auto& custom = pp.customEffects[customIndex];
    const ResolvedCustomPass resolved = ResolveCustomPass(ctx, customIndex);
    if (!resolved.IsValid()) {
        return;
    }

    auto& r = ctx.renderer;
    auto& resources = ctx.resources;

    const bool replaces   = resolved.blendMode == renderer::BlendMode::OPAQUE_BLEND;
    const int  iterations = std::clamp(custom.iterations, 1, kMaxCustomIterations);
    const int  downscale  = std::clamp(custom.downscale, 1, kMaxCustomDownscale);
    const bool reduced    = downscale > 1;

    // 専用の RT を作らずポストプロセスの ping-pong 枠を借りるのは、全 RenderTarget が
    // RGBA16F (`DX11RenderTarget::Init`) で LDR チェーン用の枠がそのまま HDR の受け皿に
    // なり、あちらの使用は Composite より後で毎回全画面を書き直すため踏んだ中身が誰にも
    // 読まれないから。専用に 2 枚持つと使わないプロジェクトでも全解像度分の VRAM を払う。
    const auto scratchA = h.customPostProcessRT[0];
    const auto scratchB = h.customPostProcessRT[1];
    const bool needsScratch = replaces || reduced;
    if (needsScratch && (!scratchA.IsValid() || !h.copyColorShader.IsValid())) {
        return;
    }
    if (reduced && (!scratchB.IsValid() || !h.customComposeShader.IsValid())) {
        return;
    }

    const uint32_t reducedW = (std::max)(1u, ctx.width  / static_cast<uint32_t>(downscale));
    const uint32_t reducedH = (std::max)(1u, ctx.height / static_cast<uint32_t>(downscale));
    // 倍率は «縮小後の画素数 / 実寸の画素数» で縦横別に出す。1/downscale だと割り切れない解像度で
    // 有効範囲の外 (クリアした 0) まで読み、右端と下端が暗くなる。
    const float    uvScaleX = static_cast<float>(reducedW) / static_cast<float>((std::max)(ctx.width, 1u));
    const float    uvScaleY = static_cast<float>(reducedH) / static_cast<float>((std::max)(ctx.height, 1u));

    const auto drawCopy = [&](renderer::ResourceHandle<renderer::TextureTag> source) {
        renderer::DrawCall copyDC;
        copyDC.shader = h.copyColorShader;
        copyDC.pipelineState = h.postprocPSO;
        copyDC.vertexCount = 3;
        copyDC.textures[srv::POST_COLOR] = source;
        r.Submit(copyDC, resources);
    };

    if (!reduced) {
        for (int i = 0; i < iterations; ++i) {
            const PostProcCB postData =
                MakeCustomPostProcCB(custom, ctx.time, ctx.width, ctx.height, 1.0f, 1.0f, i, iterations);
            resources.Update(h.postprocCB, &postData, sizeof(PostProcCB));

            // 置き換えるなら «今の HDR» を退避してから描き戻す。
            if (replaces) {
                r.SetRenderTarget(scratchA, resources);
                drawCopy(resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::HDR), 0));
            }

            r.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
            renderer::DrawCall dc;
            dc.shader = resolved.shader;
            dc.pipelineState = CustomPassPSO(ctx, resolved.blendMode);
            dc.vertexCount = 3;
            dc.constantBuffers[cb::POSTPROC] = h.postprocCB;
            if (replaces) {
                dc.textures[srv::POST_COLOR] = resources.RenderTargets().GetColorTexture(scratchA, 0);
            }
            BindMaterial(dc, resolved, resources);
            BindDeclaredInputs(dc, ctx, custom.inputs, false);
            r.Submit(dc, resources);
        }
        return;
    }

    // 縮小して走る。入力を縮小コピー → 反復 → 実寸へ拡大合成。縮小側を先に消すのは、
    // 加算合成で書かれていない画素は「足さない」でなければならず、前フレームの残りが
    // 入っているとその分がそのまま光ってしまうため。
    r.SetRenderTarget(scratchA, resources);
    r.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
    r.SetRenderTarget(scratchB, resources);
    r.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });

    {
        // 入力の縮小コピー。UV は 0..1 のまま全画面を読み、小さいビューポートへ書く。
        const PostProcCB postData =
            MakeCustomPostProcCB(custom, ctx.time, reducedW, reducedH, uvScaleX, uvScaleY, 0, iterations);
        resources.Update(h.postprocCB, &postData, sizeof(PostProcCB));
        r.SetRenderTarget(scratchA, resources);
        r.SetViewport(0, 0, reducedW, reducedH);
        drawCopy(resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::HDR), 0));
    }

    auto source = scratchA;
    for (int i = 0; i < iterations; ++i) {
        const auto target = (source == scratchA) ? scratchB : scratchA;
        const PostProcCB postData =
            MakeCustomPostProcCB(custom, ctx.time, reducedW, reducedH, uvScaleX, uvScaleY, i, iterations);
        resources.Update(h.postprocCB, &postData, sizeof(PostProcCB));

        r.SetRenderTarget(target, resources);
        r.SetViewport(0, 0, reducedW, reducedH);

        renderer::DrawCall dc;
        dc.shader = resolved.shader;
        // 縮小側は必ず置き換えで書く。加算するかどうかは最後の合成で決まる。
        dc.pipelineState = h.postprocPSO;
        dc.vertexCount = 3;
        dc.constantBuffers[cb::POSTPROC] = h.postprocCB;
        dc.textures[srv::POST_COLOR] = resources.RenderTargets().GetColorTexture(source, 0);
        BindMaterial(dc, resolved, resources);
        BindDeclaredInputs(dc, ctx, custom.inputs, false);
        r.Submit(dc, resources);

        source = target;
    }

    // 実寸へ戻す。ここで初めて blendMode が効く (加算ならこの 1 枚を足す)。
    r.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    renderer::DrawCall composeDC;
    composeDC.shader = h.customComposeShader;
    composeDC.pipelineState = CustomPassPSO(ctx, resolved.blendMode);
    composeDC.vertexCount = 3;
    composeDC.constantBuffers[cb::POSTPROC] = h.postprocCB;
    composeDC.textures[srv::POST_COLOR] = resources.RenderTargets().GetColorTexture(source, 0);
    r.Submit(composeDC, resources);
}

}
