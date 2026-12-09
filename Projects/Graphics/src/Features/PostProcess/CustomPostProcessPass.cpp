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
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Core/Logger/Logger.hpp>
namespace fbzz::renderer {
namespace {
/// 1 つのカスタム効果を繰り返し実行できる回数の上限。値が大きすぎて 1 フレームが極端に重くなるのを防ぐ。
constexpr int kMaxCustomIterations = 8;
/// 縮小倍率の上限。縮小しすぎると画素が 1 つ未満になり計算が壊れるのを防ぐ。
constexpr int kMaxCustomDownscale = 8;
/// @name 共通の組み立て

/// @brief カスタムパス 1 回ぶんの描画サイズと反復の情報。
struct CustomPassShape {
    float time = 0.0f; ///< 経過時間 [s]。
    uint32_t width = 0; ///< 描画先の幅 [px]。
    uint32_t height = 0; ///< 描画先の高さ [px]。
    float uvScaleX = 1.0f; ///< 縮小描画の有効範囲の横の UV 倍率。
    float uvScaleY = 1.0f; ///< 縮小描画の有効範囲の縦の UV 倍率。
    int iteration = 0; ///< 何回目の反復か (0 始まり)。
    int iterationCount = 1; ///< 反復の総数。
};

/// @note b5 をカスタムパスの内容で埋める。段が変わっても «同じ名前で同じ意味» にする。
PostProcCB MakeCustomPostProcCB(const renderer::CustomPostProcessSettings& custom, const CustomPassShape& shape)
{
    const auto& [time, width, height, uvScaleX, uvScaleY, iteration, iterationCount] = shape;
    // カスタム効果のシェーダーに渡す定数 (PostProcCB) を作る。強さ・ブレンド量・利用者のパラメーター 8 個・何回目の反復かの情報を詰める。
    // どの段 (HDR か LDR か) から呼んでも「同じ名前で同じ意味」の値になるよう、ここに集約している。
    // まず画面サイズ由来の値 (1 画素の大きさなど) を埋めて、そのうえにカスタム効果の値を重ねる。
    PostProcCB postData = MakeScreenPostProcCB(width, height);
    postData.time = time;
    postData.customIntensity = custom.intensity;
    postData.customBlend = custom.blend;
    // 利用者のパラメーター 8 個を、シェーダー側の 4 成分ベクトル 2 本に振り分ける。
    for (int i = 0; i < 4; ++i) {
        postData.customParameters[i]  = custom.parameters[i];
        postData.customParameters2[i] = custom.parameters[i + 4];
    }
    // customPassInfo にはパスの情報を詰める: UV の拡縮 (縮小描画の有効範囲)、反復の番号、反復の総数。
    postData.customPassInfo[0] = uvScaleX;
    postData.customPassInfo[1] = static_cast<float>(iteration);
    postData.customPassInfo[2] = static_cast<float>(iterationCount);
    // 縮小した RT の幅と高さは別々に切り捨てられるので、縦の倍率は横と一致しない。
    postData.customPassInfo[3] = uvScaleY;
    return postData;
}

/// @brief 速度バッファが今回のビューで更新済みかどうか。
/// @note 速度の生成より前に走る段 (HDR のカスタム効果) は速度を申告しないので、未更新として扱う。グラフの外では申告の有無を問わず値を読む。
bool IsVelocityWritten(const RenderViewInputs& ctx)
{
    // 今回のビューで速度バッファ (画素ごとの動きの量) が書かれているかを返す。書かれていない速度を読むと古い絵や 0 を読むので、使う前に確かめる。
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
void BindDeclaredInputs(renderer::DrawCall& dc, const RenderViewInputs& ctx,
                        uint32_t inputs, bool allowDepth)
{
    // カスタム効果が「使う」と宣言した追加の入力テクスチャ (物体マスク・深度・SSAO・ブルーム・速度・法線) だけを、描画命令へ結び付ける。
    // allowDepth は深度を渡してよいかの指定 (HDR 段では描画先が深度を持つので false)。
    auto& h = ctx.handles;
    auto& resources = ctx.resources;

    // 宣言されたビットごとに、対応するテクスチャが実際にあるときだけ結び付ける (ビット演算 & で「この入力を使うか」を調べている)。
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
    const RenderViewInputs& ctx, renderer::BlendMode blend)
{
    // カスタム効果が使う PSO (描画設定のまとまり) を、ブレンド方式ごとに返す。
    // 置き換え (OPAQUE) は共通の PSO を使い、加算などは初めて使うときに作って保存しておく (2 回目以降は作り直さない)。
    if (IsOpaqueBlend(blend)) {
        return ctx.handles.postprocPSO;
    }

    auto& states = ctx.resources.Lifetime().AcquireOwnedSystem<PostProcessResources>().customPassPSO;
    // ブレンド方式の番号を保存先の配列の添字にする。範囲外なら共通の PSO を返して安全側に倒す。
    const auto slot = static_cast<std::size_t>(blend);
    if (slot >= 4) {
        return ctx.handles.postprocPSO;
    }
    // まだ作っていない (または解放された) ブレンド方式の PSO をここで作る。深度は使わない全画面描画用。
    if (!ctx.resources.Get(states[slot])) {
        states[slot] = ctx.resources.Pipelines().Create(
            { renderer::RasterizerMode::SOLID, blend, renderer::DepthMode::DEPTH_OFF });
    }
    return states[slot];
}

using ResolvedCustomPass = RenderCustomPostInput;
ResolvedCustomPass ResolveCustomPass(const RenderViewInputs& ctx, uint32_t index)
{
    // 番号からカスタム効果の入力 (シェーダー・材質のパラメーター・テクスチャ) をビューの描画入力から取り出す。範囲外なら空の値を返す。
    if (!ctx.renderInputs || index >= ctx.renderInputs->View().customPost.size()) {
        return {};
    }
    return ctx.renderInputs->View().customPost[index];
}
void BindMaterial(DrawCall& dc, const ResolvedCustomPass& input, ResourceManager& resources)
{
    // カスタム効果の材質 (.mat) のパラメーターとテクスチャを、描画命令へ結び付ける。
    // パラメーターは定数バッファへ書き込み、テクスチャは順に番号を振って渡す。
    dc.constantBuffers[cb::MATERIAL] = input.paramsBuffer;
    if (input.paramsBuffer.IsValid() && !input.parameters.empty()) {
        resources.Update(input.paramsBuffer, input.parameters.data(), input.parameters.size());
    }
    for (size_t i = 0; i < input.textures.size(); ++i) {
        dc.textures[i] = input.textures[i];
    }
}
}
void RequestCustomPostProcessPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx,
    ResourceHandle<RenderTargetTag> hdr, std::span<const uint32_t> hdrEffectIndices,
    std::span<const uint32_t> postProcessIndices)
{
    // 描画の前に、カスタム効果が使う PSO と描画先の組み合わせを要求する。実際の描画 (ExecuteCustomHdrPass など) の分岐と同じ条件で作らないと、
    // 初回フレームで PSO が間に合わずに描けなくなるため、条件を揃えている。
    const auto& h = ctx.handles;
    const auto& effects = ctx.settings.postProcess.customEffects;
    // 要求を 1 件登録するラムダ。
    const auto add = [&sink](ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state,
                             ResourceHandle<RenderTargetTag> target) {
        PipelineRequest request;
        request.shader = shader;
        request.pipelineState = state;
        request.target = target;
        sink.Add(request);
    };

    // HDR 段 (トーンマップより前) の要求。分岐 (置き換え・縮小) ごとに、描画先と PSO の組み合わせが違う。
    // HDR 段。ExecuteCustomHdrPass の分岐 (置き換え・縮小) ごとに、描画先と PSO の組み合わせが変わる。
    for (const uint32_t index : hdrEffectIndices) {
        if (index >= effects.size()) {
            continue;
        }
        const ResolvedCustomPass resolved = ResolveCustomPass(ctx, index);
        // シェーダーを解決できないときは、効果が出ない原因を分かるように警告を 1 回だけ出す (同じ効果の警告を毎フレーム出さない)。
        if (!resolved.IsValid()) {
            continue;
        }
        const bool replaces = IsOpaqueBlend(resolved.blendMode);
        const bool reduced = effects[index].downscale > 1;
        // 作業用の描画先を借りる。専用のテクスチャを新しく持たず、LDR チェーン用の 2 枚を借りるので、使わないプロジェクトで VRAM が増えない。
        const auto scratchA = h.customPostProcessRT[0];
        const auto scratchB = h.customPostProcessRT[1];
        // Execute が資源の不足で描かない組み合わせは要求しない (無効なハンドルはバックバッファを意味してしまう)。
        if ((replaces || reduced) && (!scratchA.IsValid() || !h.copyColorShader.IsValid())) {
            continue;
        }
        if (reduced && (!scratchB.IsValid() || !h.customComposeShader.IsValid())) {
            continue;
        }
        // 縮小しない場合: 反復の回数ぶん、実寸の HDR へ直接描く。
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

    // LDR 段 (トーンマップ後) の要求。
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

void ExecuteCustomPostProcessPass(const RenderViewInputs& ctx, uint32_t customIndex, uint32_t outputIndex)
{
    // LDR 段 (トーンマップ後の画像) のカスタム効果を 1 つ実行する。
    // 画面にどう効くか: 利用者が書いたシェーダーが、直前までの画像を読んで新しい画像を作る (例: 色のスタイル化、輪郭線)。
    // 読むもの: 直前のポストプロセス結果 (ブラックボードの POST_PROCESS_INPUT) と、効果が宣言した追加入力。書くもの: 中間の作業用テクスチャ、またはチェーンの出力。
    // 呼ばれる時期: ポストプロセスのチェーンの中で、設定された順に 1 つずつ。outputIndex が 0・1 なら中間の 2 枚を交互に使い、それ以外は最終出力へ書く。
    auto& h = ctx.handles;
    const auto& pp = ctx.settings.postProcess;
    if (customIndex >= pp.customEffects.size()) {
        return;
    }

    // 設定と、解決済みの入力 (シェーダー・材質) を取り出す。
    const auto& custom = pp.customEffects[customIndex];
    const ResolvedCustomPass resolved = ResolveCustomPass(ctx, customIndex);
    if (!resolved.IsValid()) {
        // シェーダーも .mat も解決できない要求は、今までここで黙って捨てていた。
        // 症状が «その効果だけ何も起きない» なので、パス名を名指しで出す。
        static std::string sLastUnresolved;
        if (sLastUnresolved != custom.name) {
            sLastUnresolved = custom.name;
            FBZZ_LOG_WARN("CustomPostProcess: cannot resolve the shader for '%s' "
                          "(shaderPath='%s' materialPath='%s')",
                          custom.name.c_str(), custom.shaderPath.c_str(),
                          custom.materialPath.c_str());
        }
        return;
    }

    // 中間の作業用テクスチャへ書く場合は、それが用意されているか確かめる。
    const bool needsIntermediate = outputIndex < 2;
    if (needsIntermediate && !h.customPostProcessRT[outputIndex].IsValid()) {
        return;
    }

    auto& r = ctx.commands;
    auto& resources = ctx.resources;
    // 描画先を切り替える。中間なら作業用テクスチャ、最終ならチェーンの出力。
    r.SetRenderTarget(needsIntermediate ? h.customPostProcessRT[outputIndex] : ctx.chainOutputRT, resources);

    // 縮小も反復もこの段では効かない (理由はファイル冒頭を参照)。uvScale は常に 1。
    // 設定値から定数を作って書き込む。
    const PostProcCB postData = MakeCustomPostProcCB(custom, {ctx.time, ctx.width, ctx.height, 1.0f, 1.0f, 0, 1});
    resources.Update(h.postprocCB, &postData, sizeof(PostProcCB));

    // 全画面三角形 (頂点 3 つ) を描く。利用者のシェーダーが直前の画像 (POST_COLOR) を読み、材質のパラメーターと宣言した追加入力を使って新しい画像を作る。
    renderer::DrawCall customDC;
    customDC.shader = resolved.shader;
    customDC.pipelineState = h.postprocPSO;
    customDC.vertexCount = 3;
    customDC.constantBuffers[cb::POSTPROC] = h.postprocCB;
    const auto previousResult = ctx.Res().Blackboard(bbkey::POST_PROCESS_INPUT);
    customDC.textures[srv::POST_COLOR] = previousResult.IsValid()
        ? previousResult
        : resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::LDR), 0);
    BindMaterial(customDC, resolved, resources);
    BindDeclaredInputs(customDC, ctx, custom.inputs, true);
    r.Submit(customDC, resources);

    // 中間に書いた場合は、それを次の効果の入力として公開する。
    if (needsIntermediate) {
        const auto latest = resources.RenderTargets().GetColorTexture(h.customPostProcessRT[outputIndex], 0);
        ctx.Res().Blackboard(bbkey::POST_PROCESS_INPUT) = latest;
        ctx.Res().Blackboard(bbkey::FXAA_INPUT) = latest;
    }
}

namespace {

/// @brief HDR 段のカスタム効果 1 つを描くのに必要な、決定済みの入力。
struct HdrCustomPassParams {
    const RenderViewInputs& ctx; ///< ビューの入力 (描画命令・資源・ハンドル)。
    const renderer::CustomPostProcessSettings& custom; ///< 描く効果の設定。
    const ResolvedCustomPass& resolved; ///< 解決済みのシェーダーと材質。
    renderer::ResourceHandle<renderer::RenderTargetTag> scratchA; ///< 作業用テクスチャ 1 枚目 (退避・縮小コピーの先)。
    renderer::ResourceHandle<renderer::RenderTargetTag> scratchB; ///< 作業用テクスチャ 2 枚目 (縮小反復の相手)。
    int iterations = 1; ///< 反復の回数 (上限と下限で挟み済み)。
    bool replaces = false; ///< 置き換え (OPAQUE ブレンド) かどうか。
};

// 色をそのままコピーする全画面描画を送る (退避や縮小コピーに使う)。描画先は呼び出し側が先に設定しておく。
void SubmitColorCopy(const RenderViewInputs& ctx, renderer::ResourceHandle<renderer::TextureTag> source)
{
    renderer::DrawCall copyDC;
    copyDC.shader = ctx.handles.copyColorShader;
    copyDC.pipelineState = ctx.handles.postprocPSO;
    copyDC.vertexCount = 3;
    copyDC.textures[srv::POST_COLOR] = source;
    ctx.commands.Submit(copyDC, ctx.resources);
}

// 縮小しない場合: 反復の回数ぶん、実寸の HDR へ直接描く。置き換えのときは、反復ごとに今の HDR を作業用へ退避してから描き戻す。
void ExecuteHdrPassFullSize(const HdrCustomPassParams& p)
{
    const RenderViewInputs& ctx = p.ctx;
    auto& h = ctx.handles;
    auto& r = ctx.commands;
    auto& resources = ctx.resources;
    for (int i = 0; i < p.iterations; ++i) {
        const PostProcCB postData =
            MakeCustomPostProcCB(p.custom, {ctx.time, ctx.width, ctx.height, 1.0f, 1.0f, i, p.iterations});
        resources.Update(h.postprocCB, &postData, sizeof(PostProcCB));

        // 置き換えのときは、今の HDR を作業用テクスチャへコピーして退避し、それを読みながら HDR へ書き戻す (同じテクスチャを読みながら書けないため)。
        // 置き換えるなら «今の HDR» を退避してから描き戻す。
        if (p.replaces) {
            r.SetRenderTarget(p.scratchA, resources);
            SubmitColorCopy(ctx, resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::HDR), 0));
        }

