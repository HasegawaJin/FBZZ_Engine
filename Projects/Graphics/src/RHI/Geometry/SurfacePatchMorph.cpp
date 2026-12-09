/// @file    SurfacePatchMorph.cpp
/// @brief   center-fan 親写像と画面密度係数の CPU 実装。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#include <Graphics/RHI/Geometry/SurfacePatchMorph.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace fbzz::renderer {
namespace {

// 格子座標の絶対値の上限。float で整数を正確に表せる範囲 (2^24 = 約 1677 万) の内側に収め、座標の丸めで偶奇の判定が狂わないようにする。
constexpr float MAX_GRID_COORDINATE = 10000000.0f;

// 3 次元ベクトルの内積。向きが同じ成分の大きさを取り出すのに使う (ここではカメラの前方向への距離)。
float Dot(math::Vector3 a, math::Vector3 b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

// 2 次元ベクトルの外積 (a.x*b.y - a.y*b.x)。2 本のベクトルが作る平行四辺形の符号付き面積で、重心座標を求める式の分母・分子に使う。
float Cross(math::Vector2 a, math::Vector2 b)
{
    return a.x * b.y - a.y * b.x;
}

// value が minimum 以下なら 0、maximum 以上なら 1、間はなめらかに (3t²-2t³) 増える値を返す。切り替えの境目を段差なくつなぐ。
float SmoothStep(float minimum, float maximum, float value)
{
    if (value <= minimum) {
        return 0.0f;
    }
    if (value >= maximum) {
        return 1.0f;
    }
    const float t = (value - minimum) / (maximum - minimum);
    return t * t * (3.0f - 2.0f * t);
}

// 軸のマスクが、定義済みのビット (X・Z・両方) の範囲に収まっているかを返す。
bool ValidAxisMask(uint8_t axisMask)
{
    return (axisMask & ~SURFACE_MORPH_AXIS_BOTH) == 0;
}

// value / 2 を、負の数でも小さい方へ丸めて返す (C++ の整数除算は 0 方向へ丸めるので、負のときだけ補正する)。
int64_t FloorHalf(int64_t value)
{
    return value >= 0 ? value / 2 : -((-value + 1) / 2);
}

// 奇数かどうか。負の数でも正しく判定する。
bool IsOdd(int64_t value)
{
    return value % 2 != 0;
}

// 偶奇を 0 か 1 で返す。負の数でも結果が負にならないようにしている。
int64_t PositiveParity(int64_t value)
{
    return ((value % 2) + 2) % 2;
}

/// @brief Map an integer fan vertex to the parent lattice with the parity-safe center target.
/// @note The odd/odd center chooses one horizontal endpoint so four child index sets reproduce the parent fan exactly.
/// @see Docs/design/surface-patch-lod.md Center-fan parent map.
// 細かい格子の頂点 (x, z) が、粗い格子 (1 つ上のレベル) ではどの頂点に重なるかを返す。
// 奇数の座標は粗い格子には存在しないので、偶数の隣へ寄せる。モーフィング (細かい形から粗い形へ滑らかに変形すること) の行き先になる。
math::Vector2 CollapseVertex(int64_t x, int64_t z, uint8_t axisMask)
{
    // 粗い格子の座標 = 細かい座標の半分 (切り下げ)。
    const int64_t halfX = FloorHalf(x);
    const int64_t halfZ = FloorHalf(z);
    // X と Z の両方向が粗くなる場合。奇数/奇数 (ブロックの中心) の頂点は、隣り合うブロックで行き先が揃うよう、位置の偶奇で左右どちらかの端へ寄せる。それ以外は奇数の側だけ偶数へ寄せる。
    if (axisMask == SURFACE_MORPH_AXIS_BOTH) {
        if (IsOdd(x) && IsOdd(z)) {
            if (PositiveParity(halfX + halfZ) == 0) {
                return {static_cast<float>(2 * halfX), static_cast<float>(2 * halfZ)};
            }
            return {static_cast<float>(2 * halfX + 2), static_cast<float>(2 * halfZ)};
        }
        return {static_cast<float>(IsOdd(x) ? 2 * halfX : x),
                static_cast<float>(IsOdd(z) ? 2 * halfZ : z)};
    }
    // X 方向だけが粗くなる場合。X が偶数ならそのまま、奇数なら X だけ寄せる (Z は変えない)。
    if (axisMask == SURFACE_MORPH_AXIS_X) {
        if (!IsOdd(x)) {
            return {static_cast<float>(x), static_cast<float>(z)};
        }
        const int64_t targetX = IsOdd(z)
            ? (PositiveParity(halfX) == 0 ? 2 * halfX + 2 : 2 * halfX)
            : 2 * halfX;
        return {static_cast<float>(targetX), static_cast<float>(z)};
    }
    // Z 方向だけが粗くなる場合。X と Z の役割を入れ替えただけの同じ処理。
    if (axisMask == SURFACE_MORPH_AXIS_Z) {
        if (!IsOdd(z)) {
            return {static_cast<float>(x), static_cast<float>(z)};
        }
        const int64_t targetZ = IsOdd(x)
            ? (PositiveParity(halfZ) == 0 ? 2 * halfZ + 2 : 2 * halfZ)
            : 2 * halfZ;
        return {static_cast<float>(x), static_cast<float>(targetZ)};
    }
    return {static_cast<float>(x), static_cast<float>(z)};
}

// 中心から外周へ扇状に広げた三角形 1 枚の情報。3 頂点それぞれの、元の位置・モーフ先の位置・重みを持つ。
struct FanTriangle {
    std::array<math::Vector2, 3> source{};  ///< 三角形の 3 頂点の座標。
    std::array<math::Vector2, 3> target{};
    std::array<float, 3> weight{};
};

/// @brief Select the original center-fan triangle and its barycentric coordinates.
/// @see Docs/design/surface-patch-lod.md Center-fan parent map.
// 格子上の座標が、2x2 ブロックを 8 つの三角形の扇に分けたときのどの三角形に入るかを選び、その三角形での重心座標 (3 頂点への重み) を求める。
// 重心座標とは「点を 3 頂点の重み付き平均として表したときの重み」で、3 つの重みの合計は 1。
bool EvaluateFanTriangle(math::Vector2 gridCoordinate, uint8_t axisMask, FanTriangle& out)
{
    // 座標が属する 2x2 ブロックの左下の角と、ブロック内の局所座標、ブロック中心から見た相対位置を求める。
    const int64_t blockX = static_cast<int64_t>(std::floor(static_cast<double>(gridCoordinate.x) * 0.5)) * 2;
    const int64_t blockZ = static_cast<int64_t>(std::floor(static_cast<double>(gridCoordinate.y) * 0.5)) * 2;
    const math::Vector2 block{static_cast<float>(blockX), static_cast<float>(blockZ)};
    const math::Vector2 local{gridCoordinate.x - block.x, gridCoordinate.y - block.y};
    const math::Vector2 relative{local.x - 1.0f, local.y - 1.0f};
    // ブロックの外周 8 点 (角 4 つと辺の中点 4 つ) を、時計回りに並べた表。中心とこの外周の隣り合う 2 点で三角形ができる。
    constexpr std::array<std::array<int64_t, 2>, 8> PERIMETER = {{
        {0, 0}, {0, 1}, {0, 2}, {1, 2}, {2, 2}, {2, 1}, {2, 0}, {1, 0}
    }};
    // 中心から見た向きで、8 方向のどの扇形 (sector) に入るかを決める。X と Y のどちらの成分が大きいかと、符号の組み合わせで分ける。
    const bool dominantX = std::abs(relative.x) >= std::abs(relative.y);
    size_t sector = 0;
    if (relative.x < 0.0f) {
        sector = relative.y < 0.0f ? (dominantX ? 0u : 7u) : (dominantX ? 1u : 2u);
    }
    else {
        sector = relative.y > 0.0f ? (dominantX ? 4u : 3u) : (dominantX ? 5u : 6u);
    }
    // その扇形の外周の 2 点 (a, b) を取り出し、中心を原点とした座標にする。
    const auto& pointA = PERIMETER[sector];
    const auto& pointB = PERIMETER[(sector + 1u) % PERIMETER.size()];
    const math::Vector2 a{static_cast<float>(pointA[0]) - 1.0f,
                          static_cast<float>(pointA[1]) - 1.0f};
    const math::Vector2 b{static_cast<float>(pointB[0]) - 1.0f,
                          static_cast<float>(pointB[1]) - 1.0f};
    // 外積から重心座標を求める。a と b が平行 (分母がほぼ 0) だと三角形がつぶれているので失敗として返す。
    const float denominator = Cross(a, b);
    if (std::abs(denominator) <= 1.0e-8f) {
        return false;
    }
    const float weightA = Cross(relative, b) / denominator;
    const float weightB = Cross(a, relative) / denominator;
    const float weightCenter = 1.0f - weightA - weightB;
    // 三角形の 3 頂点 (中心・a・b) の、元の位置と、粗い格子へ寄せた先の位置を記録する。
    const math::Vector2 center = block + math::Vector2{1.0f, 1.0f};
    const math::Vector2 sourceA = block + math::Vector2{static_cast<float>(pointA[0]), static_cast<float>(pointA[1])};
    const math::Vector2 sourceB = block + math::Vector2{static_cast<float>(pointB[0]), static_cast<float>(pointB[1])};
    out.source = {center, sourceA, sourceB};
    out.target = {
        CollapseVertex(blockX + 1, blockZ + 1, axisMask),
        CollapseVertex(blockX + pointA[0], blockZ + pointA[1], axisMask),
        CollapseVertex(blockX + pointB[0], blockZ + pointB[1], axisMask)
    };
    out.weight = {weightCenter, weightA, weightB};
    return std::isfinite(weightCenter) && std::isfinite(weightA) && std::isfinite(weightB);
}

// LOD 設定の値がすべて有限で、正しい範囲に収まっているかを返す (NaN・無限大・負の値を弾く)。モーフの遷移幅は 0.01〜1 に制限する。
bool ValidSettings(const SurfacePatchLodSettings& settings)
{
    return std::isfinite(settings.targetCellPixels) && settings.targetCellPixels > 0.0f
        && std::isfinite(settings.nearDistance) && settings.nearDistance >= 0.0f
        && std::isfinite(settings.nearCellSize) && settings.nearCellSize > 0.0f
        && std::isfinite(settings.morphTransitionWidth)
        && settings.morphTransitionWidth >= 0.01f && settings.morphTransitionWidth <= 1.0f;
}

// カメラ情報が正しいかを確かめ、前方向を長さ 1 に正規化して返す。位置が有限・前方向がほぼ 0 でない・投影の係数が正、のすべてを満たす必要がある。
bool ValidView(const SurfacePatchView& view, math::Vector3& normalizedForward)
{
    if (!math::IsFinite(view.cameraPosition) || !math::IsFinite(view.cameraForward)) {
        return false;
    }
    const float forwardLengthSquared = view.cameraForward.LengthSq();
    if (!std::isfinite(forwardLengthSquared) || forwardLengthSquared <= 1.0e-8f) {
        return false;
    }
    const bool validProjection = std::isfinite(view.projectionScalePixels) && view.projectionScalePixels > 0.0f
        && std::isfinite(view.minProjectionDistance) && view.minProjectionDistance > 0.0f;
    if (!validProjection) {
        return false;
    }

    normalizedForward = view.cameraForward.Normalized();
    return math::IsFinite(normalizedForward);
}

}

/// @brief Extend the parent vertex map linearly across the selected fan triangle.
/// @see Docs/design/surface-patch-lod.md Center-fan parent map.
// 細かい格子の座標から、粗い格子 (親) 上の対応する座標を求める。
// 座標が入る三角形を選び、その 3 頂点の行き先を重心座標の重みで足し合わせる (線形補間)。これで頂点だけでなく三角形の中の点も連続して動く。
// 範囲外・不正な入力なら false。軸のマスクが 0 なら何も粗くしないので座標をそのまま返す。
bool EvaluateSurfacePatchParentMap(math::Vector2 gridCoordinate, uint8_t axisMask,
                                   math::Vector2& out)
{
    if (!math::IsFinite(gridCoordinate) || std::abs(gridCoordinate.x) > MAX_GRID_COORDINATE
        || std::abs(gridCoordinate.y) > MAX_GRID_COORDINATE || !ValidAxisMask(axisMask)) {
        return false;
    }
    if (axisMask == 0) {
        out = gridCoordinate;
        return true;
    }
    FanTriangle triangle;
    if (!EvaluateFanTriangle(gridCoordinate, axisMask, triangle)) {
        return false;
    }
    out = {};
    for (size_t index = 0; index < triangle.target.size(); ++index) {
        out.x += triangle.target[index].x * triangle.weight[index];
        out.y += triangle.target[index].y * triangle.weight[index];
    }
    return math::IsFinite(out);
}

// ある点が、細かい形から粗い形へどの程度モーフするか (alpha: 0 なら細かいまま、1 なら完全に粗い) を求める。
// 画面上でセルが目標の大きさより小さく見える (遠い) ほど、また近距離の基準より粗いセルほど alpha が大きくなる。
// 入力が不正なら false。モーフが無効なら alpha は 0。
bool ComputeSurfacePatchMorphAlpha(math::Vector3 worldPosition, math::Vector2 parentCellSize,
    const SurfacePatchLodSettings& settings, const SurfacePatchView& view,
    float& outAlpha)
{
    math::Vector3 forward;
    if (!math::IsFinite(worldPosition) || !math::IsFinite(parentCellSize)
        || !ValidSettings(settings) || !ValidView(view, forward)
        || parentCellSize.x <= 0.0f || parentCellSize.y <= 0.0f) {
        return false;
    }
    if (!settings.morphEnabled) {
        outAlpha = 0.0f;
        return true;
    }

    // 親のセルの大きさは、X と Z の大きい方で代表させる。
    const float cell = (std::max)(parentCellSize.x, parentCellSize.y);
    const math::Vector3 delta = worldPosition - view.cameraPosition;
    // 画面上でのセルの大きさ (ピクセル) を見積もる。奥行きが大きいほど小さく見える (遠近法)。
    // 平行投影では距離で大きさが変わらないので 1 とし、近すぎて割り算が暴れないよう最小距離で下限を付ける。
    const float depth = Dot(delta, forward);
    const float projectedDepth = view.orthographic
        ? 1.0f : (std::max)(depth, view.minProjectionDistance);
    const double projected = static_cast<double>(cell) * view.projectionScalePixels
        / (static_cast<double>(projectedDepth) * settings.targetCellPixels);
    const float distance = delta.Length();
    // 近距離の基準: カメラに近いほど重みが 1、nearDistance の 2 倍の距離で 0 になる。近くは細かいセルのまま保つため。
    float nearWeight = 0.0f;
    if (settings.nearDistance > 0.0f) {
        nearWeight = 1.0f - SmoothStep(settings.nearDistance, settings.nearDistance * 2.0f, distance);
    }
    const double nearMetric = static_cast<double>(cell) / settings.nearCellSize * nearWeight;
    // 2 つの見積もりの大きい方を採用する。値が大きいほど「このセルは細かすぎず、粗くしてよい」ことを表す。
    const double score = (std::max)(projected, nearMetric);
    if (!std::isfinite(score)) {
        return false;
    }
    // score が 1 を超えて遷移幅ぶん下がるまでの間で、alpha を 1 から 0 へ直線的に変化させる。最後に 0〜1 へ制限する。
    const double alpha = (1.0 + static_cast<double>(settings.morphTransitionWidth) - score)
        / settings.morphTransitionWidth;
    outAlpha = static_cast<float>((std::clamp)(alpha, 0.0, 1.0));
    return true;
}

}
