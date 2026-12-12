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
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include "PostProcessGraphPasses.hpp"
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Core/Logger/Logger.hpp>
#include <mutex>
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
/// @param[in] resources 実行中のパスの申告済みの資源。
/// @note 速度の生成より前に走る段 (HDR のカスタム効果) は速度を申告しないので、未更新として扱う。
bool IsVelocityWritten(const PassResources& resources)
{
    // 今回のビューで速度バッファ (画素ごとの動きの量) が書かれているかを返す。書かれていない速度を読むと古い絵や 0 を読むので、使う前に確かめる。
    if (!resources.IsBlackboardDeclared(bbkey::VELOCITY_WRITTEN.name)) {
        return false;
    }
    return resources.Blackboard(bbkey::VELOCITY_WRITTEN);
}

/// @brief 宣言された追加入力だけを束ねる。
/// @note 全部を無条件に渡さないのは、Velocity/GBuffer が有効なフレームにしか存在しない
/// @note リソースで、無条件束縛は「たまたま動いていた」依存を生むため。宣言させれば足りない
/// @note ものが設定から読み取れる。
/// @note HDR の段では深度を渡さない。その段の描き先は hdrRT で深度は描画先として束縛済み
/// @note のため、同じリソースを同時に SRV で読めない (API が黙って外し「読めているつもりで
/// @note 全部 0」という壊れ方をする)。遮蔽判定が要るならマスク側 (ObjectMaskPass) で済ませる。
void BindDeclaredInputs(renderer::DrawCall& dc, const CustomEffectInputs& in, const PassResources& passResources,
                        uint32_t inputs, bool allowDepth)
{
    // カスタム効果が「使う」と宣言した追加の入力テクスチャ (物体マスク・深度・SSAO・ブルーム・速度・法線) だけを、描画命令へ結び付ける。
    // allowDepth は深度を渡してよいかの指定 (HDR 段では描画先が深度を持つので false)。
    auto& resources = in.core.Resources();

    // 宣言されたビットごとに、対応するテクスチャが実際にあるときだけ結び付ける (ビット演算 & で「この入力を使うか」を調べている)。
    if ((inputs & renderer::CUSTOM_PASS_INPUT_OBJECT_MASK) != 0u
        && in.selection.objectMaskEnabled && passResources.Target(resname::OBJECT_MASK).IsValid()) {
        dc.textures[srv::MASK_COLOR] = resources.RenderTargets().GetColorTexture(passResources.Target(resname::OBJECT_MASK), 0);
        if (allowDepth) {
            dc.textures[srv::MASK_DEPTH] = resources.RenderTargets().GetDepthTexture(passResources.Target(resname::OBJECT_MASK));
        }
    }
    if ((inputs & renderer::CUSTOM_PASS_INPUT_SCENE_DEPTH) != 0u && allowDepth) {
        dc.textures[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(passResources.Target(resname::HDR));
    }
    if ((inputs & renderer::CUSTOM_PASS_INPUT_SSAO) != 0u && passResources.Texture(resname::SSAO).IsValid()) {
        dc.textures[srv::SSAO] = passResources.Texture(resname::SSAO);
    }
    if ((inputs & renderer::CUSTOM_PASS_INPUT_BLOOM) != 0u && passResources.Texture(resname::BLOOM).IsValid()) {
        dc.textures[srv::BLOOM] = passResources.Texture(resname::BLOOM);
    }
    if ((inputs & renderer::CUSTOM_PASS_INPUT_VELOCITY) != 0u && IsVelocityWritten(passResources)
        && passResources.Target(resname::VELOCITY).IsValid()) {
        dc.textures[srv::CUSTOM_VELOCITY] = resources.RenderTargets().GetColorTexture(passResources.Target(resname::VELOCITY), 0);
    }
    if ((inputs & renderer::CUSTOM_PASS_INPUT_NORMAL) != 0u && passResources.Target(resname::GBUFFER).IsValid()) {
        dc.textures[srv::CUSTOM_NORMAL] = resources.RenderTargets().GetColorTexture(passResources.Target(resname::GBUFFER), 1);
    }
}

/// @note blendMode ごとの全画面 PSO。深度は常に切る (全画面三角形に深度の意味が無い)。
renderer::ResourceHandle<renderer::PipelineStateTag> CustomPassPSO(const CustomEffectInputs& in, renderer::BlendMode blend)
{
    // カスタム効果が使う PSO (描画設定のまとまり) を、ブレンド方式ごとに返す。
    // 置き換え (OPAQUE) は共通の PSO を使い、加算などは初めて使うときに作って保存しておく (2 回目以降は作り直さない)。
    if (IsOpaqueBlend(blend)) {
        return in.common.postprocPSO;
    }

    // 作った PSO は持ち主 (PostProcessResources) の表に置く。部品は読むだけの参照なので、書き込みは資源の管理器から持ち主を引いて行う。
    auto& resources = in.core.Resources();
    auto& states = resources.Lifetime().AcquireOwnedSystem<PostProcessResources>().customPassPSO;
    // ブレンド方式の番号を保存先の配列の添字にする。範囲外なら共通の PSO を返して安全側に倒す。
    const auto slot = static_cast<std::size_t>(blend);
    if (slot >= 4) {
        return in.common.postprocPSO;
    }
    // まだ作っていない (または解放された) ブレンド方式の PSO をここで作る。深度は使わない全画面描画用。
    if (!resources.Get(states[slot])) {
        states[slot] = resources.Pipelines().Create(
            { renderer::RasterizerMode::SOLID, blend, renderer::DepthMode::DEPTH_OFF });
    }
    return states[slot];
}

using ResolvedCustomPass = RenderCustomPostInput;
ResolvedCustomPass ResolveCustomPass(const ViewCore& core, uint32_t index)
{
    // 番号からカスタム効果の入力 (シェーダー・材質のパラメーター・テクスチャ) をビューの描画入力から取り出す。範囲外なら空の値を返す。
    const auto& renderInputs = core.PassInputs().renderInputs;
    if (!renderInputs || index >= renderInputs->View().customPost.size()) {
        return {};
    }
    return renderInputs->View().customPost[index];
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

/// @brief カスタム効果 1 つぶんのパスが、何を読み何を書くか。
struct CustomColorAccess {
    GraphTargetId input; ///< 読む色。
    GraphTargetId output; ///< 書く色。
    bool readsObjectMask = false; ///< 物体マスクを読むか。
    bool readsVelocity = false; ///< 速度の更新済み印を読むか。
    bool chainsPostProcessInput = false; ///< LDR の鎖 (後段の入力) に繋ぐか。
    bool usesScratch = false; ///< 中間の作業用ターゲット (CustomPostProcess0/1) を使う可能性があるか。HDR の効果は置き換えや縮小の指定で使う。
    bool readsSceneDepth = false; ///< LDR 効果が HDR 描画先の深度を参照するか。
};

/// @brief カスタム効果 1 つぶんのパスの、読む資源と書く資源をグラフへ申告する。
/// @param[in,out] builder 申告の書き込み先。
/// @param[in] access 何を読み何を書くか。
/// @note 物体マスクや速度を読む効果は、それらの生成が済んだあとに実行されるよう、読む資源として申告する。
void DeclareCustomColorAccess(PassBuilder& builder, const CustomColorAccess& access)
{
    builder.Read(access.input);
    if (access.readsSceneDepth) {
        builder.Read(resname::HDR, PassBuilder::Purpose::DEPTH_READ);
    }
    if (access.readsObjectMask) {
        builder.Read(resname::OBJECT_MASK);
    }
    if (access.readsVelocity) {
        // 速度の生成より後に走る段だけが、更新済みかどうかを読める。書き手が居ないビューでも計画は通す。
        builder.ReadBlackboardIfWritten(bbkey::VELOCITY_WRITTEN);
    }
    if (access.chainsPostProcessInput) {
        // LDR の効果は、直前の結果を読んで、自分の結果を後段へ公開する。登録順に並ぶので、LDR の鎖と同じ順序になる。
        builder.ReadWriteBlackboard(bbkey::POST_PROCESS_INPUT);
        builder.WriteBlackboard(bbkey::FXAA_INPUT);
    }
    if (access.usesScratch) {
        // 作業用ターゲットは一時資源。使うと申告しないと、効果の途中でメモリを他へ譲ってしまう。
        for (const auto scratch : resname::CUSTOM_POST_TARGETS) {
            builder.Write(scratch);
        }
    }
    builder.Write(access.output);
}
}

void CustomPostProcessPass::Setup(PassBuilder& builder, const Inputs& in) const
{
    // LDR の効果は、直前の結果を読み、物体マスク (描くビューだけ)・速度・宣言した深度を読む。作業用ターゲットは鎖の入出力として ID で申告済み。
    const auto& effects = in.postProcess.customEffects;
    const bool readsSceneDepth = m_effectIndex < effects.size()
        && (effects[m_effectIndex].inputs & CUSTOM_PASS_INPUT_SCENE_DEPTH) != 0u;
    DeclareCustomColorAccess(builder, {m_input, m_output, in.selection.objectMaskEnabled, true, true, false, readsSceneDepth});
}

void CustomPostProcessPass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    // LDR 段 (トーンマップ後の画像) のカスタム効果を 1 つ実行する。
    // 画面にどう効くか: 利用者が書いたシェーダーが、直前までの画像を読んで新しい画像を作る (例: 色のスタイル化、輪郭線)。
    // 読むもの: 直前のポストプロセス結果 (ブラックボードの POST_PROCESS_INPUT) と、効果が宣言した追加入力。書くもの: 中間の作業用テクスチャ、またはチェーンの出力。
    // 呼ばれる時期: ポストプロセスのチェーンの中で、設定された順に 1 つずつ。作業用の番号が 0・1 なら中間の 2 枚を交互に使い、それ以外は最終出力へ書く。
    const auto& post = in.postProcessResources;
    const auto& pp = in.postProcess;
    if (m_effectIndex >= pp.customEffects.size()) {
        return;
    }

    // 設定と、解決済みの入力 (シェーダー・材質) を取り出す。
    const auto& custom = pp.customEffects[m_effectIndex];
    const ResolvedCustomPass resolved = ResolveCustomPass(in.core, m_effectIndex);
    if (!resolved.IsValid()) {
        // シェーダーも .mat も解決できない要求は、今までここで黙って捨てていた。
        // 症状が «その効果だけ何も起きない» なので、パス名を名指しで出す。
        // 前回警告した名前の記録。ビューが別スレッドで走ることがあるので mutex で守る (警告の重複を避けるだけの診断状態)。
        static std::mutex lastUnresolvedMutex;
        static std::string sLastUnresolved;
        bool firstReport = false;
        {
            const std::lock_guard<std::mutex> lock(lastUnresolvedMutex);
            firstReport = sLastUnresolved != custom.name;
            if (firstReport) {
                sLastUnresolved = custom.name;
            }
        }
        if (firstReport) {
            FBZZ_LOG_WARN("CustomPostProcess: cannot resolve the shader for '%s' "
                          "(shaderPath='%s' materialPath='%s')",
                          custom.name.c_str(), custom.shaderPath.c_str(),
                          custom.materialPath.c_str());
        }
        return;
    }

    // 中間の作業用テクスチャへ書く場合は、それが用意されているか確かめる。
    const bool needsIntermediate = m_outputSlot < resname::CUSTOM_POST_TARGETS.size();
    // 中間の作業用ターゲット (CustomPostProcess0/1) は、グラフの一時資源として論理名から引く。
    const auto intermediate = needsIntermediate ? resources.Target(resname::CUSTOM_POST_TARGETS[m_outputSlot])
                                                : renderer::ResourceHandle<renderer::RenderTargetTag>{};
    if (needsIntermediate && !intermediate.IsValid()) {
        return;
    }

    auto& r = in.core.Commands();
    auto& resourceManager = in.core.Resources();
    const RenderViewLayout& layout = in.core.Layout();
    // 描画先を切り替える。中間なら作業用テクスチャ、最終ならチェーンの出力。
    r.SetRenderTarget(needsIntermediate ? intermediate : layout.chainOutputRT, resourceManager);

    // 縮小も反復もこの段では効かない (理由はファイル冒頭を参照)。uvScale は常に 1。
    // 設定値から定数を作って書き込む。
    const PostProcCB postData = MakeCustomPostProcCB(custom, {in.core.PassInputs().time, layout.width, layout.height, 1.0f, 1.0f, 0, 1});
    resourceManager.Update(post.postprocCB, &postData, sizeof(PostProcCB));

    // 全画面三角形 (頂点 3 つ) を描く。利用者のシェーダーが直前の画像 (POST_COLOR) を読み、材質のパラメーターと宣言した追加入力を使って新しい画像を作る。
    renderer::DrawCall customDC;
    customDC.shader = resolved.shader;
    customDC.pipelineState = in.common.postprocPSO;
    customDC.vertexCount = 3;
    customDC.constantBuffers[cb::POSTPROC] = post.postprocCB;
    const auto previousResult = resources.Blackboard(bbkey::POST_PROCESS_INPUT);
    customDC.textures[srv::POST_COLOR] = previousResult.IsValid()
        ? previousResult
        : resourceManager.RenderTargets().GetColorTexture(resources.Target(resname::LDR), 0);
    BindMaterial(customDC, resolved, resourceManager);
    BindDeclaredInputs(customDC, in, resources, custom.inputs, true);
    r.Submit(customDC, resourceManager);

    // 中間に書いた場合は、それを次の効果の入力として公開する。
    if (needsIntermediate) {
        const auto latest = resourceManager.RenderTargets().GetColorTexture(intermediate, 0);
        resources.Blackboard(bbkey::POST_PROCESS_INPUT) = latest;
        resources.Blackboard(bbkey::FXAA_INPUT) = latest;
    }
}

