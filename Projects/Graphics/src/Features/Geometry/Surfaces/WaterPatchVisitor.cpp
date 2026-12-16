/// @file    WaterPatchVisitor.cpp
/// @brief   水面パッチの選択 (クラスター・四分木パッチ・固定チャンク) と、波の変位込みの視錐台・遮蔽判定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterPatchDraw.hpp"
#include "WaterHorizonDomain.hpp"
#include <Graphics/Features/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterGrid.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchMorph.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
namespace fbzz::renderer {

bool WaterPatchVisitor::IsAabbVisible(const math::Frustum& frustum, const math::Matrix4& world,
    const math::Vector3& localMin, const math::Vector3& localMax, const WaterWaveMargin& margin)
{
    // 水面のパッチの箱 (ローカル空間の AABB) が、視錐台 (カメラに見える空間) と交差するかを返す。波で水面が動く分の余白 (margin) を足して判定する。
    const math::Vector3 localCenter = {
        (localMin.x + localMax.x) * 0.5f,
        (localMin.y + localMax.y) * 0.5f,
        (localMin.z + localMax.z) * 0.5f,
    };
    const math::Vector3 localExtents = {
        (localMax.x - localMin.x) * 0.5f,
        (localMax.y - localMin.y) * 0.5f,
        (localMax.z - localMin.z) * 0.5f,
    };

    const math::Vector4 center =
        world * math::Vector4{ localCenter.x, localCenter.y, localCenter.z, 1.0f };
    // 回転した箱を、ワールド軸に平行な箱で包み直す。行列の各行の絶対値を、箱の半径に掛けると求まる。
    auto projectRow = [&](int row) {
        return std::abs(world.m[row][0]) * localExtents.x
             + std::abs(world.m[row][1]) * localExtents.y
             + std::abs(world.m[row][2]) * localExtents.z;
    };
    // 波による動きは、ワールド空間の変位として加わるので、変換後の箱に、水平方向と垂直方向の余白を足す。
    const math::Vector3 extents = { projectRow(0) + margin.horizontal,
        projectRow(1) + margin.vertical, projectRow(2) + margin.horizontal };
    return frustum.IntersectsAABB({ center.x, center.y, center.z }, extents);
}

/// @brief 頂点シェーダーが行う「カメラの周りに格子を集める」写像を、チャンクの境界の箱へ同じように適用する。
/// @note 格子の集まり方はビューごとに違う。抽出時の等間隔の箱で判定すると、近くのチャンクを誤って捨ててしまう。
/// @see https://developer.nvidia.com/gpugems/gpugems2/part-ii-shading-lighting-and-shadows/chapter-18-using-vertex-texture-displacement GPU Gems 2 Chapter 18, camera-centered grid
void WaterPatchVisitor::FocusChunkBounds(const RenderWaterInput& input, const math::Vector2& focus,
    math::Vector3& outMin, math::Vector3& outMax)
{
    // 有限格子 (水面を、カメラの近くで細かく、遠くで粗くした格子) で、チャンクの箱がどこへ動くかを求め、箱の範囲を書き換える。格子を使わない設定のときは何もしない。
    if (input.constants.gridParams.x <= 0.5f) {
        return;
    }
    const auto& world = input.constants.worldMatrix;
    const math::Vector3 axisX = { world.m[0][0], world.m[1][0], world.m[2][0] };
    const math::Vector3 axisZ = { world.m[0][2], world.m[1][2], world.m[2][2] };
    // 1 つの軸について、箱の両端の位置を、格子の写像で変換する。変換後は、1 セルぶん外へ広げる。CPU と GPU の丸めで、中心の量子化が 1 セルずれても、見えるチャンクを捨てないため。
    auto mapAxis = [&](float minimum, float maximum, float extent, const math::Vector3& axis,
                       uint32_t resolution, float axisFocus) {
        const float axisScale = (std::max)(axis.Length(), 1.0e-4f);
        const float nearCellSize = input.constants.gridParams.y / axisScale;
        // CPU/GPU の積和の丸めで中心の量子化が 1 セル違っても、見えるチャンクを捨てない。
        return math::Vector2{
            WaterGridAxisPosition(minimum / extent + 0.5f, extent, resolution, axisFocus, nearCellSize) - nearCellSize,
            WaterGridAxisPosition(maximum / extent + 0.5f, extent, resolution, axisFocus, nearCellSize) + nearCellSize
        };
    };
    const auto x = mapAxis(outMin.x, outMax.x, input.aabbMax.x - input.aabbMin.x, axisX,
                           static_cast<uint32_t>(input.constants.gridParams.z), focus.x);
    const auto z = mapAxis(outMin.z, outMax.z, input.aabbMax.z - input.aabbMin.z, axisZ,
                           static_cast<uint32_t>(input.constants.gridParams.w), focus.y);
    outMin.x = x.x;
    outMax.x = x.y;
    outMin.z = z.x;
    outMax.z = z.y;
}

void WaterPatchVisitor::SetPatchConstants(WaterCB& cb, const SurfacePatch& patch, uint32_t cellsPerPatch)
{
    // パッチの情報 (UV の範囲・セルの大きさ・辺と角のセルの大きさ) を、シェーダーに渡す定数 (WaterCB) へ書く。辺と角のセルの大きさは、隣のパッチと粗さが違うときに、つなぎ目を合わせるために使う。
    cb.patchRect = {patch.uvMin.x, patch.uvMin.y, patch.uvMax.x, patch.uvMax.y};
    cb.patchCellSize = {patch.cellSize.x, patch.cellSize.y, 1.0f, static_cast<float>(cellsPerPatch)};
    for (size_t edge = 0; edge < 4; ++edge) {
        cb.patchEdgeCellSize[edge] = {patch.edgeCellSize[edge].x, patch.edgeCellSize[edge].y, 0.0f, 0.0f};
        cb.patchCornerCellSize[edge] = {patch.cornerCellSize[edge].x, patch.cornerCellSize[edge].y, 0.0f, 0.0f};
    }
}

void WaterPatchVisitor::SetPatchMorphConstants(WaterCB& cb, const SurfacePatch& patch,
    const SurfacePatchLodSettings& settings, bool enabled, uint8_t axisMask)
{
    // パッチのモーフ (LOD の切り替わりで、頂点を少しずつ動かして滑らかにつなぐ処理) の設定を、定数へ書く。
    cb.patchMorphParams = {enabled ? 1.0f : 0.0f, settings.morphTransitionWidth,
        static_cast<float>(patch.depth), static_cast<float>(axisMask)};
    cb.patchMorphCellSize = {patch.morphCellSize.x, patch.morphCellSize.y, 0.0f, 0.0f};
}

WaterRasterIndices WaterPatchVisitor::SelectRasterIndices(ResourceHandle<BufferTag> list, uint32_t listCount,
    const WaterStripIndices& strip, bool useStrip)
{
    // 描画に使うインデックスを選ぶ。ストリップが使えるときはトライアングルストリップ用を、そうでなければ通常の三角形リスト用を返す。
    if (useStrip && strip.buffer.IsValid() && strip.count >= 3u) {
        return {strip.buffer, strip.count, listCount / 3u};
    }
    return {list, listCount};
}

/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/water-meshing-system-and-surface-rendering-in-unreal-engine View-dependent water mesh density.
/// @note 誤差には、シェーダーの変位の 2 つのサンプルの両方を含める。近クリップ面をまたぐクラスターは、必ず細かい分割を残す。
bool WaterPatchVisitor::ClusterErrorFits(const WaterSurfaceCluster& cluster, const ClusterProjection& projection,
    const WaterWaveMargin& margin, float maximumErrorPixels)
{
    const math::Matrix4& localToClip = projection.localToClip;
    const math::Matrix4& worldToClip = projection.worldToClip;
    const uint32_t width = projection.width;
    const uint32_t height = projection.height;
    // 水面のクラスター (三角形のまとまり) を、画面上の誤差 (ピクセル) が許容内で、粗い形のまま描いてよいかを返す。
    // クリップ空間で、クラスターの箱・形状の誤差・波の余白を、行ごとに求め、画面上の最大の誤差を計算する。
    const auto center = (cluster.boundsMin + cluster.boundsMax) * 0.5f;
    const auto extent = (cluster.boundsMax - cluster.boundsMin) * 0.5f;
    std::array<float, 4> clipCenter{}, clipExtent{}, clipError{};
    for (size_t row = 0; row < 4; ++row) {
        const float* local = localToClip.m[row];
        const float* world = worldToClip.m[row];
        const float wave = (std::abs(world[0]) + std::abs(world[2])) * margin.horizontal
            + std::abs(world[1]) * margin.vertical;
        clipCenter[row] = local[0] * center.x + local[1] * center.y + local[2] * center.z + local[3];
        clipExtent[row] = std::abs(local[0]) * extent.x + std::abs(local[1]) * extent.y
            + std::abs(local[2]) * extent.z;
        clipError[row] = math::Vector3{local[0], local[1], local[2]}.Length() * cluster.error + 2.0f * wave;
    }
    // カメラに近すぎる (近クリップ面をまたぐ) と、誤差を正しく見積もれないので、偽を返す。
    const float minW = clipCenter[3] - clipExtent[3];
    if (!(minW > clipError[3] + 1.0e-6f)
        || !(minW - clipCenter[2] > clipExtent[2] + clipError[2] + clipError[3])) {
        return false;
    }
    // クリップ空間の誤差を、画面のピクセル数に直す。
    const auto pixelError = [&](size_t row, uint32_t size) {
        const float maxNdc = (std::abs(clipCenter[row]) + clipExtent[row]) / minW;
        return (clipError[row] + maxNdc * clipError[3]) * (0.5f * static_cast<float>(size))
            / (minW - clipError[3]);
    };
    const float error = std::hypot(pixelError(0, width), pixelError(1, height));
    return std::isfinite(error) && error <= maximumErrorPixels;
}

WaterPatchVisitor::WaterPatchVisitor(const RenderWaterInput& input, const ViewVisibility& view, RenderPassOutputs& out,
    const WaterPatchVisitOptions& options)
    : m_input(input)
    , m_view(view)
    , m_out(out)
    , m_options(options)
    , m_lodCamera(options.lodCameraOverride ? *options.lodCameraOverride
        : (options.cameraOverride ? *options.cameraOverride : view.core.GetCamera()))
    , m_cb(input.constants)
{
    // 水面のパッチを選ぶ処理を準備する。使うカメラ (別カメラの指定があればそれ) と視錐台を決め、WVP 行列 (ワールド・ビュー・射影の合成) を作る。
    // 別カメラのときは、TAA のジッターを付けない。
    const RenderViewLayout& layout = view.core.Layout();
    const Camera* cameraOverride = options.cameraOverride;
    const Camera& camera = cameraOverride ? *cameraOverride : view.core.GetCamera();
    m_frustumEnabled = cameraOverride != nullptr || view.culling.frustumCullingEnabled;
    m_lodViewportHeight = options.viewportHeight == 0 ? layout.height : options.viewportHeight;
    const auto& cullingFrustum = view.culling.cullingView.frustum;
    m_frustum = !cameraOverride && cullingFrustum ? &*cullingFrustum : nullptr;
    if (!m_frustum) {
        m_computedFrustum.emplace(math::Frustum::FromViewProjection(camera.GetGpuViewProjection()));
        m_frustum = &*m_computedFrustum;
    }
    m_cb.wvpMatrix = MakeJitteredProjection(camera, cameraOverride ? 0.0f : layout.taaJitterNdcX,
        cameraOverride ? 0.0f : layout.taaJitterNdcY) * camera.GetViewMatrix() * m_cb.worldMatrix;
}

bool WaterPatchVisitor::IsOccluded(const math::Vector3& low, const math::Vector3& high, float margin,
    bool includedInStatistics)
{
    // パッチの箱が、手前の不透明な物に隠れているかを返す。別カメラのときは遮蔽判定を使わない。隠れているときは、統計に数える。
    if (m_options.cameraOverride || !IsViewAabbOccluded(m_view, m_cb.worldMatrix, low, high, margin)) {
        return false;
    }
    if (m_options.countStatistics && includedInStatistics) {
        ++m_out.stats.occlusionCulled;
    }
    return true;
}

void WaterPatchVisitor::Visit(const WaterPatchSink& submit)
{
    // 水面のパッチを選んで、sink に渡す。クラスター方式が使えれば使い、無ければ、パッチ自動調整 (LOD) の方式、さらに無ければ固定のチャンク方式で選ぶ。
    if (VisitClusters(submit)) {
        return;
    }
    if (m_input.adaptivePatchLod) {
        VisitAdaptivePatches(submit);
        return;
    }
    VisitChunks(submit);
}

void WaterPatchVisitor::SelectClusters(std::vector<const WaterSurfaceCluster*>& selected, uint32_t& selectedFineIndices)
{
    // クラスターは、子孫が親の前に並んでいる。後ろから順に見て、視錐台の外・手前の物に隠れた物は、その子孫ごと飛ばす。葉 (最も細かい) か、誤差が許容内なら、そのクラスターを選び、その子孫を飛ばす。
    const RenderWaterInput& input = m_input;
    const RenderViewLayout& layout = m_view.core.Layout();
    RenderPassOutputs& out = m_out;
    WaterCB& cb = m_cb;
    const bool countStatistics = m_options.countStatistics;
    const bool frustumEnabled = m_frustumEnabled;
    const math::Frustum* frustum = m_frustum;
    const Camera& lodCamera = m_lodCamera;
    const auto& clusters = *input.surfaceClusters;
    const auto worldToClip = lodCamera.GetGpuViewProjection();
    const auto localToClip = worldToClip * cb.worldMatrix;
    const float waveRadius = std::hypot(input.margin.horizontal * std::sqrt(2.0f), input.margin.vertical);
    for (size_t end = clusters.size(); end > 0;) {
        const auto& cluster = clusters[end - 1];
        if (countStatistics) {
            ++out.stats.totalObjects;
        }
        if (frustumEnabled && !IsAabbVisible(*frustum, cb.worldMatrix,
                cluster.boundsMin, cluster.boundsMax, input.margin)) {
            if (countStatistics) {
                ++out.stats.frustumCulled;
            }
        } else if (!IsOccluded(cluster.boundsMin, cluster.boundsMax, waveRadius)) {
            const bool leaf = cluster.firstDescendant == end - 1;
            if (leaf || ClusterErrorFits(
                    cluster, {localToClip, worldToClip, layout.width, m_lodViewportHeight}, input.margin,
                    input.surfaceClusterErrorPixels)) {
                selected.push_back(&cluster);
                if (leaf) {
                    selectedFineIndices += cluster.indexCount;
                }
                end = cluster.firstDescendant;
                continue;
            }
            --end;
            continue;
        }
        // 親が不採用なら、その子孫も含めて不採用 (親は子孫をすべて包んでいる)。
        end = cluster.firstDescendant;
    }
}

void WaterPatchVisitor::SubmitClusterRanges(const WaterPatchSink& submit,
    std::vector<const WaterSurfaceCluster*>& selected, ResourceHandle<BufferTag> vertexBuffer, const RenderWaterPatch& patch)
{
    // 選んだクラスターを、インデックスの位置の順に並べ、隣り合うものを 1 つの範囲にまとめて提出する。描画の回数を減らすため。
    std::sort(selected.begin(), selected.end(), [](const auto* a, const auto* b) {
        return a->startIndex < b->startIndex;
    });
    WaterRasterIndices range{m_input.surfaceClusterIndices};
    for (const auto* cluster : selected) {
        if (range.count && range.startIndex + range.count != cluster->startIndex) {
            submit(vertexBuffer, range, m_cb, patch.aabbMin, patch.aabbMax);
            range.count = 0;
        }
        if (!range.count) {
            range.startIndex = cluster->startIndex;
        }
        range.count += cluster->indexCount;
    }
    if (range.count) {
        submit(vertexBuffer, range, m_cb, patch.aabbMin, patch.aabbMax);
    }
}

bool WaterPatchVisitor::VisitClusters(const WaterPatchSink& submit)
{
    // クラスター (三角形のまとまりの階層) を使う方式。画面上の誤差が許容内になる最も粗いクラスターを選び、連続する範囲をまとめて sink へ渡す。使えない水面のときは偽を返す。
    const RenderWaterInput& input = m_input;
    const RenderViewLayout& layout = m_view.core.Layout();
    WaterCB& cb = m_cb;
    // クラスターの情報があり、パッチが 1 つで、画面の大きさが有効なときだけ使う。
    const bool hasClusters = input.surfaceClusters
        && !input.surfaceClusters->empty() && input.surfaceClusterIndices.IsValid()
        && input.patches.size() == 1u && layout.width > 0 && m_lodViewportHeight > 0;
    if (!hasClusters) {
        return false;
    }
    FBZZ_PROFILE_SCOPE("WaterRender::ClusterSelection");
    const auto& patch = input.patches.front();
    const auto& clusters = *input.surfaceClusters;
    const auto vertexBuffer = input.surfaceClusterVertices.IsValid()
        ? input.surfaceClusterVertices : patch.vertexBuffer;
    cb.patchCellSize = {};
    std::vector<const WaterSurfaceCluster*> selected;
    selected.reserve(clusters.size() / 2 + 1);
    uint32_t selectedFineIndices = 0;
    SelectClusters(selected, selectedFineIndices);
    // 最も細かい分割がすべて選ばれたときは、元の三角形の並びのまま 1 回で描く。波で重なる水面で、描く順序を元と変えないため。
    if (selectedFineIndices == patch.indexCount) {
        submit(patch.vertexBuffer, WaterRasterIndices{patch.indexBuffer, patch.indexCount},
            cb, patch.aabbMin, patch.aabbMax);
        return true;
    }
    SubmitClusterRanges(submit, selected, vertexBuffer, patch);
    return true;
}

namespace {

/// @brief 地形選択用の視点を作る。遠方の海で LOD 用カメラを別に渡されたときは、そのカメラの視錐台で選び直す (視錐台は lodFrustum に保持する)。
SurfacePatchView MakeSelectionView(const SurfacePatchView& view, bool useLodCameraFrustum, bool frustumCullingEnabled,
    const Camera& lodCamera, std::optional<math::Frustum>& lodFrustum)
{
    SurfacePatchView selectionView = view;
    selectionView.includeCulledPatches = true;
    if (useLodCameraFrustum) {
        selectionView.frustum = nullptr;
        if (frustumCullingEnabled) {
            lodFrustum.emplace(math::Frustum::FromViewProjection(lodCamera.GetGpuViewProjection()));
            selectionView.frustum = &*lodFrustum;
        }
    }
    return selectionView;
}

/// @brief シェーダーに渡す定数 (遠方の海・モーフ用のカメラ情報・LOD の指標) を書く。
void WriteViewConstants(WaterCB& cb, const RenderWaterInput& input, const SurfacePatchView& view,
    const SurfacePatchLodSettings& patchLod, bool horizon)
{
    cb.gridParams.x = 0.0f;
    const float farOcean = horizon ? 1.0f : 0.0f;
    cb.farOceanParams = {farOcean, farOcean, input.farOceanRippleFadeDistance, 0.0f};
    cb.patchMorphView = {view.cameraPosition.x, view.cameraPosition.y, view.cameraPosition.z,
        view.projectionScalePixels};
    cb.patchMorphForward = {view.cameraForward.x, view.cameraForward.y, view.cameraForward.z,
        view.orthographic ? 1.0f : 0.0f};
    cb.patchMorphMetric = {view.minProjectionDistance, patchLod.targetCellPixels,
        patchLod.nearDistance, patchLod.nearCellSize};
}
/// @brief パッチの選択に渡す水面の情報 (ローカルの範囲・ワールド行列・高さの範囲・水平方向の変位) を作る。
/// @param[in] input 水面入力。
/// @param[in] world 水面のローカルからワールドへの行列。
/// @param[out] axisScale 水面の X 軸・Z 軸のワールドでの拡大率。遠方の海の領域の計算で使う。
SurfacePatchSurface MakeWaterPatchSurface(const RenderWaterInput& input, const math::Matrix4& world, math::Vector2& axisScale)
{
    SurfacePatchSurface surface;
    surface.localMin = {input.aabbMin.x, input.aabbMin.z};
    surface.localMax = {input.aabbMax.x, input.aabbMax.z};
    surface.worldMatrix = world;
    const math::Vector3 axisY{world.m[0][1], world.m[1][1], world.m[2][1]};
    const float inverseHeightScale = 1.0f / (std::max)(axisY.Length(), 1.0e-6f);
    surface.minHeight = -input.margin.vertical * inverseHeightScale;
    surface.maxHeight = input.margin.vertical * inverseHeightScale;
    const math::Vector3 axisX{world.m[0][0], world.m[1][0], world.m[2][0]};
    const math::Vector3 axisZ{world.m[0][2], world.m[1][2], world.m[2][2]};
    axisScale = math::Vector2{axisX.Length(), axisZ.Length()};
    surface.horizontalDisplacement = input.margin.horizontal
        / (std::max)((std::min)(axisScale.x, axisScale.y), 1.0e-6f);
    return surface;
}

/// @brief パッチの選択に渡す視点の情報 (カメラの位置・向き・射影の縮尺・画面の高さ・視錐台) を作る。
/// @param[in] lodCamera LOD の選択に使うカメラ。
/// @param[in] viewportHeight LOD の計算に使う画面の高さ [px]。
/// @param[in] frustum 使う視錐台。カリングしないときは nullptr。
SurfacePatchView MakeLodSurfaceView(const Camera& lodCamera, uint32_t viewportHeight, const math::Frustum* frustum)
{
    const auto projection = lodCamera.GetProjectionMatrix();
    SurfacePatchView view;
    view.cameraPosition = lodCamera.m_position;
    view.cameraForward = lodCamera.GetForward().Normalized();
    view.projectionScalePixels = std::abs(projection.m[1][1]) * static_cast<float>((std::max)(viewportHeight, 1u)) * 0.5f;
    view.viewportHeight = viewportHeight;
    view.minProjectionDistance = (std::max)(lodCamera.m_near, 0.001f);
    view.orthographic = IsOrthographicProjection(lodCamera.m_projection);
    view.frustum = frustum;
    return view;
}

/// @brief パッチの選択結果を、同じ条件のものがあればキャッシュから、無ければ計算して保存して返す。選択に失敗したら nullptr。
/// @note キャッシュが借用されていない (null) ときは保存せず、計算した結果をその呼び出しの間だけ持つ。
std::shared_ptr<const SurfacePatchSelection> ResolveSurfacePatchSelection(const RenderCullingState& culling,
    const SurfacePatchSurface& surface, const SurfacePatchLodSettings& patchLod, const SurfacePatchView& selectionView)
{
    SurfacePatchSelectionCache* cache = culling.surfacePatchSelectionCache;
    if (cache) {
        auto selection = cache->FindOwned(surface, patchLod, selectionView);
        if (selection) {
            return selection;
        }
    }
    SurfacePatchSelection computedSelection;
    if (!SelectSurfacePatches(surface, patchLod, selectionView, computedSelection)) {
        return nullptr;
    }
    if (!cache) {
        return std::make_shared<const SurfacePatchSelection>(std::move(computedSelection));
    }
    return cache->Store(surface, patchLod, selectionView, std::move(computedSelection));
}
} // namespace

void WaterPatchVisitor::SubmitAdaptivePatches(const WaterPatchSink& submit, const SurfacePatchSelection& selection,
    const SurfacePatchSurface& surface, const SurfacePatchView& view, const SurfacePatchLodSettings& patchLod)
{
    // 選ばれたパッチごとに、視錐台・遮蔽で可視判定し、見えるものだけ、定数とインデックスを設定して sink へ渡す。GPU カリングの経路では、視錐台の外のパッチも、GPU が決めるので、残して渡す。
    const RenderWaterInput& input = m_input;
    RenderPassOutputs& out = m_out;
    WaterCB& cb = m_cb;
    const bool countStatistics = m_options.countStatistics;
    const bool gpuCulling = m_options.gpuCulling;
    const bool useStrip = m_options.useStrip;
    for (const auto& patch : selection.patches) {
        // 選択と描画は変位・モーフ込みの同じ保守的な境界を使う。
        const bool frustumRejected = !IsSurfacePatchVisible(surface, patch, view);
        const bool selected = view.includeCulledPatches || !frustumRejected;
        if (!gpuCulling && !selected) {
            continue;
        }
        if (countStatistics && selected) {
            ++out.stats.totalObjects;
        }
        if (frustumRejected) {
            if (countStatistics && selected) {
                ++out.stats.frustumCulled;
            }
            if (!gpuCulling) {
                continue;
            }
        }
        const auto mask = patch.coarseEdgeMask;
        if (IsOccluded(patch.aabbMin, patch.aabbMax, 0.0f, selected && !frustumRejected)) {
            continue;
        }
        if (mask >= input.patchIndexBuffers.size() || !input.patchIndexBuffers[mask].IsValid()) {
            continue;
        }
        SetPatchConstants(cb, patch, patchLod.cellsPerPatch);
        SetPatchMorphConstants(cb, patch, patchLod, input.patchMorphEnabled, SURFACE_MORPH_AXIS_BOTH);
        const auto indices = SelectRasterIndices(input.patchIndexBuffers[mask],
            input.patchIndexCounts[mask], input.patchStrips[mask], useStrip);
        submit(input.patchVertexBuffer, indices, cb, patch.aabbMin, patch.aabbMax);
    }
}

void WaterPatchVisitor::VisitAdaptivePatches(const WaterPatchSink& submit)
{
    // パッチ自動調整 (LOD) の方式。カメラからの距離や画面上の大きさに合わせて、パッチの細かさを決め、視錐台・遮蔽でカリングしながら、sink へ渡す。遠方の海がある場合は、その範囲も含めて選ぶ。
    const RenderWaterInput& input = m_input;
    WaterCB& cb = m_cb;
    const bool allowFarOcean = m_options.allowFarOcean;
    const Camera* lodCameraOverride = m_options.lodCameraOverride;
    const Camera& lodCamera = m_lodCamera;
    if (!input.patchVertexBuffer.IsValid()) {
        return;
    }
    // パッチの選択に渡す、水面の情報 (ローカルの範囲・ワールド行列・高さの範囲・水平方向の変位) を作る。
    math::Vector2 axisScale;
    SurfacePatchSurface surface = MakeWaterPatchSurface(input, cb.worldMatrix, axisScale);
    math::Vector2 outerMin, outerMax;
    const bool horizon = allowFarOcean && ResolveWaterHorizonRectangle(input, lodCamera, outerMin, outerMax);
    if (horizon && !ResolveHorizonPatchDomain(outerMin, outerMax, axisScale, surface, cb.horizonPatchDomain)) {
        return;
    }
    // パッチの選択に渡す、視点の情報 (カメラの位置・向き・射影の縮尺・画面の高さ・視錐台) を作る。
    const SurfacePatchView view = MakeLodSurfaceView(lodCamera, m_lodViewportHeight, m_frustumEnabled ? m_frustum : nullptr);
    std::optional<math::Frustum> lodFrustum;
    const SurfacePatchView selectionView = MakeSelectionView(view, horizon && lodCameraOverride, m_view.culling.frustumCullingEnabled,
        lodCamera, lodFrustum);
    SurfacePatchLodSettings patchLod = input.patchLod;
    patchLod.morphEnabled = input.patchMorphEnabled;
    // 選択の結果は、同じ条件のものがあれば、キャッシュから使い回す。無ければ計算して保存する。
    const auto selection = ResolveSurfacePatchSelection(m_view.culling, surface, patchLod, selectionView);
    if (!selection) {
        return;
    }
    // シェーダーに渡す定数 (遠方の海・モーフ用のカメラ情報・LOD の指標) を書く。
    WriteViewConstants(cb, input, view, patchLod, horizon);
    SubmitAdaptivePatches(submit, *selection, surface, view, patchLod);
}

void WaterPatchVisitor::VisitChunks(const WaterPatchSink& submit)
{
    // 固定のチャンク方式。パッチ自動調整を使わない水面で、あらかじめ作ったチャンクごとに、視錐台・遮蔽で可視判定して sink へ渡す。
    const RenderWaterInput& input = m_input;
    RenderPassOutputs& out = m_out;
    WaterCB& cb = m_cb;
    const bool countStatistics = m_options.countStatistics;
    const bool useStrip = m_options.useStrip;
    const bool frustumEnabled = m_frustumEnabled;
    const math::Frustum* frustum = m_frustum;
    const Camera& lodCamera = m_lodCamera;
    math::Vector2 focus{};
    // 有限格子を使う水面は、格子をカメラの周りに集めるための中心 (focus) を求め、定数に書く。
    if (cb.gridParams.x > 0.5f) {
        focus = ResolveWaterGridFocus(cb.worldMatrix, lodCamera.m_position, lodCamera.GetForward(),
            {cb.gridParams.z, cb.gridParams.w}, cb.gridParams.y);
        cb.waveShapeParams.z = focus.x;
        cb.waveShapeParams.w = focus.y;
    }
    cb.patchCellSize = {};
    for (const auto& patch : input.patches) {
        if (countStatistics) {
            ++out.stats.totalObjects;
        }
        auto low = patch.aabbMin, high = patch.aabbMax;
        FocusChunkBounds(input, focus, low, high);
        if (frustumEnabled && !IsAabbVisible(*frustum, cb.worldMatrix, low, high, input.margin)) {
            if (countStatistics) {
                ++out.stats.frustumCulled;
            }
            continue;
        }
        if (IsOccluded(low, high, std::sqrt(2.0f * input.margin.horizontal * input.margin.horizontal
            + input.margin.vertical * input.margin.vertical))) {
            continue;
        }
        const auto indices = SelectRasterIndices(patch.indexBuffer, patch.indexCount, patch.strip, useStrip);
        submit(patch.vertexBuffer, indices, cb, low, high);
    }
}
}
