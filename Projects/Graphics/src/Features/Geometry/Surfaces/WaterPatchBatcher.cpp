/// @file    WaterPatchBatcher.cpp
/// @brief   同じ索引を使う連続パッチを 192 byte のインスタンス列へ束ねて描画コールバックへ渡す (GPU 間接描画の準備を含む)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterPatchDraw.hpp"
#include "WaterDrawResources.hpp"
#include <Graphics/Frame/Visibility/GpuGeometrySelection.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <vector>
namespace fbzz::renderer {
namespace {
/// @brief 水面のパッチ (区画) 1 つぶんの、インスタンスごとに変わる情報。GPU のインスタンスバッファに並べて、同じ形のパッチをまとめて 1 回の描画で描くために使う。Water.hlsl の WaterPatchInstance と同じ並びで、192 バイト固定。水域ごと・ビューごとに共通の定数は、共有の WaterCB に残す。
/// @note Water.hlsl の WaterPatchInstance と192 byte単位で同期する。body/viewの定数は共有WaterCBに残す。
struct WaterPatchInstance {
    math::Vector4 rect, cellSize;  ///< パッチの UV 矩形とセル幅。
    std::array<math::Vector4, 4> edgeCellSize, cornerCellSize;  ///< 辺ごと・角ごとのセル幅。
    math::Vector4 morphParams, morphCellSize;  ///< モーフのパラメーターとセル幅。
};
static_assert(sizeof(WaterPatchInstance) == 192);

/// @brief 連続する同一索引のパッチを束ね、束ごとに描画コールバックを呼ぶ。
/// @note 束の切れ目は索引範囲・頂点バッファの変化とカスタムシェーダー用の非インスタンス化パッチ。
class WaterPatchBatcher {
public:
    /// @param[in] input 描く水面入力。
    /// @param[in] view 描画パスのビューの見え方 (カメラ・カリング・描画方式)。
    /// @param[in] enableInstances true なら連続パッチを束ねる。
    /// @param[in] enableGpuGeometry true なら GPU 間接描画の準備を許す。
    /// @param[in] submit 束ごとの描画コールバック。
    WaterPatchBatcher(const RenderWaterInput& input, const ViewVisibility& view, bool enableInstances,
        bool enableGpuGeometry, const WaterDrawSink& submit)
        : m_input(input), m_view(view), m_enableInstances(enableInstances), m_enableGpuGeometry(enableGpuGeometry)
        , m_submit(submit)
    {
        // 視錐台の外にあるパッチも、GPU の視錐台カリングを使う経路でだけ候補に残す。ほかの経路やカスタムシェーダーでは、CPU の可視判定を使う。
        m_gpuCulling = enableGpuGeometry && enableInstances && input.adaptivePatchLod
            && view.geometry.drawMode == GeometryDrawMode::GPU_INDIRECT
            && view.culling.frustumCullingEnabled && view.core.Info().SupportsIndirectDraw();
    }

    /// @brief 錐台外の葉も候補に残す GPU 錐台カリング経路か。
    [[nodiscard]] bool UsesGpuCulling() const { return m_gpuCulling; }

    /// @brief 面ストリップの索引を使ってよいか。
    /// @note カスタム shader と GPU 間接経路は既存の面順序と indexCount / 3 契約を保つ。
    [[nodiscard]] bool UsesStrip(bool allowStrip) const
    {
        return allowStrip && m_enableInstances && m_view.geometry.rasterMode == RasterGeometryMode::TRIANGLE_STRIP
            && m_view.geometry.drawMode != GeometryDrawMode::GPU_INDIRECT;
    }

    /// @brief WaterPatchVisitor が選んだパッチを 1 つ受け取り、束へ積むか即座に描画コールバックへ渡す。
    void Accept(ResourceHandle<BufferTag> vertexBuffer, const WaterRasterIndices& patchIndices, const WaterCB& cb,
        const math::Vector3& low, const math::Vector3& high)
    {
        if (!m_enableInstances || cb.patchCellSize.z <= 0.5f) {
            // 束ねない設定のとき、またはカスタムシェーダー用のパッチ (cellSize.z が 0.5 以下) のときは、溜まっている束を先に出して、このパッチを単独で提出する。
            Flush();
            m_submit(vertexBuffer, patchIndices, cb, ResourceHandle<StructuredBufferTag>{}, 1u, WaterGpuDraw{});
            return;
        }
        // 頂点バッファかインデックス範囲が、溜まっている束と違うときは、束を先に出す。同じ形のパッチだけを 1 つの束にできるため。
        if (!m_instances.empty() && (m_vertices != vertexBuffer || m_indices != patchIndices)) {
            Flush();
        }
        if (m_instances.empty()) {
            m_vertices = vertexBuffer;
            m_indices = patchIndices;
            m_base = cb;
        }
        // パッチの情報を束に追加する。GPU カリングのときは、パッチのローカルの境界も記録する。
        m_instances.push_back(MakeInstance(cb));
        if (m_gpuCulling) {
            m_bounds.push_back({low, high});
        }
    }