namespace {

/// @brief HDR 段のカスタム効果 1 つを描くのに必要な、決定済みの入力。
struct HdrCustomPassParams {
    const CustomEffectInputs& in; ///< パスの部品 (描画命令・資源・設定)。
    const PassResources& resources; ///< 実行中のパスの申告済みの資源 (HDR・作業用・追加入力を名前で引く)。
    const renderer::CustomPostProcessSettings& custom; ///< 描く効果の設定。
    const ResolvedCustomPass& resolved; ///< 解決済みのシェーダーと材質。
    renderer::ResourceHandle<renderer::RenderTargetTag> scratchA; ///< 作業用テクスチャ 1 枚目 (退避・縮小コピーの先)。
    renderer::ResourceHandle<renderer::RenderTargetTag> scratchB; ///< 作業用テクスチャ 2 枚目 (縮小反復の相手)。
    int iterations = 1; ///< 反復の回数 (上限と下限で挟み済み)。
    bool replaces = false; ///< 置き換え (OPAQUE ブレンド) かどうか。
};

// 色をそのままコピーする全画面描画を送る (退避や縮小コピーに使う)。描画先は呼び出し側が先に設定しておく。
void SubmitColorCopy(const CustomEffectInputs& in, renderer::ResourceHandle<renderer::TextureTag> source)
{
    renderer::DrawCall copyDC;
    copyDC.shader = in.common.copyColorShader;
    copyDC.pipelineState = in.common.postprocPSO;
    copyDC.vertexCount = 3;
    copyDC.textures[srv::POST_COLOR] = source;
    in.core.Commands().Submit(copyDC, in.core.Resources());
}

// 縮小しない場合: 反復の回数ぶん、実寸の HDR へ直接描く。置き換えのときは、反復ごとに今の HDR を作業用へ退避してから描き戻す。
void ExecuteHdrPassFullSize(const HdrCustomPassParams& p)
{
    const CustomEffectInputs& in = p.in;
    const auto& post = in.postProcessResources;
    const RenderViewLayout& layout = in.core.Layout();
    const float time = in.core.PassInputs().time;
    auto& r = in.core.Commands();
    auto& resources = in.core.Resources();
    const auto hdr = p.resources.Target(resname::HDR);
    for (int i = 0; i < p.iterations; ++i) {
        const PostProcCB postData =
            MakeCustomPostProcCB(p.custom, {time, layout.width, layout.height, 1.0f, 1.0f, i, p.iterations});
        resources.Update(post.postprocCB, &postData, sizeof(PostProcCB));

        // 置き換えのときは、今の HDR を作業用テクスチャへコピーして退避し、それを読みながら HDR へ書き戻す (同じテクスチャを読みながら書けないため)。
        // 置き換えるなら «今の HDR» を退避してから描き戻す。
        if (p.replaces) {
            r.SetRenderTarget(p.scratchA, resources);
            SubmitColorCopy(in, resources.RenderTargets().GetColorTexture(hdr, 0));
        }

        r.SetRenderTarget(hdr, resources);
        renderer::DrawCall dc;
        dc.shader = p.resolved.shader;
        dc.pipelineState = CustomPassPSO(in, p.resolved.blendMode);
        dc.vertexCount = 3;
        dc.constantBuffers[cb::POSTPROC] = post.postprocCB;
        if (p.replaces) {
            dc.textures[srv::POST_COLOR] = resources.RenderTargets().GetColorTexture(p.scratchA, 0);
        }
        BindMaterial(dc, p.resolved, resources);
        BindDeclaredInputs(dc, in, p.resources, p.custom.inputs, false);
        r.Submit(dc, resources);
    }
}

// 縮小する場合: 作業用 2 枚を透明な黒で消してから、(1) 縮小コピー、(2) 縮小した画像で反復、(3) 実寸へ拡大合成、の順に行う。
void ExecuteHdrPassReduced(const HdrCustomPassParams& p, int downscale)
{
    const CustomEffectInputs& in = p.in;
    const auto& post = in.postProcessResources;
    const auto& common = in.common;
    const RenderViewLayout& layout = in.core.Layout();
    const float time = in.core.PassInputs().time;
    auto& r = in.core.Commands();
    auto& resources = in.core.Resources();
    const auto hdr = p.resources.Target(resname::HDR);
    const auto scratchA = p.scratchA;
    const auto scratchB = p.scratchB;
    const int iterations = p.iterations;

    // 縮小後の大きさ (最小 1)。
    const uint32_t reducedW = (std::max)(1u, layout.width  / static_cast<uint32_t>(downscale));
    const uint32_t reducedH = (std::max)(1u, layout.height / static_cast<uint32_t>(downscale));
    // 倍率は «縮小後の画素数 / 実寸の画素数» で縦横別に出す。1/downscale だと割り切れない解像度で
    // 有効範囲の外 (クリアした 0) まで読み、右端と下端が暗くなる。
    // 縮小後の有効範囲の割合 (縮小した画素数 / 実寸の画素数)。縦横を別々に出す。
    const float    uvScaleX = static_cast<float>(reducedW) / static_cast<float>((std::max)(layout.width, 1u));
    const float    uvScaleY = static_cast<float>(reducedH) / static_cast<float>((std::max)(layout.height, 1u));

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
            MakeCustomPostProcCB(p.custom, {time, reducedW, reducedH, uvScaleX, uvScaleY, 0, iterations});
        resources.Update(post.postprocCB, &postData, sizeof(PostProcCB));
        r.SetRenderTarget(scratchA, resources);
        r.SetViewport(0, 0, reducedW, reducedH);
        SubmitColorCopy(in, resources.RenderTargets().GetColorTexture(hdr, 0));
    }

