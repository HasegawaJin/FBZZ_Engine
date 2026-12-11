/// @file    RenderVisibility.cpp
/// @brief   抽出済みの球とビューによる距離・極小・視錐台判定。
/// @author  Hasegawa Jin
/// @date    2026-09-20
#include <Graphics/Frame/Visibility/RenderVisibility.hpp>
#include <Math/Geometry/Frustum.hpp>

namespace fbzz::renderer {
namespace {

float ViewDistance(const RenderVisibilityQuery& view, const RenderCullingItem& item)
{
    // カメラから物体の中心までの距離を返す補助関数。
    // 球面距離 (カメラからの直線距離) と、前方距離 (カメラの向きに沿った奥行き) を、ビューの設定で切り替える。

    // カメラ位置から物体中心へのベクトル。
    const math::Vector3 toObject = item.center - view.position;
    // 長さ = 直線距離。前方ベクトルとの内積 = 前方向への射影 (奥行き)。
    return view.distanceSpherical ? toObject.Length() : math::Vector3::Dot(toObject, view.forward);
}

} // namespace

VisibilityResult EvaluateVisibility(const RenderVisibilityQuery& view, const RenderCullingItem& item)
{
    // 1 フレームの流れでは「描画する物体を決めるカリング (見えない物を省く処理)」の CPU 側の最初の判定。
    // 物体を包む球 (item) が、カメラ (view) から見て描く価値があるかを、安い判定から順に調べる:
    // 距離が遠すぎないか → 画面上で小さすぎないか → 視錐台 (カメラが見える四角錐の範囲) に入っているか。
    // 最初に引っかかった理由を返し、全部通れば VISIBLE。

    // 半径が 0 以下 = 範囲がまだ分かっていない物体。誤って消えるよりは描くほうが安全なので、そのまま可視にする。
    if (item.radius <= 0.0f) {
        return VisibilityResult::VISIBLE;
    }
    const float distance = ViewDistance(view, item);
    // (1) 距離カリング。物体ごとの最大描画距離を超えたら描かない。
    // 球の最近点で測り、大きい物体が距離境界をまたいでも丸ごと消さない。
    if (item.maxDrawDistance > 0.0f && distance - item.radius > item.maxDrawDistance) {
        return VisibilityResult::DISTANCE_CULLED;
    }

    // (2) 小物カリング。遠くて画面上で数ピクセルにもならない物体は、描いても見えないので省く。
    // 距離が 0 以下 (カメラの真上や背後) だと割り算が壊れるので、判定自体を行わない。
    if (view.smallObjectScreenHeight > 0.0f && view.projectionScaleY > 0.0f && distance > 0.0f) {
        // 平行投影は距離で縮まない。奥行きによる除算は透視投影だけに適用する。
        const float screenHeight = view.orthographic
            ? item.radius * view.projectionScaleY
            : item.radius * view.projectionScaleY / distance;
        // 画面上の高さが閾値より小さければ除外。
        if (screenHeight < view.smallObjectScreenHeight) {
            return VisibilityResult::SMALL_OBJECT_CULLED;
        }
    }
    // (3) 視錐台カリング。球が視錐台と全く交わらなければ画面の外なので描かない。frustum が無ければこの判定は行わない。
    if (view.frustum && !view.frustum->IntersectsSphere(item.center, item.radius)) {
        return VisibilityResult::FRUSTUM_CULLED;
    }
    return VisibilityResult::VISIBLE;
}

bool IsWithinDrawDistance(const RenderVisibilityQuery& view, const RenderCullingItem& item)
{
    // 距離カリングだけを単独で判定する版。視錐台などは見ず、最大描画距離の内側かどうかだけを返す。
    // (影の対象の距離判定、スキニング計算の要否、ファイバー描画などが、視錐台に関係なく距離だけ知りたいときに使う。)

    // 最大描画距離が 0 以下 = 距離制限なし。
    if (item.maxDrawDistance <= 0.0f) {
        return true;
    }
    return ViewDistance(view, item) - item.radius <= item.maxDrawDistance;
}

} // namespace fbzz::renderer
