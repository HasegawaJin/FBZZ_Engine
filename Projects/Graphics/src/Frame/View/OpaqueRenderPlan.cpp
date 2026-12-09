/// @file    OpaqueRenderPlan.cpp
/// @brief   不透明描画の実効経路を決定する。
/// @author  Hasegawa Jin
/// @date    2026-09-20
#include <Graphics/Frame/View/OpaqueRenderPlan.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::renderer {

OpaqueRenderPlan ResolveOpaqueRenderPlan(
    const RenderSettings& settings, const OpaqueRenderAvailability& availability)
{
    // 1 フレームの描画の最初に、不透明物をどの方式で描くかを決める。
    // 方式は 3 つ: FORWARD (物体ごとにライティングまで一度に計算)、DEFERRED (まず法線や色を G バッファに書き、
    // あとで画面全体にライティング)、FORWARD_DEPTH_NORMAL (Forward だが先に深度・法線だけを書くプリパスを走らせる)。
    // 設定 (settings) の希望と、今の GPU リソースで実際に使えるか (availability) の両方を見て、使える経路を選ぶ。

    // 1) ワイヤーは面の深度やアルファで線を隠さない Forward の診断経路を使う。
    if (settings.IsWireframe()) {
        return { OpaqueRenderPath::FORWARD };
    }
    // 2) Deferred を希望していて、必要な 3 つ (深度・法線、Deferred 用ライティング、深度コピー) が揃っているときだけ Deferred にする。
    //    1 つでも欠けると G バッファから正しく組み立てられないので、下の経路へ落とす。
    if (settings.UsesGBuffer() && availability.depthNormal
        && availability.deferredLighting && availability.depthCopy) {
        return { OpaqueRenderPath::DEFERRED };
    }

    // 3) AO (遮蔽による陰影)・接触影・SSR (画面内の反射) は、画面上の深度と法線を読んで計算する。
    //    Forward のままでも深度・法線のプリパスを足せば動くので、それらが有効なときはプリパス付き Forward にする。
    //    Unlit (ライティングなし) は陰影を使わないのでプリパスは無駄になる。
    const bool needsScreenSpaceInputs = settings.postProcess.ambientOcclusion.enabled
        || settings.IsGtaoActive() || settings.contactShadow.enabled || settings.ssr.enabled;
    if (availability.depthNormal && needsScreenSpaceInputs && !settings.IsUnlit()) {
        return { OpaqueRenderPath::FORWARD_DEPTH_NORMAL };
    }

    // 4) どの条件にも当たらなければ、最も単純な Forward。
    return { OpaqueRenderPath::FORWARD };
}

} // namespace fbzz::renderer