    // (2) 反復。毎回、前の結果 (source) を読み、もう片方 (target) へ書く。2 枚を交互に使う。
    auto source = scratchA;
    for (int i = 0; i < iterations; ++i) {
        const auto target = (source == scratchA) ? scratchB : scratchA;
        const PostProcCB postData =
            MakeCustomPostProcCB(p.custom, {time, reducedW, reducedH, uvScaleX, uvScaleY, i, iterations});
        resources.Update(post.postprocCB, &postData, sizeof(PostProcCB));

        r.SetRenderTarget(target, resources);
        r.SetViewport(0, 0, reducedW, reducedH);

        renderer::DrawCall dc;
        dc.shader = p.resolved.shader;
        // 縮小側は必ず置き換えで書く。加算するかどうかは最後の合成で決まる。
        dc.pipelineState = common.postprocPSO;
        dc.vertexCount = 3;
        dc.constantBuffers[cb::POSTPROC] = post.postprocCB;
        dc.textures[srv::POST_COLOR] = resources.RenderTargets().GetColorTexture(source, 0);
        BindMaterial(dc, p.resolved, resources);
        BindDeclaredInputs(dc, in, p.resources, p.custom.inputs, false);
        r.Submit(dc, resources);

        source = target;
    }

    // (3) 実寸の HDR へ拡大して合成する。ここで初めて blendMode が効く。
    // 実寸へ戻す。ここで初めて blendMode が効く (加算ならこの 1 枚を足す)。
    r.SetRenderTarget(hdr, resources);
    renderer::DrawCall composeDC;
    composeDC.shader = post.customComposeShader;
    composeDC.pipelineState = CustomPassPSO(in, p.resolved.blendMode);
    composeDC.vertexCount = 3;
    composeDC.constantBuffers[cb::POSTPROC] = post.postprocCB;
    composeDC.textures[srv::POST_COLOR] = resources.RenderTargets().GetColorTexture(source, 0);
    r.Submit(composeDC, resources);
}

} // namespace

