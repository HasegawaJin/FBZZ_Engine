/// @file    Gizmo.cpp
/// @brief   Gizmo クラスの実装。DebugDraw の低レベル API を組み合わせて AI デバッグ向け複合プリミティブを描く。
/// @author  Hasegawa Jin
/// @date    2026-06-02
/// @note BeginFrame/Flush の外から呼ばれた場合は DebugDraw の assert が検知する。描画先は引数の DebugDraw で、この型は状態を持たない。
#include <Graphics/RHI/Diagnostics/Gizmo.hpp>
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>
#include <Math/Scalar/MathUtils.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>

namespace fbzz::renderer {

namespace {

// 角度 (度) をラジアンへ変換するための定数。三角関数 (sin / cos) はラジアンで受け取るため必要。
constexpr float PI           = 3.14159265358979f;
constexpr float DEG_TO_RAD   = PI / 180.0f;
/// @note 視野錐弧の分割数。細かすぎると頂点が増えるので 20 で十分な滑らかさ。
constexpr int   CONE_SEGS    = 20;
/// @note 矢印ヘッドの比率 (シャフト長に対する割合の上限)
constexpr float ARROW_HEAD_RATIO    = 0.2f;
constexpr float ARROW_RADIUS_RATIO  = 0.05f;

/// @note 方向ベクトル dir に直交する right / up 軸ペアを返す。視野錐や円弧の計算で共通に使う。
// 方向 dir と直交する「右」と「上」の 2 軸を作る。dir・right・up は互いに直角になる座標軸の組。
// 補助に使う軸は、dir がほぼ真上を向く (y 成分の絶対値が 0.99 以上) ときだけ X 軸に切り替える。
// 外積 (2 つのベクトルに直角なベクトルを作る演算) は、2 つが平行に近いと 0 に近づいて向きが定まらなくなるため。
void BuildOrthoBasis(const math::Vector3& dir,
                     math::Vector3& outRight,
                     math::Vector3& outUp)
{
    outRight = (std::abs(dir.y) < 0.99f)
        ? math::Vector3::Cross(dir, { 0.0f, 1.0f, 0.0f }).Normalized()
        : math::Vector3::Cross(dir, { 1.0f, 0.0f, 0.0f }).Normalized();
    outUp = math::Vector3::Cross(outRight, dir).Normalized();
}

} // namespace

/// @note 汎用

// 位置と回転を持つ物体の座標軸を、赤 (X)・緑 (Y)・青 (Z) の矢印で描く。
// 物体がどちらを向いているかをデバッグ表示で確かめるために使う。size は矢印の長さ。
void Gizmo::TransformAxes(DebugDraw& draw,
                            const math::Vector3& position,
                            const math::Quaternion& rotation,
                            float size)
{
    // ローカルの X・Y・Z 方向の単位ベクトルを、物体の回転でワールド空間の向きへ変換する。
    const math::Vector3 right = rotation * math::Vector3{ 1.0f, 0.0f, 0.0f };
    const math::Vector3 up    = rotation * math::Vector3{ 0.0f, 1.0f, 0.0f };
    const math::Vector3 fwd   = rotation * math::Vector3{ 0.0f, 0.0f, 1.0f };

    // 矢印の先端部分 (ヘッド) の長さと半径を、矢印全体の長さに比例させる。
    const float headLen = size * ARROW_HEAD_RATIO;
    const float headRad = size * ARROW_RADIUS_RATIO;

    // 軸ごとに色を変えて描く。赤=X、緑=Y、青=Z は 3D ツールで広く使われる慣習。
    draw.Arrow(position, position + right * size, headLen, headRad, { 1.0f, 0.0f, 0.0f, 1.0f });
    draw.Arrow(position, position + up    * size, headLen, headRad, { 0.0f, 1.0f, 0.0f, 1.0f });
    draw.Arrow(position, position + fwd   * size, headLen, headRad, { 0.0f, 0.0f, 1.0f, 1.0f });
}

/// @note AI デバッグ

// 敵 AI などの視野を扇形で描く。position は目の位置、forward は正面、fovDegrees は視野角 (度)、range は見える距離。
// 扇の外周を折れ線で近似し、両端の辺と中心線を足して描く。
void Gizmo::SightCone(DebugDraw& draw,
                       const math::Vector3& position,
                       const math::Vector3& forward,
                       float fovDegrees,
                       float range,
                       const math::Vector4& color)
{
    // 距離や視野角がほぼ 0 だと描くものが無いので何もしない。
    if (range < 1e-6f || fovDegrees < 1e-3f) {
        return;
    }

    // forward に直交する right を求める。敵 AI の視野は通常水平方向の扇形のため、
    // world-up 基準の right が直感的。
    // 正面方向に直角な軸 (right) を求める。扇はこの right 方向に広げる。
    math::Vector3 right, up;
    BuildOrthoBasis(forward, right, up);

    // 視野角の半分 (正面から左右それぞれに開く角度) をラジアンにする。
    const float halfRad = fovDegrees * 0.5f * DEG_TO_RAD;

    // 弧 (円弧端点を繋ぐ線分列)
    // forward を 0 度として -halfRad 〜 +halfRad の範囲で CONE_SEGS 分割した弧を描く。
    // 弧を CONE_SEGS 個の線分で近似する。1 つの線分が受け持つ角度が step。20 分割で見た目が十分滑らかになり、頂点数も抑えられる。
    // 角度 a の点は「正面 x cos(a) + 右 x sin(a)」で、正面から a だけ回した向きを表す。
    const float step = (2.0f * halfRad) / static_cast<float>(CONE_SEGS);
    math::Vector3 prev = position
        + (forward * std::cos(-halfRad) + right * std::sin(-halfRad)) * range;

    // 弧の始点から終点まで、隣り合う点を結んで線分を描く。
    for (int i = 1; i <= CONE_SEGS; ++i) {
        const float angle = -halfRad + step * static_cast<float>(i);
        const math::Vector3 cur = position
            + (forward * std::cos(angle) + right * std::sin(angle)) * range;
        draw.Line(prev, cur, color);
        prev = cur;
    }

    // 両端の辺 (原点 → 弧端点)
    // 扇の両端: 目の位置から弧の左端・右端へ線を引く。
    const math::Vector3 leftEdge  = position
        + (forward * std::cos(-halfRad) + right * std::sin(-halfRad)) * range;
    const math::Vector3 rightEdge = position
        + (forward * std::cos( halfRad) + right * std::sin( halfRad)) * range;

    draw.Line(position, leftEdge,  color);
    draw.Line(position, rightEdge, color);

    // 注視方向の中心線 (短め)
    // 正面方向を一本引くことで、視野の中心がどこを向いているか一目で分かる。
    draw.Line(position, position + forward * range, color);
}

// 巡回経路 (ウェイポイントの並び) を、点と矢印で描く。loop が true なら最後の点から最初の点へも結ぶ。
void Gizmo::WaypointPath(DebugDraw& draw,
                           std::span<const math::Vector3> waypoints,
                           bool loop,
                           const math::Vector4& color)
{
    const int count = static_cast<int>(waypoints.size());
    // 点が 1 つ以下なら線は引けない。1 つだけなら位置が分かるよう小さな球だけ描く。
    if (count < 2) {
        // ウェイポイントが 1 つの場合は小球だけ描いて終了
        if (count == 1) {
            draw.Sphere(waypoints[0], 0.15f, color);
        }
        return;
    }

    // 各ウェイポイントを小球でマーク
    // 各ウェイポイントの位置に小さな球を描いて、通過点を示す。
    for (const auto& wp : waypoints) {
        draw.Sphere(wp, 0.12f, color);
    }

    // 連続する 2 点を矢印で繋ぐ
    // 隣り合う 2 点を矢印で結び、進む向きが分かるようにする。矢頭は短い線でも潰れないよう長さに比例させ、上限 0.3 にする。
    for (int i = 0; i < count - 1; ++i) {
        const math::Vector3& from = waypoints[i];
        const math::Vector3& to   = waypoints[i + 1];
        const float dist = (to - from).Length();
        if (dist < 1e-6f) {
            continue;
        }

        const float headLen = std::min(0.3f, dist * ARROW_HEAD_RATIO);
        const float headRad = headLen * 0.25f;
        draw.Arrow(from, to, headLen, headRad, color);
    }

    // loop=true なら末尾→先頭も結ぶ
    // ループ経路なら、末尾から先頭へ戻る矢印も描く。
    if (loop) {
        const math::Vector3& from = waypoints[count - 1];
        const math::Vector3& to   = waypoints[0];
        const float dist = (to - from).Length();
        if (dist >= 1e-6f) {
            const float headLen = std::min(0.3f, dist * ARROW_HEAD_RATIO);
            draw.Arrow(from, to, headLen, headLen * 0.25f, color);
        }
    }
}

// 検知範囲を、内側と外側の 2 つの球で描く。内側を攻撃範囲、外側を索敵範囲のように使い分ける。
void Gizmo::DetectionRange(DebugDraw& draw,
                             const math::Vector3& center,
                             float innerRadius,
                             float outerRadius,
                             const math::Vector4& innerColor,
                             const math::Vector4& outerColor)
{
    // 2 種の球を別色で描くことで「攻撃範囲」と「索敵範囲」が色で区別できる。
    if (innerRadius > 1e-6f) {
        draw.Sphere(center, innerRadius, innerColor);
    }
    if (outerRadius > innerRadius) {
        draw.Sphere(center, outerRadius, outerColor);
    }
}

// 狙っている相手へ向かう矢印を描く。from が狙う側、to が狙われる側の位置。
void Gizmo::TargetLine(DebugDraw& draw,
                        const math::Vector3& from,
                        const math::Vector3& to,
                        const math::Vector4& color)
{
    const float dist = (to - from).Length();
    if (dist < 1e-6f) {
        return;
    }

    // 矢頭の大きさを距離に比例させる (上限 0.35)。近すぎて重なるときは何も描かない。
    const float headLen = std::min(0.35f, dist * ARROW_HEAD_RATIO);
    const float headRad = headLen * 0.3f;

    // 矢印本体
    draw.Arrow(from, to, headLen, headRad, color);

    // ターゲット位置に小球を描いて「どこを狙っているか」を強調する
    draw.Sphere(to, headRad * 1.5f, color);
}

} // namespace fbzz::renderer