        r.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
        renderer::DrawCall dc;
        dc.shader = p.resolved.shader;
        dc.pipelineState = CustomPassPSO(ctx, p.resolved.blendMode);
        dc.vertexCount = 3;
        dc.constantBuffers[cb::POSTPROC] = h.postprocCB;
        if (p.replaces) {
            dc.textures[srv::POST_COLOR] = resources.RenderTargets().GetColorTexture(p.scratchA, 0);
        }
        BindMaterial(dc, p.resolved, resources);
        BindDeclaredInputs(dc, ctx, p.custom.inputs, false);
        r.Submit(dc, resources);
    }
}

// 縮小する場合: 作業用 2 枚を透明な黒で消してから、(1) 縮小コピー、(2) 縮小した画像で反復、(3) 実寸へ拡大合成、の順に行う。
void ExecuteHdrPassReduced(const HdrCustomPassParams& p, int downscale)
{
    const RenderViewInputs& ctx = p.ctx;
    auto& h = ctx.handles;
    auto& r = ctx.commands;
    auto& resources = ctx.resources;
    const auto scratchA = p.scratchA;
    const auto scratchB = p.scratchB;
    const int iterations = p.iterations;

    // 縮小後の大きさ (最小 1)。
    const uint32_t reducedW = (std::max)(1u, ctx.width  / static_cast<uint32_t>(downscale));
    const uint32_t reducedH = (std::max)(1u, ctx.height / static_cast<uint32_t>(downscale));
    // 倍率は «縮小後の画素数 / 実寸の画素数» で縦横別に出す。1/downscale だと割り切れない解像度で
    // 有効範囲の外 (クリアした 0) まで読み、右端と下端が暗くなる。
    // 縮小後の有効範囲の割合 (縮小した画素数 / 実寸の画素数)。縦横を別々に出す。
    const float    uvScaleX = static_cast<float>(reducedW) / static_cast<float>((std::max)(ctx.width, 1u));
    const float    uvScaleY = static_cast<float>(reducedH) / static_cast<float>((std::max)(ctx.height, 1u));

    // 縮小して走る。入力を縮小コピー → 反復 → 実寸へ拡大合成。縮小側を先に消すのは、
    // 加算合成で書かれていない画素は「足さない」でなければならず、前フレームの残りが
    // 入っているとその分がそのまま光ってしまうため。
    r.SetRenderTarget(scratchA, resources);
    r.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
    r.SetRenderTarget(scratchB, resources);
    r.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });

    {
        // (1) 入力の縮小コピー。ビューポート (描画する範囲) を縮小後の大きさに設定し、全画面を読んで小さく書く。
        // 入力の縮小コピー。UV は 0..1 のまま全画面を読み、小さいビューポートへ書く。
        const PostProcCB postData =
            MakeCustomPostProcCB(p.custom, {ctx.time, reducedW, reducedH, uvScaleX, uvScaleY, 0, iterations});
        resources.Update(h.postprocCB, &postData, sizeof(PostProcCB));
        r.SetRenderTarget(scratchA, resources);
        r.SetViewport(0, 0, reducedW, reducedH);
        SubmitColorCopy(ctx, resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::HDR), 0));
    }

    // (2) 反復。毎回、前の結果 (source) を読み、もう片方 (target) へ書く。2 枚を交互に使う。
    auto source = scratchA;
    for (int i = 0; i < iterations; ++i) {
        const auto target = (source == scratchA) ? scratchB : scratchA;
        const PostProcCB postData =
            MakeCustomPostProcCB(p.custom, {ctx.time, reducedW, reducedH, uvScaleX, uvScaleY, i, iterations});
        resources.Update(h.postprocCB, &postData, sizeof(PostProcCB));

        r.SetRenderTarget(target, resources);
        r.SetViewport(0, 0, reducedW, reducedH);

        renderer::DrawCall dc;
        dc.shader = p.resolved.shader;
        // 縮小側は必ず置き換えで書く。加算するかどうかは最後の合成で決まる。
        dc.pipelineState = h.postprocPSO;
        dc.vertexCount = 3;
        dc.constantBuffers[cb::POSTPROC] = h.postprocCB;
        dc.textures[srv::POST_COLOR] = resources.RenderTargets().GetColorTexture(source, 0);
        BindMaterial(dc, p.resolved, resources);
        BindDeclaredInputs(dc, ctx, p.custom.inputs, false);
        r.Submit(dc, resources);

        source = target;
    }

    // (3) 実寸の HDR へ拡大して合成する。ここで初めて blendMode が効く。
    // 実寸へ戻す。ここで初めて blendMode が効く (加算ならこの 1 枚を足す)。
    r.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    renderer::DrawCall composeDC;
    composeDC.shader = h.customComposeShader;
    composeDC.pipelineState = CustomPassPSO(ctx, p.resolved.blendMode);
    composeDC.vertexCount = 3;
    composeDC.constantBuffers[cb::POSTPROC] = h.postprocCB;
    composeDC.textures[srv::POST_COLOR] = resources.RenderTargets().GetColorTexture(source, 0);
    r.Submit(composeDC, resources);
}

} // namespace

void ExecuteCustomHdrPass(const RenderViewInputs& ctx, uint32_t customIndex)
{
    // HDR 段 (トーンマップより前) のカスタム効果を 1 つ実行する。書いた値はそのままブルームや露出に流れる。
    // 画面にどう効くか: 光る・歪むなどの効果を HDR のまま作れるので、明るい値がブルームへ自然に影響する。
    // 読むもの: HDR 画像、効果が宣言した追加入力。書くもの: HDR 画像。
    // 3 つの流れがある: (1) 加算: 入力を読まずに 1 パスで足す、(2) 置き換え: 今の HDR を作業用へ退避してから描き戻す、(3) 縮小: 小さくして反復し、実寸へ拡大合成する。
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

    // 置き換え (OPAQUE ブレンド) か、反復回数、縮小倍率を決める。上限と下限で挟んで、極端な値でも壊れないようにする。
    const bool replaces   = IsOpaqueBlend(resolved.blendMode);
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

    const HdrCustomPassParams params{ctx, custom, resolved, scratchA, scratchB, iterations, replaces};
    if (!reduced) {
        ExecuteHdrPassFullSize(params);
        return;
    }
    ExecuteHdrPassReduced(params, downscale);
}

}