void CustomHdrPass::Setup(PassBuilder& builder, const Inputs& in) const
{
    // HDR の効果は HDR を読み書きし、物体マスクを描くビューではマスクの生成の後に走る。
    // 置き換えや縮小で作業用ターゲット (CustomPostProcess0/1) を使う可能性があるので、使うと申告して途中でメモリを他へ譲らせない。
    DeclareCustomColorAccess(builder, {resname::HDR, resname::HDR, in.selection.objectMaskEnabled, false, false, true, false});
}

void CustomHdrPass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    // HDR 段 (トーンマップより前) のカスタム効果を 1 つ実行する。書いた値はそのままブルームや露出に流れる。
    // 画面にどう効くか: 光る・歪むなどの効果を HDR のまま作れるので、明るい値がブルームへ自然に影響する。
    // 読むもの: HDR 画像、効果が宣言した追加入力。書くもの: HDR 画像。
    // 3 つの流れがある: (1) 加算: 入力を読まずに 1 パスで足す、(2) 置き換え: 今の HDR を作業用へ退避してから描き戻す、(3) 縮小: 小さくして反復し、実寸へ拡大合成する。
    const auto& pp = in.postProcess;
    if (m_effectIndex >= pp.customEffects.size() || !resources.Target(resname::HDR).IsValid()) {
        return;
    }

    const auto& custom = pp.customEffects[m_effectIndex];
    const ResolvedCustomPass resolved = ResolveCustomPass(in.core, m_effectIndex);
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
    const auto scratchA = resources.Target(resname::CUSTOM_POST_TARGETS[0]);
    const auto scratchB = resources.Target(resname::CUSTOM_POST_TARGETS[1]);
    const bool needsScratch = replaces || reduced;
    if (needsScratch && (!scratchA.IsValid() || !in.common.copyColorShader.IsValid())) {
        return;
    }
    if (reduced && (!scratchB.IsValid() || !in.postProcessResources.customComposeShader.IsValid())) {
        return;
    }

    const HdrCustomPassParams params{in, resources, custom, resolved, scratchA, scratchB, iterations, replaces};
    if (!reduced) {
        ExecuteHdrPassFullSize(params);
        return;
    }
    ExecuteHdrPassReduced(params, downscale);
}

FBZZ_DEFINE_PASS_WITH(CustomHdrPass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(CustomPostProcessPass, FBZZ_GRAPHICS_API);

}
