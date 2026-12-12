/// @file    LightCookiePass.cpp
/// @brief   ライト Cookie の元テクスチャをアトラスのタイルへ焼き直す
/// @author  Hasegawa Jin
/// @date    2026-08-25
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Lighting/LightCookiePass.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>

#include "Graphics/RHI/Commands/DrawCall.hpp"
#include "Graphics/RHI/Resources/ResourceManager.hpp"
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace fbzz::renderer {

namespace {

/// @note スロットごとに前回焼いた内容。これと一致していればタイルはそのまま使える。
/// @note ShadowPass と同じく、レンダースレッド 1 本からしか触られない。
struct BakedCookie {
    std::string path;  ///< Cookie の元アセットのパス。
    ResourceHandle<TextureTag> texture;  ///< Cookie の元テクスチャ。
    bool srgb = false;  ///< 元テクスチャが sRGB か。
    float       rotationRad = 0.0f;  ///< 回転角 [rad]。
    bool        valid       = false;  ///< 焼き付けが有効か。
};
/// 前回焼いた内容の記録。スロット番号 (ライトに割り当てられた Cookie 番号) でそのまま引く。
std::array<BakedCookie, kMaxLightCookies> s_baked;

} // namespace

void ReleaseLightCookieCache()
{
    // Cookie の焼き付け記録をすべて消す。アトラスの中身を作り直す必要があるときに呼ばれる。
    // 記録を消すと、次の LightCookiePass::Run で全スロットが「未焼き」と見なされて焼き直される。
    for (auto& baked : s_baked) {
        baked = BakedCookie{};
    }
}

namespace {

/// @return このフレームで使う Cookie の数。配列の範囲外を読まないよう 0 から上限の間に丸める。
int ActiveCookieCount(const LightCookiePass::Inputs& in)
{
    return std::clamp(in.passInputs.Lighting().lightCookieViewCount, 0, kMaxLightCookies);
}

/// @return 前回焼いた内容 (`s_baked`) と違うスロットが 1 つでもあるか。
/// @note パス・テクスチャ・sRGB 指定のどれかが違う、または回転角が微小量 (1e-4 rad) を超えて違えば焼き直しが要る。
/// @note 回転角は float なので、== ではなく小さな許容差で比べて、誤差だけの違いで毎フレーム焼き直すのを防ぐ。
bool AnyCookieChanged(const LightCookiePass::Inputs& in, int count)
{
    const auto& lighting = in.passInputs.Lighting();
    for (int i = 0; i < count; ++i) {
        const LightCookieView& view = lighting.lightCookieViews[i];
        const BakedCookie& baked = s_baked[i];
        if (!baked.valid || baked.path != view.sourcePath || baked.texture != view.sourceTexture || baked.srgb != view.srgb
            || std::abs(baked.rotationRad - view.rotationRad) > 1.0e-4f) {
            return true;
        }
    }
    return false;
}

} // namespace

/// @note 前回焼いた内容 (`s_baked`) と一致するスロットは焼き直さない。ライトの追加・削除や
/// @note Inspector でのパス・回転変更だけが再焼き対象になる。
/// @note 焼き直さないフレームはパスをグラフへ載せない。アトラスを描画先へ切り替えず、読むパスの前の読み取りへの切り替えも出ない。
bool LightCookiePass::IsEnabled(const Inputs& in) const
{
    // Cookie を使うライトが無ければ、アトラスを触る必要が無い。
    const int count = ActiveCookieCount(in);
    if (count == 0) {
        return false;
    }
    // アトラス本体・転写用シェーダー・定数バッファー・PSO (描画設定の一式をまとめた GPU 用オブジェクト) のどれかが未作成なら描けない。
    if (!in.access.resourceRegistry.Target(resname::LIGHT_COOKIE_ATLAS).IsValid() || !in.shadow.cookieBlitShader.IsValid()
        || !in.shadow.cookieBlitCB.IsValid() || !in.common.postprocPSO.IsValid()) {
        return false;
    }
    // 全スロットが前回のままなら、アトラスはすでに正しい内容なので焼かない。
    return AnyCookieChanged(in, count);
}

void LightCookiePass::Run(PassResources&, const Inputs& in, RenderPassOutputs&)
{
    // ライト Cookie (ライトの前に置く模様入りのマスク画像) を、1 枚の大きなテクスチャ (アトラス) の小さな区画 (タイル) へ書き写すパス。
    // IsEnabled が «焼き直しが要る» と判断したフレームだけ呼ばれる。
    // コマンドリスト (GPU への命令を貯める窓口)・リソース管理・パスハンドルを短い名前で受ける。
    auto& renderer  = in.core.Commands();
    auto& resources = in.core.Resources();
    const auto& lighting = in.passInputs.Lighting();
    const PassResources passResources = in.core.Res();
    const int count = ActiveCookieCount(in);

    // 使わなくなったスロットの記録は捨てる。アトラスは下で全面を消すので、そのスロットのタイルの中身も無くなる。
    // 同じスロットが別の Cookie へ割り当て直されたとき、たまたま前回と同じパスでも「焼き直し済み」と誤判定しないため。
    // 焼かないフレームはアトラスの中身が変わらないので、記録も残してよい (記録があるスロットのタイルは、記録どおりの絵を持ち続ける)。
    for (int i = count; i < kMaxLightCookies; ++i) {
        s_baked[i] = BakedCookie{};
    }

    // 描画先 (レンダーターゲット) を Cookie アトラスに切り替える。これ以降の描画はアトラスへ書き込まれる。
    renderer.SetRenderTarget(passResources.Target(resname::LIGHT_COOKIE_ATLAS), resources);
    // クリアは白 (素通り)。Cookie は乗算マスクなので黒だとライトが完全に消える。
    // 焼けなかったタイルは「効かないだけ」に留める。
    renderer.Clear({ 1.0f, 1.0f, 1.0f, 1.0f });
    // クリアは全面へ 1 回。SetRenderTarget はビューポートを RT 全体へ戻すため、
    // タイルごとのビューポート設定は必ずこの後に行う。

    // ここから 1 スロットずつ、元画像をアトラスのタイルへ転写する。
    for (int i = 0; i < count; ++i) {
        const LightCookieView& view = lighting.lightCookieViews[i];
        // 元画像のパスが空なら、このスロットには Cookie が割り当てられていないので飛ばす。
        if (view.sourcePath.empty()) {
            continue;
        }

        // 焼いたアトラスが絵を持つので、元テクスチャは焼く瞬間だけ要る。利用権は使われなくなれば手放される。
        const auto sourceTex = view.sourceTexture;
        if (!sourceTex.IsValid()) {
            // ロードできなかったスロットは白のまま残し、次フレームで再挑戦させる。
            s_baked[i] = BakedCookie{};
            continue;
        }

        // ビューポート (描画を許す矩形範囲) を、このスロットのタイルの位置と大きさに絞る。こうすると全画面三角形がタイルの中だけを塗る。
        renderer.SetViewport(view.viewportX, view.viewportY,
                             kLightCookieTileSize, kLightCookieTileSize);

        // 転写シェーダーへ渡す値 (回転角と sRGB かどうか) を定数バッファーへ書き込む。
        // sRGB のテクスチャは、シェーダー内で線形の値へ変換してから書く必要があるためフラグを渡す。
        CookieBlitCB blitData{};
        blitData.cookieRotation = view.rotationRad;
        blitData.cookieSrgb     = view.srgb ? 1u : 0u;
        resources.Update(in.shadow.cookieBlitCB, &blitData, sizeof(CookieBlitCB));

        // 転写 1 回分の描画命令を組み立てる。転写用シェーダー・PSO・定数バッファー・元画像 (ALBEDO スロット) を指定する。
        renderer::DrawCall dc;
        dc.shader             = in.shadow.cookieBlitShader;
        dc.pipelineState      = in.common.postprocPSO;
        dc.constantBuffers[cb::MATERIAL] = in.shadow.cookieBlitCB;
        dc.textures[srv::ALBEDO]        = sourceTex;
        // 頂点バッファ無しの全画面三角形
        dc.vertexCount        = 3;
        // 描画命令をコマンドリストへ積む。頂点 3 つの三角形がタイルを覆い、元画像がタイルへコピーされる。
        renderer.Submit(dc, resources);

        // 焼けたので、今回の内容を記録する。次フレームに同じ要求なら焼き直しを省ける。
        s_baked[i].texture = view.sourceTexture;
        s_baked[i].srgb = view.srgb;
        s_baked[i].path        = view.sourcePath;
        s_baked[i].rotationRad = view.rotationRad;
        s_baked[i].valid       = true;
    }

    // 後続パスがビューポートを RT 全体だと仮定してよいよう、タイル絞りを解除する。
    renderer.SetViewport(0, 0, kLightCookieAtlasWidth, kLightCookieAtlasHeight);
}


void LightCookiePass::Setup(PassBuilder& builder) const
{
    // パスが使うリソースの宣言。アトラスへ書き込むことを登録し、パスの実行順の決定 (依存関係) に使われる。
    // 焼かないフレームは IsEnabled が false を返すので、この申告もグラフに載らない。
    builder.Write(resname::LIGHT_COOKIE_ATLAS);
}

FBZZ_DEFINE_PASS_WITH(LightCookiePass, FBZZ_GRAPHICS_API);
} // namespace fbzz::renderer