    /// @brief 積んでいる束を描画コールバックへ渡して空にする。
    void Flush();

private:
    [[nodiscard]] WaterGpuDraw PrepareGpuDraw(const WaterCB& cb, std::span<const WaterPatchInstance> instances,
        std::span<const std::array<math::Vector3, 2>> bounds, uint32_t indexCount) const;
    [[nodiscard]] static WaterPatchInstance MakeInstance(const WaterCB& cb);
    static void ApplyInstance(WaterCB& cb, const WaterPatchInstance& instance);

    const RenderWaterInput& m_input; ///< 描く水面入力 (借用)。
    ViewVisibility m_view; ///< ビューの見え方 (参照の束なので値で持つ)。
    bool m_enableInstances = false; ///< 連続パッチを束ねるか。
    bool m_enableGpuGeometry = false; ///< GPU 間接描画の準備を許すか。
    bool m_gpuCulling = false; ///< GPU 錐台カリング経路か。
    WaterDrawSink m_submit; ///< 束ごとの描画コールバック。
    ResourceHandle<BufferTag> m_vertices; ///< 積んでいる束の頂点バッファ。
    WaterRasterIndices m_indices; ///< 積んでいる束の索引範囲。
    WaterCB m_base{}; ///< 積んでいる束の先頭パッチの定数。
    std::vector<WaterPatchInstance> m_instances; ///< 積んでいる束のパッチ情報。
    std::vector<std::array<math::Vector3, 2>> m_bounds; ///< GPU カリング用の、束のパッチごとのローカル境界。
};

/// @note LOD は 1 段に固定して、隣のパッチとのつなぎ (バランス・ステッチ) の形をそのまま残す。独立したメッシュなら、汎用の選択サービスが複数の LOD 範囲から選べる。
/// @see Docs/design/gpu-driven-geometry.md
WaterGpuDraw WaterPatchBatcher::PrepareGpuDraw(const WaterCB& cb, std::span<const WaterPatchInstance> instances,
    std::span<const std::array<math::Vector3, 2>> bounds, uint32_t indexCount) const
{
    // パッチの束を、GPU に視錐台カリングさせるための準備をする。結果は、GPU が書く描画引数 (間接描画) と、それを作るコンピュートの呼び出し。使えない設定のときは、空の結果を返す。
    const RenderWaterInput& input = m_input;
    const ViewVisibility& vis = m_view;
    const ViewCore& core = vis.core;
    const RenderViewLayout& layout = core.Layout();
    WaterGpuDraw result;
    // パッチの LOD の自動調整が無効、インデックス数が三角形の数にならない、などのときは、準備しない。
    if (instances.empty() || !input.adaptivePatchLod
        || indexCount == 0 || indexCount % 3u != 0) {
        return result;
    }
    auto& handles = GetWaterDrawResources(core.Resources());
    if (vis.geometry.drawMode != GeometryDrawMode::GPU_INDIRECT
        || bounds.size() != instances.size() || !core.Info().SupportsIndirectDraw()
        || !vis.culling.frustumCullingEnabled || !handles.geometrySelection) {
        return result;
    }
    // 判定ビューの視錐台を取り出し、6 平面とカメラの位置、射影の縮尺、1 セルの目標の大きさ (ピクセル) を、GPU の選択処理へ渡す形に詰める。
    // 判定ビューを組み立てていない入力 (テストなど) では、描くカメラから錐台を作る。
    const auto& cullingFrustum = vis.culling.cullingView.frustum;
    const auto frustum = cullingFrustum ? *cullingFrustum
        : math::Frustum::FromViewProjection(core.GetCamera().GetGpuViewProjection());
    GpuGeometrySelectionView view;
    for (int planeIndex = 0; planeIndex < math::Frustum::PLANE_COUNT; ++planeIndex) {
        const auto plane = frustum.GetPlane(planeIndex);
        view.frustumPlanes[planeIndex] = {plane.normal.x, plane.normal.y, plane.normal.z, plane.distance};
    }
    const float projectionScale = std::abs(core.GetCamera().GetProjectionMatrix().m[1][1])
        * static_cast<float>((std::max)(layout.height, 1u)) * 0.5f;
    view.cameraAndProjectionScale = {core.GetCamera().m_position.x, core.GetCamera().m_position.y,
        core.GetCamera().m_position.z, projectionScale};
    view.projectionMetrics = {projectionScale, input.patchLod.targetCellPixels,
        (std::max)(core.GetCamera().m_near, 0.001f), GetProjectionModeTraits(core.GetCamera().m_projection).shaderFlag};
    const auto& world = cb.worldMatrix;
    const uint32_t cells = input.patchLod.cellsPerPatch;
    // パッチの 1 辺のセル数が範囲外なら使わない。頂点数は、セル数 + 1 の 2 乗。
    if (cells < 2u || cells > 256u) {
        return result;
    }
    const uint32_t vertexCount = (cells + 1u) * (cells + 1u);
    std::vector<GpuGeometryCandidate> candidates;
    candidates.reserve(instances.size());
    // パッチごとに、GPU へ渡す候補 (ワールド空間の境界の箱・LOD の数・インデックス数) を作る。
    for (size_t patchIndex = 0; patchIndex < instances.size(); ++patchIndex) {
        const auto& patch = instances[patchIndex];
        // 境界は、パッチの選択処理が、波による高さの変化と LOD の切り替え (モーフ) の余裕を含めて求めた物をそのまま使う。UV から作り直すと、その余裕が失われる。
        const auto& low = bounds[patchIndex][0];
        const auto& high = bounds[patchIndex][1];
        const auto localCenter = (low + high) * 0.5f;
        const auto localExtents = (high - low) * 0.5f;
        const auto center = world * math::Vector4{localCenter, 1.0f};
        // ローカルの箱を、ワールド行列で変換しても漏れなく囲えるよう、各軸の半径を行列の絶対値から求める (回転しても大きめに囲う)。
        const auto projectRow = [&](uint32_t row) {
            return std::abs(world.m[row][0]) * localExtents.x
                + std::abs(world.m[row][1]) * localExtents.y + std::abs(world.m[row][2]) * localExtents.z;
        };
        const math::Vector3 safeExtents{projectRow(0), projectRow(1), projectRow(2)};
        // 従来の統計 (CPU の可視判定の数) は、診断用の目安として残す。実際に描くかどうかは、GPU が描画引数を作るときに決まる。
        if (frustum.IntersectsAABB({center.x, center.y, center.z}, safeExtents)) {
            ++result.visibleInstancesForStatistics;
        }
        GpuGeometryCandidate candidate;
        candidate.boundsMin = {center.x - safeExtents.x, center.y - safeExtents.y, center.z - safeExtents.z, 0.0f};
        candidate.boundsMax = {center.x + safeExtents.x, center.y + safeExtents.y, center.z + safeExtents.z, 0.0f};
        candidate.lodCount = 1;
        candidate.lods[0] = {indexCount, 0u, 0, vertexCount,
            (std::max)(patch.cellSize.x, patch.cellSize.y), {}};
        candidates.push_back(candidate);
    }
    // GPU のカリング (視錐台との交差判定と LOD 選択) のコンピュートの呼び出しを組み立てる。実行は、後でまとめて行われる。最初の 1 回だけ、使った経路をログに出す。
    (void)handles.geometrySelection->PrepareDispatch(core.Commands(), core.Info(), core.Resources(),
        {view, candidates, indexCount, vertexCount}, result.compute, result.indirect);
    if (result.indirect.indirectArguments.IsValid() && !handles.indirectPathReported) {
        handles.indirectPathReported = true;
        FBZZ_LOG_INFO("Water geometry path: GPU indexed indirect prepared (%u candidates)", result.indirect.candidateCount);
    }
    return result;
}

WaterPatchInstance WaterPatchBatcher::MakeInstance(const WaterCB& cb)
{
    // 定数 (WaterCB) から、パッチ 1 つぶんのインスタンス情報を取り出す。
    WaterPatchInstance instance{cb.patchRect, cb.patchCellSize, {}, {}, cb.patchMorphParams, cb.patchMorphCellSize};
    for (size_t edge = 0; edge < 4; ++edge) {
        instance.edgeCellSize[edge] = cb.patchEdgeCellSize[edge];
        instance.cornerCellSize[edge] = cb.patchCornerCellSize[edge];
    }
    return instance;
}

void WaterPatchBatcher::ApplyInstance(WaterCB& cb, const WaterPatchInstance& instance)
{
    // インスタンス情報を、定数 (WaterCB) へ書き戻す。束ねずに 1 つずつ描くときに使う。
    cb.patchRect = instance.rect;
    cb.patchCellSize = instance.cellSize;
    cb.patchMorphParams = instance.morphParams;
    cb.patchMorphCellSize = instance.morphCellSize;
    for (size_t edge = 0; edge < 4; ++edge) {
        cb.patchEdgeCellSize[edge] = instance.edgeCellSize[edge];
        cb.patchCornerCellSize[edge] = instance.cornerCellSize[edge];
    }
}

void WaterPatchBatcher::Flush()
{
    // 溜まっているパッチの束を提出する。複数あるとき (または GPU 間接描画のとき) は、インスタンスのバッファに書き込み、まとめて 1 回で描く。1 つだけなら、通常の定数のまま描く。
    if (m_instances.empty()) {
        return;
    }
    auto buffer = (m_instances.size() > 1 || (m_enableGpuGeometry
        && m_view.geometry.drawMode == GeometryDrawMode::GPU_INDIRECT))
        ? GetWaterDrawResources(m_view.core.Resources()).patchInstances.Acquire(m_view.core.Resources(), m_instances.size(), sizeof(WaterPatchInstance))
        : ResourceHandle<StructuredBufferTag>{};
    // インスタンスのバッファが借りられたときは、束全体を 1 回の描画コールバックで提出する。借りられなければ、パッチごとに提出する。
    if (buffer.IsValid()) {
        m_view.core.Resources().Update(buffer, m_instances.data(), m_instances.size() * sizeof(WaterPatchInstance));
        auto cb = m_base;
        cb.patchCellSize.z = 2.0f;
        const auto gpu = m_gpuCulling
            ? PrepareGpuDraw(cb, m_instances, m_bounds, m_indices.count) : WaterGpuDraw{};
        m_submit(m_vertices, m_indices, cb, buffer, static_cast<uint32_t>(m_instances.size()), gpu);
    } else {
        for (const auto& instance : m_instances) {
            auto cb = m_base;
            ApplyInstance(cb, instance);
            m_submit(m_vertices, m_indices, cb, ResourceHandle<StructuredBufferTag>{}, 1u, WaterGpuDraw{});
        }
    }
    m_instances.clear();
    m_bounds.clear();
}
}

void VisitWaterPatchDraws(const RenderWaterInput& input, const ViewVisibility& view, RenderPassOutputs& out,
    const WaterDrawOptions& drawOptions, const WaterDrawSink& submit)
{
    // 水面のパッチを選んで (WaterPatchVisitor)、同じ形のパッチを束ね (WaterPatchBatcher)、束ごとに描画コールバック (submit) を呼ぶ。色の描画・媒質のアトラス・選択マスクなど、水面を描くすべてのパスが共通で使う入口。
    WaterPatchBatcher batcher(input, view, drawOptions.enableInstances, drawOptions.enableGpuGeometry, submit);
    WaterPatchVisitOptions options;
    options.countStatistics = drawOptions.countStatistics;
    options.cameraOverride = drawOptions.cameraOverride;
    options.viewportHeight = drawOptions.viewportHeight;
    options.allowFarOcean = drawOptions.allowFarOcean;
    options.lodCameraOverride = drawOptions.lodCameraOverride;
    options.gpuCulling = batcher.UsesGpuCulling();
    options.useStrip = batcher.UsesStrip(drawOptions.allowStrip);
    WaterPatchVisitor visitor(input, view, out, options);
    visitor.Visit([&](ResourceHandle<BufferTag> vertexBuffer, const WaterRasterIndices& patchIndices, const WaterCB& cb,
        const math::Vector3& low, const math::Vector3& high) {
        batcher.Accept(vertexBuffer, patchIndices, cb, low, high);
    });
    batcher.Flush();
}
}
