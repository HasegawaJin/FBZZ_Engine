/// @file    SurfacePatchLod.cpp
/// @brief   分割予算と隣接境界を保つ連続面パッチ LOD の CPU 選択。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>
#include <bit>
#include <cassert>
#include <cfenv>
#include <cmath>
#include <queue>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <type_traits>
#include <utility>

namespace fbzz::renderer {
namespace {

// 四分木 (正方形を 4 つに分ける操作を繰り返す構造) の深さの上限は 10、パッチ数の上限は 16384。
// ALL_EDGES は 4 辺ぶんのビット (0b1111)。STRIP_CUT は三角形ストリップ (1 つ前の 2 頂点を使い回す三角形列) を切るための特別な値。
// 選択結果のキャッシュは 8 件・合計 16384 パッチまで。署名 (キャッシュの一致判定に使う数値列) は 80 語まで。
constexpr uint32_t MAX_DEPTH = 10;
constexpr uint32_t MAX_PATCHES = 16384;
constexpr uint8_t ALL_EDGES = 15;
constexpr uint32_t STRIP_CUT = 0xFFFFFFFFu;
constexpr size_t MAX_CACHED_SELECTIONS = 8;
constexpr size_t MAX_CACHED_PATCHES = 16384;
constexpr size_t SELECTION_SIGNATURE_CAPACITY = 80;

// パッチ選択の入力 (面・設定・ビュー) をすべて数値の並びにした「署名」。同じ署名なら、同じ選択結果を再利用できる。
struct SelectionSignature {
    std::array<uint32_t, SELECTION_SIGNATURE_CAPACITY> words{};
    uint32_t size = 0;  ///< 使用中のワード数。
};

// 署名に 1 語を足す。容量を超えるのは実装のバグなので assert で検出する。
void Append(SelectionSignature& signature, uint32_t value)
{
    assert(signature.size < signature.words.size());
    signature.words[signature.size++] = value;
}

// 小数はビット列をそのまま足す (値の比較ではなく完全一致で見るため)。
void Append(SelectionSignature& signature, float value)
{
    Append(signature, std::bit_cast<uint32_t>(value));
}

// 選択結果を決める入力値を、すべて署名にまとめる。視錐台 (カメラに見える範囲) の 6 平面も含める。
SelectionSignature MakeSelectionSignature(const SurfacePatchSurface& surface,
    const SurfacePatchLodSettings& settings, const SurfacePatchView& view)
{
    SelectionSignature signature;
    // 浮動小数点の「例外が起きた」記録のビット (sticky exception flags) は無視する。丸めの向き・例外マスク・DAZ/FTZ (極小値を 0 として扱う設定) は計算結果を変えるので、署名に含める。
    Append(signature, static_cast<uint32_t>(std::fegetround()));
    Append(signature, static_cast<uint32_t>(_mm_getcsr()) & 0x0000ffc0u);
    Append(signature, surface.localMin.x);
    Append(signature, surface.localMin.y);
    Append(signature, surface.localMax.x);
    Append(signature, surface.localMax.y);
    for (const auto& row : surface.worldMatrix.m) {
        for (float value : row) {
            Append(signature, value);
        }
    }
    Append(signature, surface.minHeight);
    Append(signature, surface.maxHeight);
    Append(signature, surface.horizontalDisplacement);
    Append(signature, settings.cellsPerPatch);
    Append(signature, settings.maxDepth);
    Append(signature, settings.maxPatches);
    Append(signature, settings.morphEnabled ? 1u : 0u);
    Append(signature, settings.morphTransitionWidth);
    Append(signature, settings.targetCellPixels);
    Append(signature, settings.nearDistance);
    Append(signature, settings.nearCellSize);
    Append(signature, view.cameraPosition.x);
    Append(signature, view.cameraPosition.y);
    Append(signature, view.cameraPosition.z);
    Append(signature, view.cameraForward.x);
    Append(signature, view.cameraForward.y);
    Append(signature, view.cameraForward.z);
    Append(signature, view.projectionScalePixels);
    Append(signature, view.viewportHeight);
    Append(signature, view.minProjectionDistance);
    Append(signature, view.orthographic ? 1u : 0u);
    Append(signature, view.includeCulledPatches ? 1u : 0u);
    Append(signature, view.frustum ? 1u : 0u);
    for (int planeIndex = 0; planeIndex < math::Frustum::PLANE_COUNT; ++planeIndex) {
        const math::Plane plane = view.frustum ? view.frustum->GetPlane(planeIndex) : math::Plane{};
        Append(signature, plane.normal.x);
        Append(signature, plane.normal.y);
        Append(signature, plane.normal.z);
        Append(signature, plane.distance);
    }
    return signature;
}

// 四分木の 1 ノード (正方形の区画)。深度と、その深度の格子内での位置で表す。
struct Node {
    uint32_t depth = 0; ///< 基準矩形を 0 とした四分木の深度。
    uint32_t x = 0; ///< この深度の格子内での X 方向の位置。
    uint32_t z = 0; ///< この深度の格子内での Z 方向の位置。
};

// 葉 (これ以上分けない区画) の表。ノードのキーから引く。
using LeafMap = std::unordered_map<uint64_t, Node>;

// 選択の途中で何度も使う値をまとめた入れ物。深度ごとのセル幅は、基準のセル幅を 1/2 ずつ細かくして先に計算しておく。
struct SelectionContext {
    const SurfacePatchSurface& surface; ///< 選択中だけ参照する基準矩形と変位範囲。
    const SurfacePatchLodSettings& settings; ///< 選択中だけ参照する分割設定。
    const SurfacePatchView& view; ///< 選択中だけ参照するビューと視錐台。
    math::Vector2 extent; ///< 基準矩形のローカル XZ 幅。
    math::Vector3 forward; ///< 視線深度を求める正規化済みのワールド前方ベクトル。
    std::array<math::Vector2, MAX_DEPTH + 1u> cellSizes{}; ///< 四分木深度ごとのワールド空間のセル幅 [m]。
};

// ノードを 1 つの 64 ビット数にする (深度・X・Z をビットで並べる)。表の検索キーに使う。
uint64_t NodeKey(const Node& node)
{
    return (static_cast<uint64_t>(node.depth) << 40)
         | (static_cast<uint64_t>(node.x) << 20) | node.z;
}

// 1 パッチあたりのセル数が、2 以上 256 以下の 2 のべき乗かを返す (2 のべき乗なら、隣のパッチと辺を揃えやすい)。
bool ValidResolution(uint32_t cells)
{
    return cells >= 2 && cells <= 256 && (cells & (cells - 1)) == 0;
}

// 2 つのベクトルを、成分ごとの大きい方でまとめる。
math::Vector2 Maximum(math::Vector2 a, math::Vector2 b)
{
    return { (std::max)(a.x, b.x), (std::max)(a.y, b.y) };
}

// 行列の column 列目 (ローカルの軸が、ワールドでどちらを向き、どれだけ伸びているか) を取り出す。
math::Vector3 Axis(const math::Matrix4& matrix, int column)
{
    return { matrix.m[0][column], matrix.m[1][column], matrix.m[2][column] };
}

/// @brief 渡した値 (スカラーまたはベクトル) がすべて有限かを返す。
template<class... Values>
bool AllFinite(const Values&... values)
{
    const auto finite = [](const auto& value) {
        if constexpr (std::is_floating_point_v<std::remove_cvref_t<decltype(value)>>) {
            return std::isfinite(value);
        } else {
            return math::IsFinite(value);
        }
    };
    return (finite(values) && ...);
}

/// @brief ワールド変換が、各軸が有限の長さを持つアフィン行列か。
bool ValidWorldMatrix(const math::Matrix4& world)
{
    for (const auto& row : world.m) {
        for (float value : row) {
            if (!std::isfinite(value)) {
                return false;
            }
        }
    }
    if (world.m[3][0] != 0.0f || world.m[3][1] != 0.0f || world.m[3][2] != 0.0f || world.m[3][3] != 1.0f) {
        return false;
    }
    for (int column = 0; column < 3; ++column) {
        const float lengthSquared = Axis(world, column).LengthSq();
        if (!std::isfinite(lengthSquared) || lengthSquared <= 0.0f) {
            return false;
        }
    }
    return true;
}

/// @brief パッチ選択の幾何と投影の前提が成立するか調べる。
/// @param[in] surface ローカル矩形、変位範囲、ワールド変換。
/// @param[in] settings 共有格子の解像度、分割予算と分割条件。
/// @param[in] view ワールド空間のカメラ位置と投影条件。
/// @return 各前提を満たす場合は true。
bool ValidInput(const SurfacePatchSurface& surface, const SurfacePatchLodSettings& settings,
                const SurfacePatchView& view)
{
    // 数値がすべて有限か。ローカル矩形・変位・分割条件・カメラ値・投影を一度に確かめる (論理は下の範囲確認と組み合わせて成立する)。
    // 視線深度と投影セル幅の計算に使うカメラ値、分割を判定する画面幅と近景の設定を含む。
    const bool allFinite = AllFinite(surface.localMin, surface.localMax, surface.minHeight, surface.maxHeight,
        surface.horizontalDisplacement, settings.targetCellPixels, settings.nearDistance, settings.nearCellSize,
        view.cameraPosition, view.cameraForward, view.projectionScalePixels, view.minProjectionDistance);
    if (!allFinite) {
        return false;
    }
    // パッチのローカル境界を求められる矩形と変位範囲に限る。
    const bool validRectangle = surface.localMax.x > surface.localMin.x && surface.localMax.y > surface.localMin.y
        && math::IsFinite(surface.localMax - surface.localMin);
    const bool validDisplacement = surface.minHeight <= surface.maxHeight && surface.horizontalDisplacement >= 0.0f;
    // 四分木の格子と予算を確認してから、分割を判定する画面幅と近景の設定を確認する。
    const bool validSubdivision = ValidResolution(settings.cellsPerPatch)
        && settings.maxDepth <= MAX_DEPTH && settings.maxPatches > 0 && settings.maxPatches <= MAX_PATCHES;
    const bool validLodDistances = settings.targetCellPixels > 0.0f && settings.nearDistance >= 0.0f
        && settings.nearCellSize > 0.0f;
    const bool validMorphTransition = !settings.morphEnabled || (std::isfinite(settings.morphTransitionWidth)
        && settings.morphTransitionWidth >= 0.01f && settings.morphTransitionWidth <= 1.0f);
    const float forwardLengthSquared = view.cameraForward.LengthSq();
    const bool validProjection = std::isfinite(forwardLengthSquared) && forwardLengthSquared > 1.0e-8f
        && view.projectionScalePixels > 0.0f && view.minProjectionDistance > 0.0f;
    if (!validRectangle || !validDisplacement || !validSubdivision || !validLodDistances
        || !validMorphTransition || !validProjection) {
        return false;
    }
    return ValidWorldMatrix(surface.worldMatrix);
}

// 選択結果をキャッシュしてよい入力か。入力が正しく、丸めモードが有効で、視錐台の平面が有限であること。
bool CacheableInput(const SurfacePatchSurface& surface, const SurfacePatchLodSettings& settings,
    const SurfacePatchView& view)
{
    if (!ValidInput(surface, settings, view) || std::fegetround() < 0) {
        return false;
    }
    if (view.frustum) {
        for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
            const auto plane = view.frustum->GetPlane(index);
            if (!math::IsFinite(plane.normal) || !std::isfinite(plane.distance)) {
                return false;
            }
        }
    }
    return true;
}

// ノードから、パッチの情報 (UV 範囲・ローカル矩形・境界の箱・セル幅) を作る。
// 境界の箱は、変位 (波の動きなど) の範囲とモーフの余白ぶん外へ広げる。カリングで「少しでも見えるかも」を落とさないため。
SurfacePatch MakePatch(const SelectionContext& context, const Node& node)
{
    const auto& surface = context.surface;
    SurfacePatch patch;
    patch.depth = node.depth;
    patch.x = node.x;
    patch.z = node.z;
    const float scale = 1.0f / static_cast<float>(1u << node.depth);
    patch.uvMin = { static_cast<float>(node.x) * scale, static_cast<float>(node.z) * scale };
    patch.uvMax = { static_cast<float>(node.x + 1u) * scale, static_cast<float>(node.z + 1u) * scale };
    const math::Vector2 extent = context.extent;
    patch.localMin = { surface.localMin.x + extent.x * patch.uvMin.x,
                       surface.localMin.y + extent.y * patch.uvMin.y };
    patch.localMax = { surface.localMin.x + extent.x * patch.uvMax.x,
                       surface.localMin.y + extent.y * patch.uvMax.y };
    patch.cellSize = context.cellSizes[node.depth];
    patch.morphCellSize = patch.cellSize;
    // 各階層の移動量は幾何級数で各軸 2 root cell 未満。余白は保守的な視錐台カリング用。
    /// @see Docs/design/surface-patch-lod.md Morph後boundsはカリングに使い、LOD密度は基準タイルで決める。
    const float morphPaddingX = context.settings.morphEnabled
        ? 2.0f * context.extent.x / static_cast<float>(context.settings.cellsPerPatch) : 0.0f;
    const float morphPaddingZ = context.settings.morphEnabled
        ? 2.0f * context.extent.y / static_cast<float>(context.settings.cellsPerPatch) : 0.0f;
    patch.aabbMin = { patch.localMin.x - surface.horizontalDisplacement - morphPaddingX, surface.minHeight,
                      patch.localMin.y - surface.horizontalDisplacement - morphPaddingZ };
    patch.aabbMax = { patch.localMax.x + surface.horizontalDisplacement + morphPaddingX, surface.maxHeight,
                      patch.localMax.y + surface.horizontalDisplacement + morphPaddingZ };
    // 隣との境界のセル幅は、いったん自分と同じにしておく。隣との比較は ResolveBoundaries が後で行う。
    patch.edgeCellSize.fill(patch.cellSize);
    patch.cornerCellSize.fill(patch.cellSize);
    return patch;
}

// ローカル空間の箱を、ワールド変換して、ワールド空間の軸に平行な箱 (中心と半分の大きさ) にする。回転しても全体を含むよう、各軸の成分の絶対値で広げる。
void WorldBounds(const SurfacePatchSurface& surface, math::Vector3 localMin, math::Vector3 localMax,
                 math::Vector3& center, math::Vector3& halfExtents)
{
    const math::Vector3 localCenter = localMin * 0.5f + localMax * 0.5f;
    const math::Vector3 localExtents = localMax * 0.5f - localMin * 0.5f;
    const math::Vector4 transformed = surface.worldMatrix
        * math::Vector4{ localCenter.x, localCenter.y, localCenter.z, 1.0f };
    center = { transformed.x, transformed.y, transformed.z };
    auto projectedExtent = [&](int row) {
        return std::abs(surface.worldMatrix.m[row][0]) * localExtents.x
             + std::abs(surface.worldMatrix.m[row][1]) * localExtents.y
             + std::abs(surface.worldMatrix.m[row][2]) * localExtents.z;
    };
    halfExtents = { projectedExtent(0), projectedExtent(1), projectedExtent(2) };
}

// パッチがカメラの視錐台に入るかを返す。視錐台が無ければ常に見える。
bool Visible(const SurfacePatchSurface& surface, const SurfacePatch& patch, const SurfacePatchView& view)
{
    if (!view.frustum) {
        return true;
    }
    math::Vector3 center, halfExtents;
    WorldBounds(surface, patch.aabbMin, patch.aabbMax, center, halfExtents);
    return view.frustum->IntersectsAABB(center, halfExtents);
}

// パッチをもっと細かく分ける必要があるかを表す点数 (score) を求める。1 を超えたら細かく分ける。
// 画面上で 1 セルが目標の大きさ (targetCellPixels) より大きく見えるほど点数が高い。近距離の基準 (nearDistance・nearCellSize) も加味する。
bool RefinementScore(const SelectionContext& context, const SurfacePatch& patch, double& score)
{
    const auto& surface = context.surface;
    const auto& settings = context.settings;
    const auto& view = context.view;
    if (!math::IsFinite(patch.aabbMin) || !math::IsFinite(patch.aabbMax) || !math::IsFinite(patch.cellSize)) {
        return false;
    }
    // まず、視錐台に入らないパッチは点数 0 (分けない)。
    math::Vector3 cullingCenter, cullingHalfExtents;
    WorldBounds(surface, patch.aabbMin, patch.aabbMax, cullingCenter, cullingHalfExtents);
    if (!math::IsFinite(cullingCenter) || !math::IsFinite(cullingHalfExtents)
        || !math::IsFinite(cullingCenter - cullingHalfExtents) || !math::IsFinite(cullingCenter + cullingHalfExtents)) {
        return false;
    }
    if (view.frustum && !view.frustum->IntersectsAABB(cullingCenter, cullingHalfExtents)) {
        score = 0.0;
        return true;
    }
    // モーフで広げた範囲は「見えるか」の判定にだけ使い、細かさの評価は、変位を含めた元のタイルの範囲で行う。
    /// @see Docs/design/surface-patch-lod.md Morph bounds are a conservative culling envelope, not the source tile's view distance.
    const math::Vector3 lodMin{ patch.localMin.x - surface.horizontalDisplacement, surface.minHeight,
                                patch.localMin.y - surface.horizontalDisplacement };
    const math::Vector3 lodMax{ patch.localMax.x + surface.horizontalDisplacement, surface.maxHeight,
                                patch.localMax.y + surface.horizontalDisplacement };
    if (!math::IsFinite(lodMin) || !math::IsFinite(lodMax)) {
        return false;
    }
    math::Vector3 center, halfExtents;
    WorldBounds(surface, lodMin, lodMax, center, halfExtents);
    if (!math::IsFinite(center) || !math::IsFinite(halfExtents) || !math::IsFinite(center - halfExtents) || !math::IsFinite(center + halfExtents)) {
        return false;
    }
    // 巨大な投影要求は無効な幾何ではない。float の積が溢れても予算で縮退できるよう倍精度で測る。
    // カメラからの相対位置と、視線方向への最も近い奥行きを求める。
    const double dx = static_cast<double>(center.x) - view.cameraPosition.x;
    const double dy = static_cast<double>(center.y) - view.cameraPosition.y;
    const double dz = static_cast<double>(center.z) - view.cameraPosition.z;
    const auto& forward = context.forward;
    const double nearestDepth = dx * forward.x + dy * forward.y + dz * forward.z
        - std::abs(forward.x) * static_cast<double>(halfExtents.x)
        - std::abs(forward.y) * static_cast<double>(halfExtents.y)
        - std::abs(forward.z) * static_cast<double>(halfExtents.z);
    // 1 セルの辺の長さ (大きい方) から、画面上の大きさ (ピクセル) を見積もる。
    const double cell = (std::max)(patch.cellSize.x, patch.cellSize.y);
    // 分割後の 1 セルが画面で占めるピクセル数を見積もる。透視投影では奥行きが倍なら見かけの幅は半分になり、平行投影では変わらない。
    const double projected = cell * view.projectionScalePixels / (view.orthographic
        ? 1.0 : (std::max)(nearestDepth, static_cast<double>(view.minProjectionDistance)));
    score = projected / settings.targetCellPixels;
    // 箱とカメラの最短距離。近距離の基準で使う。
    const double nearX = (std::max)(std::abs(dx) - halfExtents.x, 0.0);
    const double nearY = (std::max)(std::abs(dy) - halfExtents.y, 0.0);
    const double nearZ = (std::max)(std::abs(dz) - halfExtents.z, 0.0);
    const double nearestDistance = std::sqrt(nearX * nearX + nearY * nearY + nearZ * nearZ);
    // モーフ有効: 近距離の影響を、距離に応じてなめらかに 0〜1 で変える (3t²-2t³ の補間)。段差があると、カメラを動かしたときにパッチが急に切り替わるため。
    // モーフ無効: 近距離の中なら、そのまま基準を使う。
    if (settings.morphEnabled) {
        /// @see Docs/design/surface-patch-lod.md Continuous near metric for morph-enabled selection.
        double nearWeight = 0.0;
        if (settings.nearDistance > 0.0f) {
            const double fadeEnd = static_cast<double>(settings.nearDistance) * 2.0;
            if (nearestDistance <= settings.nearDistance) {
                nearWeight = 1.0;
            }
            else if (nearestDistance < fadeEnd) {
                const double t = (nearestDistance - settings.nearDistance) / settings.nearDistance;
                nearWeight = 1.0 - t * t * (3.0 - 2.0 * t);
            }
        }
        score = (std::max)(score, cell / settings.nearCellSize * nearWeight);
    }
    else if (settings.nearDistance > 0.0f && nearestDistance < settings.nearDistance) {
        score = (std::max)(score, cell / settings.nearCellSize);
    }
    return std::isfinite(score);
}

// 格子の座標 (x, z) を含む葉を探す。最も細かい深度から粗い深度へ、順に調べる。範囲外なら nullptr。
const Node* FindLeaf(const LeafMap& leaves, uint32_t maxDepth, int x, int z)
{
    const int side = static_cast<int>(1u << maxDepth);
    if (x < 0 || z < 0 || x >= side || z >= side) {
        return nullptr;
    }
    for (uint32_t depth = maxDepth + 1u; depth > 0; --depth) {
        const uint32_t level = depth - 1u;
        const uint32_t shift = maxDepth - level;
        const Node probe{ level, static_cast<uint32_t>(x) >> shift, static_cast<uint32_t>(z) >> shift };
        const auto found = leaves.find(NodeKey(probe));
        if (found != leaves.end()) {
            return &found->second;
        }
    }
    return nullptr;
}

// ノードの 4 辺 (0: -X, 1: +X, 2: -Z, 3: +Z) の外側に接する葉を返す。
const Node* Neighbor(const LeafMap& leaves, uint32_t maxDepth, const Node& node, uint32_t edge)
{
    const int span = static_cast<int>(1u << (maxDepth - node.depth));
    const int beginX = static_cast<int>(node.x) * span;
    const int beginZ = static_cast<int>(node.z) * span;
    const int middleX = beginX + span / 2;
    const int middleZ = beginZ + span / 2;
    switch (edge) {
    case 0:
        return FindLeaf(leaves, maxDepth, beginX - 1, middleZ);
    case 1:
        return FindLeaf(leaves, maxDepth, beginX + span, middleZ);
    case 2:
        return FindLeaf(leaves, maxDepth, middleX, beginZ - 1);
    default:
        return FindLeaf(leaves, maxDepth, middleX, beginZ + span);
    }
}

// ノードを分けるとき、隣り合う葉の深さの差が 2 以上にならないよう、粗い隣も先に分ける計画を立てる (2:1 バランス)。
// 深さの差が大きいと、境界の継ぎ目の処理が複雑になる。
void PlanBalancedSplit(const LeafMap& leaves, uint32_t maxDepth, const Node& node,
                       std::unordered_set<uint64_t>& planned)
{
    if (!planned.insert(NodeKey(node)).second) {
        return;
    }
    // split 後は子が一段細かくなる。先に隣接 coarse leaf も分ける計画を作り、予算を一括判定する。
    for (uint32_t edge = 0; edge < 4; ++edge) {
        const Node* adjacent = Neighbor(leaves, maxDepth, node, edge);
        if (adjacent && adjacent->depth < node.depth) {
            PlanBalancedSplit(leaves, maxDepth, *adjacent, planned);
        }
    }
}

// パッチの 4 辺と 4 角について、接する葉のうち最も粗いセル幅を調べて記録する。
// 粗い隣がある辺は coarseEdgeMask に記録され、境界の頂点をずらして隙間 (T 字の継ぎ目) が出ないようにするのに使う。
void ResolveBoundaries(const SelectionContext& context, const LeafMap& leaves,
                       const Node& node, SurfacePatch& patch)
{
    const auto& settings = context.settings;
    for (uint32_t edge = 0; edge < 4; ++edge) {
        const Node* adjacent = Neighbor(leaves, settings.maxDepth, node, edge);
        if (!adjacent) {
            continue;
        }
        patch.edgeCellSize[edge] = Maximum(patch.cellSize, context.cellSizes[adjacent->depth]);
        if (adjacent->depth < node.depth) {
            patch.coarseEdgeMask |= static_cast<uint8_t>(1u << edge);
        }
    }
    const int span = static_cast<int>(1u << (settings.maxDepth - node.depth));
    const int beginX = static_cast<int>(node.x) * span;
    const int beginZ = static_cast<int>(node.z) * span;
    for (uint32_t corner = 0; corner < 4; ++corner) {
        const int cornerX = beginX + ((corner & 1u) ? span : 0);
        const int cornerZ = beginZ + ((corner & 2u) ? span : 0);
        const int inwardX = (corner & 1u) ? -1 : 0;
        const int inwardZ = (corner & 2u) ? -1 : 0;
        for (int dz = -1; dz <= 0; ++dz) {
            for (int dx = -1; dx <= 0; ++dx) {
                // 内側のセルは自身の leaf に属し、その cellSize は MakePatch で設定済み。
                if (dx == inwardX && dz == inwardZ) {
                    continue;
                }
                const Node* incident = FindLeaf(leaves, settings.maxDepth, cornerX + dx, cornerZ + dz);
                if (incident) {
                    patch.cornerCellSize[corner] = Maximum(patch.cornerCellSize[corner],
                        context.cellSizes[incident->depth]);
                }
            }
        }
    }
}

// 分割の候補。点数の高い (最も粗すぎる) ものから分けたいので、点数で比べる。同点ならキーで順序を決めて結果を安定させる。
struct Candidate {
    double score = 0.0;  ///< 選択の評価値。
    uint64_t key = 0;  ///< 選択を識別するキー。
    bool operator<(const Candidate& other) const
    {
        return score == other.score ? key > other.key : score < other.score;
    }
};

// 深度ごとのセル幅 (ワールドでの長さ。軸の拡大率を含む) を context へ求める。ルートのセル幅が有限でなければ false。
bool FillCellSizes(SelectionContext& context)
{
    const auto& surface = context.surface;
    const float cells = static_cast<float>(context.settings.cellsPerPatch);
    const math::Vector2 rootCell{
        context.extent.x / cells * Axis(surface.worldMatrix, 0).Length(),
        context.extent.y / cells * Axis(surface.worldMatrix, 2).Length()
    };
    if (!math::IsFinite(rootCell)) {
        return false;
    }
    for (uint32_t depth = 0; depth <= context.settings.maxDepth; ++depth) {
        context.cellSizes[depth] = rootCell * (1.0f / static_cast<float>(1u << depth));
    }
    return true;
}

/// @brief 四分木の分割中に変わっていく状態。
struct RefinementState {
    SurfacePatchSelection result; ///< 出力する選択結果 (品質制限の印とパッチ列)。
    LeafMap leaves; ///< 今の葉の表。
    std::priority_queue<Candidate> candidates; ///< 分割の候補を、点数の高い順に取り出せる優先度つきキュー。
};

// ノードの点数を調べ、細かくする必要があれば候補に入れる。最大深度に達していたら、これ以上分けられないので品質制限の印だけ立てる。
// 点数を求められないときは false。
bool ScheduleRefinement(const SelectionContext& context, RefinementState& state, const Node& node)
{
    double score = 0.0;
    if (!RefinementScore(context, MakePatch(context, node), score)) {
        return false;
    }
    if (score <= 1.0) {
        return true;
    }
    if (node.depth >= context.settings.maxDepth) {
        state.result.qualityLimited = true;
        return true;
    }
    state.candidates.push({ score, NodeKey(node) });
    return true;
}

// 候補を点数の高い順に分割していく。バランスのために粗い隣も一緒に分けるので、予算 (パッチ数) に収まるかを先にまとめて判定する。
// 子の点数を求められないときは false。
bool SplitByScore(const SelectionContext& context, RefinementState& state)
{
    const auto& settings = context.settings;
    auto& leaves = state.leaves;
    std::unordered_set<uint64_t> planned;
    std::vector<Node> parents;
    while (!state.candidates.empty()) {
        const Candidate candidate = state.candidates.top();
        state.candidates.pop();
        const auto found = leaves.find(candidate.key);
        if (found == leaves.end()) {
            continue;
        }
        planned.clear();
        PlanBalancedSplit(leaves, settings.maxDepth, found->second, planned);
        if (leaves.size() + planned.size() * 3u > settings.maxPatches) {
            state.result.qualityLimited = true;
            continue;
        }
        // 計画は既存 leaf だけを含む。順序に依らず同じ四分割となり、可視外の境界も維持する。
        parents.clear();
        parents.reserve(planned.size());
        for (uint64_t key : planned) {
            parents.push_back(leaves.at(key));
        }
        for (const Node& parent : parents) {
            leaves.erase(NodeKey(parent));
            for (uint32_t z = 0; z < 2; ++z) {
                for (uint32_t x = 0; x < 2; ++x) {
                    const Node child{ parent.depth + 1u, parent.x * 2u + x, parent.z * 2u + z };
                    leaves.emplace(NodeKey(child), child);
                    if (!ScheduleRefinement(context, state, child)) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

// 残った葉を、見えるものだけパッチにし、境界の情報を付けて出力する。最後にキー順に並べ、毎回同じ順序にする。
void CollectOutputPatches(const SelectionContext& context, RefinementState& state)
{
    auto& result = state.result;
    result.patches.reserve(state.leaves.size());
    for (const auto& [key, node] : state.leaves) {
        SurfacePatch patch = MakePatch(context, node);
        if (!context.view.includeCulledPatches && !Visible(context.surface, patch, context.view)) {
            continue;
        }
        ResolveBoundaries(context, state.leaves, node, patch);
        result.patches.push_back(std::move(patch));
    }
    std::sort(result.patches.begin(), result.patches.end(), [](const SurfacePatch& a, const SurfacePatch& b) {
        return NodeKey({ a.depth, a.x, a.z }) < NodeKey({ b.depth, b.x, b.z });
    });
}

}

// パッチが視錐台に入るかを返す (外から使うための窓口)。
bool IsSurfacePatchVisible(const SurfacePatchSurface& surface, const SurfacePatch& patch,
                           const SurfacePatchView& view)
{
    return Visible(surface, patch, view);
}

// カメラから見て、面をどの細かさのパッチに分けるかを決める。
// 全体を 1 枚の区画から始め、点数 (細かさの不足) の高い順に 4 分割していく。パッチ数の上限に達したら、粗いまま残して qualityLimited を立てる。
bool SelectSurfacePatches(const SurfacePatchSurface& surface, const SurfacePatchLodSettings& settings,
                          const SurfacePatchView& view, SurfacePatchSelection& out)
{
    if (!ValidInput(surface, settings, view)) {
        return false;
    }
    // 選択に使う値をそろえる。深度ごとのセル幅は、ワールドでの長さ (軸の拡大率を含む) で求める。
    SelectionContext context{ surface, settings, view, surface.localMax - surface.localMin,
        view.cameraForward.Normalized() };
    if (!FillCellSizes(context)) {
        return false;
    }
    const Node root{};
    RefinementState state;
    state.leaves.reserve(settings.maxPatches);
    state.leaves.emplace(NodeKey(root), root);
    if (!ScheduleRefinement(context, state, root)) {
        return false;
    }
    if (!SplitByScore(context, state)) {
        return false;
    }
    CollectOutputPatches(context, state);
    out = std::move(state.result);
    return true;
}

// キャッシュから、同じ入力の選択結果を探す (所有権は渡さず、ポインターで返す)。
const SurfacePatchSelection* SurfacePatchSelectionCache::Find(const SurfacePatchSurface& surface,
    const SurfacePatchLodSettings& settings, const SurfacePatchView& view)
{
    return FindOwned(surface, settings, view).get();
}

// キャッシュから同じ入力の選択結果を探し、共有ポインターで返す。見つかったら、最近使ったことを記録する。入力がキャッシュ不可なら、キャッシュを空にして何も返さない。
std::shared_ptr<const SurfacePatchSelection> SurfacePatchSelectionCache::FindOwned(const SurfacePatchSurface& surface,
    const SurfacePatchLodSettings& settings, const SurfacePatchView& view)
{
    if (!CacheableInput(surface, settings, view)) {
        Clear();
        return {};
    }
    const SelectionSignature signature = MakeSelectionSignature(surface, settings, view);
    for (auto& entry : m_entries) {
        if (entry.signatureSize != signature.size || entry.signature != signature.words) {
            continue;
        }
        entry.lastUse = ++m_useClock;
        return entry.selection;
    }
    return nullptr;
}

// 選択結果をコピーしてキャッシュに保存する。大きすぎるものは保存しない。
void SurfacePatchSelectionCache::Store(const SurfacePatchSurface& surface,
    const SurfacePatchLodSettings& settings, const SurfacePatchView& view,
    const SurfacePatchSelection& selection)
{
    if (!CacheableInput(surface, settings, view)) {
        Clear();
        return;
    }
    if (selection.patches.size() > MAX_CACHED_PATCHES) {
        return;
    }
    (void)Store(surface, settings, view, SurfacePatchSelection(selection));
}

// 選択結果をキャッシュに保存する (ムーブ版)。同じ署名の古いものは置き換え、件数やパッチ数が上限を超えるなら、最も古く使われたものから捨てる。
std::shared_ptr<const SurfacePatchSelection> SurfacePatchSelectionCache::Store(const SurfacePatchSurface& surface,
    const SurfacePatchLodSettings& settings, const SurfacePatchView& view, SurfacePatchSelection&& selection)
{
    auto owned = std::make_shared<const SurfacePatchSelection>(std::move(selection));
    if (!CacheableInput(surface, settings, view)) {
        Clear();
        return owned;
    }
    const auto capacity = owned->patches.capacity();
    if (capacity > MAX_CACHED_PATCHES) {
        return owned;
    }
    const SelectionSignature signature = MakeSelectionSignature(surface, settings, view);
    for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
        if (it->signatureSize != signature.size || it->signature != signature.words) {
            continue;
        }
        m_cachedPatchCapacity -= it->selection->patches.capacity();
        m_entries.erase(it);
        break;
    }
    while (!m_entries.empty() && (m_entries.size() >= MAX_CACHED_SELECTIONS
        || m_cachedPatchCapacity + capacity > MAX_CACHED_PATCHES)) {
        const auto oldest = std::min_element(m_entries.begin(), m_entries.end(),
            [](const Entry& a, const Entry& b) { return a.lastUse < b.lastUse; });
        m_cachedPatchCapacity -= oldest->selection->patches.capacity();
        m_entries.erase(oldest);
    }
    Entry entry;
    entry.signature = signature.words;
    entry.signatureSize = signature.size;
    entry.selection = owned;
    entry.lastUse = ++m_useClock;
    m_cachedPatchCapacity += capacity;
    m_entries.push_back(std::move(entry));
    return owned;
}

// キャッシュをすべて空にする。
void SurfacePatchSelectionCache::Clear()
{
    m_entries.clear();
    m_cachedPatchCapacity = 0;
    m_useClock = 0;
}

// 別のキャッシュと中身を入れ替える。借りた間だけ実行側のキャッシュへ中身を移し、返すときに戻すのに使う。
void SurfacePatchSelectionCache::Swap(SurfacePatchSelectionCache& other) noexcept
{
    m_entries.swap(other.m_entries);
    std::swap(m_cachedPatchCapacity, other.m_cachedPatchCapacity);
    std::swap(m_useClock, other.m_useClock);
}

bool SurfacePatchSelectionCacheOwner::RetireStaleSlots(const ViewKey& key)
{
    bool busyView = false;
    for (auto& slot : m_slots) {
        const bool sameOwner = slot.occupied && slot.key.resourceOwner == key.resourceOwner;
        const bool sameView = sameOwner && slot.key.view == key.view
            && slot.key.outputId == key.outputId && slot.key.outputGeneration == key.outputGeneration;
        if (sameOwner && (slot.key.resourceEpoch != key.resourceEpoch
            || (sameView && slot.key.sceneGeneration != key.sceneGeneration))) {
            if (slot.inUse) {
                slot.discardOnReturn = true;
            } else {
                slot.cache.Clear();
                slot.occupied = false;
            }
        }
        if (sameView && slot.inUse) {
            busyView = true;
        }
    }
    return busyView;
}

SurfacePatchSelectionCacheOwner::Slot* SurfacePatchSelectionCacheOwner::ChooseSlot(const ViewKey& key)
{
    Slot* chosen = nullptr;
    for (auto& slot : m_slots) {
        if (slot.inUse) {
            continue;
        }
        if (slot.occupied && slot.key == key) {
            return &slot;
        }
        if (!chosen || (!slot.occupied && chosen->occupied)
            || (slot.occupied == chosen->occupied && slot.lastUse < chosen->lastUse)) {
            chosen = &slot;
        }
    }
    return chosen;
}

// ビューごとのキャッシュを借りる。同じ所有者・世代の古いスロットは破棄し、同じビューが使用中なら借りられない (空の Lease になる)。
// 空きの中から、同じキーのスロットか、最も長く使われていないスロットを選んで、実行側のキャッシュへ中身を入れ替える。
SurfacePatchSelectionCacheOwner::Lease::Lease(SurfacePatchSelectionCacheOwner& owner, const ViewKey& key,
    SurfacePatchSelectionCache& execution)
{
    if (owner.RetireStaleSlots(key)) {
        return;
    }
    Slot* chosen = owner.ChooseSlot(key);
    if (!chosen) {
        return;
    }
    if (!chosen->occupied || !(chosen->key == key)) {
        chosen->cache.Clear();
    }
    chosen->key = key;
    chosen->occupied = chosen->inUse = true;
    chosen->discardOnReturn = false;
    chosen->lastUse = ++owner.m_useClock;
    execution.Swap(chosen->cache);
    m_slot = chosen;
    m_execution = &execution;
}

// 借りたキャッシュを返す。中身を元のスロットへ戻し、破棄の印があればそのスロットを空にする。
SurfacePatchSelectionCacheOwner::Lease::~Lease()
{
    if (!m_slot) {
        return;
    }
    m_execution->Swap(m_slot->cache);
    if (m_slot->discardOnReturn) {
        m_slot->cache.Clear();
        m_slot->occupied = false;
        m_slot->discardOnReturn = false;
    }
    m_slot->inUse = false;
}

// キャッシュを借りる窓口。
SurfacePatchSelectionCacheOwner::Lease SurfacePatchSelectionCacheOwner::Borrow(
    const ViewKey& key, SurfacePatchSelectionCache& execution)
{
    return Lease(*this, key, execution);
}

// すべてのスロットを空にする。使用中のものは、返されたときに破棄する。
void SurfacePatchSelectionCacheOwner::Clear()
{
    for (auto& slot : m_slots) {
        if (slot.inUse) {
            slot.discardOnReturn = true;
            continue;
        }
        slot.cache.Clear();
        slot.occupied = false;
    }
}

namespace {

template<class Visitor>
// パッチの格子を 2x2 セルごとの「扇」に分けて、扇ごとに中心と外周の頂点番号を visit へ渡す。
// 外周 8 点のうち、粗い隣に接する辺の途中の頂点は省く。省くことで、細かいパッチと粗い隣パッチの境界に隙間ができない。
void VisitSurfacePatchFans(uint32_t cellsPerPatch, uint8_t coarseEdgeMask, Visitor&& visit)
{
    // 頂点の列数はセル数 + 1。頂点番号は「行 x 列数 + 列」。
    const uint32_t columns = cellsPerPatch + 1u;
    constexpr std::array<std::array<uint32_t, 2>, 8> perimeterOffsets = {{
        {0, 0}, {0, 1}, {0, 2}, {1, 2}, {2, 2}, {2, 1}, {2, 0}, {1, 0}
    }};
    // 2x2 セルの中心から辺を扇状に張る。複数辺の縫合が角で交わっても内部 T 接合を作らない。
    for (uint32_t z = 0; z < cellsPerPatch; z += 2u) {
        for (uint32_t x = 0; x < cellsPerPatch; x += 2u) {
            std::array<uint32_t, 8> perimeter{};
            uint32_t count = 0;
            for (const auto& offset : perimeterOffsets) {
                const uint32_t px = x + offset[0], pz = z + offset[1];
                const bool omitZ = ((px == 0 && (coarseEdgeMask & 1u))
                    || (px == cellsPerPatch && (coarseEdgeMask & 2u))) && (pz & 1u);
                const bool omitX = ((pz == 0 && (coarseEdgeMask & 4u))
                    || (pz == cellsPerPatch && (coarseEdgeMask & 8u))) && (px & 1u);
                if (!omitX && !omitZ) {
                    perimeter[count++] = pz * columns + px;
                }
            }
            const uint32_t center = (z + 1u) * columns + x + 1u;
            visit(center, std::span<const uint32_t>{perimeter.data(), count});
        }
    }
}

} // namespace

// パッチ 1 枚ぶんの三角形リストのインデックスを作る。粗い辺のマスクごとに 16 通りあり、共有して使う。
// 扇ごとに、中心と外周の隣り合う 2 点で三角形を作る。
bool BuildSurfacePatchIndices(uint32_t cellsPerPatch, uint8_t coarseEdgeMask,
                             std::vector<uint32_t>& outIndices)
{
    if (!ValidResolution(cellsPerPatch) || (coarseEdgeMask & ~ALL_EDGES) != 0) {
        return false;
    }
    std::vector<uint32_t> indices;
    indices.reserve(static_cast<size_t>(cellsPerPatch) * cellsPerPatch * 6u);
    VisitSurfacePatchFans(cellsPerPatch, coarseEdgeMask, [&](uint32_t center, std::span<const uint32_t> perimeter) {
        for (size_t edge = 0; edge < perimeter.size(); ++edge) {
            indices.insert(indices.end(), {center, perimeter[edge], perimeter[(edge + 1u) % perimeter.size()]});
        }
    });
    outIndices = std::move(indices);
    return true;
}

// 三角形ストリップ形式のインデックスを作る (リスト形式と同じ面を、より少ないインデックスで)。
// 扇の 8 面を最大 3 面ずつの帯に分け、帯の間を STRIP_CUT で区切る。
bool BuildSurfacePatchStripIndices(uint32_t cellsPerPatch, uint8_t coarseEdgeMask,
    std::vector<uint32_t>& outIndices)
{
    if (!ValidResolution(cellsPerPatch) || (coarseEdgeMask & ~ALL_EDGES) != 0) {
        return false;
    }
    constexpr size_t FACES_PER_STRIP = 3;
    // 8 面の扇は最大 3 本に分かれ、各 Strip に追加 2 頂点と再開値が要る。
    constexpr size_t MAX_INDICES_PER_FAN = 8 + 3 * 3;
    const size_t fansPerAxis = cellsPerPatch / 2u;
    std::vector<uint32_t> indices;
    indices.reserve(fansPerAxis * fansPerAxis * MAX_INDICES_PER_FAN - 1u);
    VisitSurfacePatchFans(cellsPerPatch, coarseEdgeMask, [&](uint32_t center, std::span<const uint32_t> perimeter) {
        const size_t count = perimeter.size();
        // List と同じ扇・面順を保つ。中心を 3 番目に置くと交互の巻き順で連続する 3 面を表せる。
        /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d9/triangle-strips Triangle Strips の面の巻き順。
        for (size_t edge = 0; edge < count; edge += FACES_PER_STRIP) {
            if (!indices.empty()) {
                indices.push_back(STRIP_CUT);
            }
            indices.insert(indices.end(), {perimeter[edge], perimeter[(edge + 1u) % count], center});
            const size_t end = (std::min)(count, edge + FACES_PER_STRIP);
            for (size_t next = edge + 1u; next < end; ++next) {
                indices.push_back(perimeter[(next + 1u) % count]);
            }
        }
    });
    outIndices = std::move(indices);
    return true;
}

// 欠けのない規則的な格子を、1 本の三角形ストリップで作る。行ごとに STRIP_CUT で区切り、列ごとに上下の頂点を交互に並べる。
bool BuildRegularSurfaceStripIndices(uint32_t cellsX, uint32_t cellsZ, std::vector<uint32_t>& outIndices)
{
    if (cellsX == 0 || cellsZ == 0 || cellsX > 512 || cellsZ > 512) {
        return false;
    }
    const uint32_t columns = cellsX + 1u;
    std::vector<uint32_t> strip;
    strip.reserve(static_cast<size_t>(2u * columns + 1u) * cellsZ - 1u);
    for (uint32_t z = 0; z < cellsZ; ++z) {
        if (z != 0) {
            strip.push_back(STRIP_CUT);
        }
        for (uint32_t x = 0; x < columns; ++x) {
            strip.push_back(z * columns + x);
            strip.push_back((z + 1u) * columns + x);
        }
    }
    outIndices = std::move(strip);
    return true;
}

}
