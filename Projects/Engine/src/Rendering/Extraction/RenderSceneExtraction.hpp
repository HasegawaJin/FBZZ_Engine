/// @file    RenderSceneExtraction.hpp
/// @brief   ジオメトリの生成・共有とビュー別の描画入力をつなぐ内部境界。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include <Engine/Rendering/Extraction/ViewRenderInputs.hpp>
#include <optional>
#include <span>

namespace fbzz::renderer { struct Mesh; }

namespace fbzz::scene {
class GameObject;
class RenderSelectionLookup;

namespace render_extraction_detail {
class MaterialDemandTraceScope;
class RenderMaterialResolver;

/// @note 静的メッシュが途中に混ざり得る、スキンド物体を包含する半開区間。
struct SkinnedObjectRange {
    std::size_t begin = 0;
    std::size_t end = 0;
};

struct GeometryBuildOptions {
    const renderer::ResourceManager* resources = nullptr;
    bool rayTracingInputs = false;
    bool extractItemMaterialState = true;
    bool fuseColorEligibility = false;
    renderer::ResourceHandle<renderer::ConstantBufferTag> identityPalette{}; ///< 骨を持たない物体へ与える恒等パレット。
};

struct FrameGeometryView {
    std::shared_ptr<renderer::RenderInputs> snapshot;
    std::optional<SkinnedObjectRange> skinnedObjects;
};

/// @note 既知の空集合は known が true で indices が null。未知のスナップショットは走査で補う。
struct PreparedSnapshotLookup {
    bool known = false;
    std::shared_ptr<const std::vector<uint32_t>> indices;
};

[[nodiscard]] uint64_t NextRenderSnapshotSerial();
void ShareMeshGeometryForViewCompletion(renderer::RenderInputs& snapshot);
/// @param[in] previous 元の公開版。メッシュ項目以外の入力を新しい版と共有する。
[[nodiscard]] std::shared_ptr<renderer::RenderInputs> ForkRenderInputsForMeshCompletion(
    const std::shared_ptr<const renderer::RenderInputs>& previous);
/// @note GPU 操作と材質ロードを行わず、全レイヤーの候補・姿勢・資源ハンドルを抽出する。更新・スキニング完了後に呼ぶ。
/// @param[in,out] output 空の描画入力。既に確保した項目と姿勢の配列容量は再利用する。
FBZZ_ENGINE_API void BuildSceneMeshInputs(renderer::RenderInputs& output, Scene& scene, uint64_t frameStamp,
    const GeometryBuildOptions& options, uint64_t* staticGeometryRevision = nullptr,
    SkinnedObjectRange* skinnedObjects = nullptr);
[[nodiscard]] FrameGeometryView GetOrBuildViewMeshInputs(const RenderViewInputs& context, RenderFrameGeometryCache* frameCache,
    bool rayTracingInputs, renderer::ResourceEpoch resourceEpoch);
[[nodiscard]] renderer::RenderMeshItem ExtractMesh(const math::Matrix4& world, float maximumScale,
    const renderer::Mesh& mesh);
[[nodiscard]] renderer::RenderMeshItem ExtractMesh(GameObject& owner, const renderer::Mesh& mesh);
[[nodiscard]] std::vector<uint32_t> ResolveViewSkinningAndRayInputs(const RenderViewInputs& context, renderer::RenderInputs& snapshot,
    bool rayTracingInputs, const std::optional<SkinnedObjectRange>& skinnedObjects);
void ApplyRecordedSkinningWrites(renderer::RenderInputs& snapshot, std::span<const uint32_t> preparedItemIndices);
void RecordPreparedSnapshotItems(const std::shared_ptr<const renderer::RenderInputs>& snapshot,
    std::vector<uint32_t> preparedItemIndices);
[[nodiscard]] PreparedSnapshotLookup FindPreparedSnapshotItems(const std::shared_ptr<const renderer::RenderInputs>& snapshot);
void RememberPreparedSnapshotItems(const std::shared_ptr<const renderer::RenderInputs>& snapshot,
    std::shared_ptr<const std::vector<uint32_t>> indices);

void ReadMeshMaterialFlags(Scene& scene, renderer::MeshRenderInputs& snapshot, bool extractItemMaterialState);
/// @note 走査で得た添字は、材質コールバックを含む抽出の終了後にスナップショットとともに公開する。
struct ViewMaterialResult {
    std::vector<uint32_t> omittedItemIndices;
    std::vector<uint32_t> selectedOrdinals;
};
[[nodiscard]] ViewMaterialResult PrepareViewMaterialBindings(const RenderViewInputs& context, renderer::RenderInputs& snapshot,
    const RenderSelectionLookup& selection, bool rayTracingInputs, MaterialDemandTraceScope& materialDemandTrace,
    RenderMaterialResolver& materialResolver);
void CollectViewInstanceInputs(const RenderViewInputs& context, renderer::MeshViewInputs& snapshot,
    const RenderSelectionLookup& selection, RenderMaterialResolver& materialResolver);
void RestoreMaterialBindings(const RenderViewInputs& context, renderer::RenderInputs& snapshot,
    std::span<const uint32_t> omittedItemIndices, MaterialDemandTraceScope* trace = nullptr);
[[nodiscard]] bool LeafWindBoundsMayHaveExpanded(Scene& scene, const renderer::RenderObject& object);
void FailOpenChangedLeafWindBounds(Scene& scene, renderer::RenderInputs& snapshot);

} // namespace render_extraction_detail
} // namespace fbzz::scene
