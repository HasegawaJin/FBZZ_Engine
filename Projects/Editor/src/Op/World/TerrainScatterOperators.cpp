/// @file    TerrainScatterOperators.cpp
/// @brief   地形への配置を独立した InstanceSet に保存し、参照の変更を Undo へ記録する。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#include "Tools/TerrainScatter.hpp"
#include "Tools/TerrainAuthoring.hpp"
#include "Tools/TerrainPaintEditing.hpp"
#include "Tools/TerrainPaintMix.hpp"
#include "Tools/TerrainInstanceEditing.hpp"
#include "Tools/TerrainInstancePaint.hpp"
#include "Tools/TerrainPaintClearance.hpp"
#include "Panels/Authoring/MapToolCommon.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Engine/Asset/Instances/InstanceSetAsset.hpp>
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Engine/Asset/Terrain/TerrainPaintAsset.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Geometry/MeshResolver.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Engine/Scene/Terrain/TerrainHeightMapLoader.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <memory>
#include <optional>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

bool LoadTerrainScatterDensityMap(const std::string& projectRoot, const std::string& reference,
    const scene::TerrainComponent& terrain, TerrainMapRaster& out)
{
    if (reference.empty()) {
        return false;
    }
    auto path = asset::AssetManager::ResolveAssetPath(reference);
    if (path.empty()) {
        path = ToProjectAssetDiskPath(projectRoot, reference);
    }
    scene::TerrainComponent image;
    image.columns = std::clamp(terrain.columns, 2, 513);
    image.rows = std::clamp(terrain.rows, 2, 513);
    if (!scene::LoadHeightMapFromFile(path, image, true)) {
        return false;
    }
    out = {image.columns, image.rows, std::move(image.heightData)};
    return true;
}

namespace terrain_scatter_operators {
OpParam Parameter(const char* name, OpParamType type, OpValue fallback, const char* description)
{
    OpParam param;
    param.name = name;
    param.type = type;
    param.required = false;
    param.defaultValue = std::move(fallback);
    param.desc = description;
    return param;
}

const asset::InstanceSetAsset* ResolveSet(const std::string& reference)
{
    return asset::ResolveMeshInstanceDefinition(reference);
}

bool SameComponent(const scene::InstancedMeshComponent& current, const scene::InstancedMeshComponent& expected,
    const std::shared_ptr<const renderer::InstanceSetData>& expectedSnapshot)
{
    return current.m_enabled == expected.m_enabled && current.m_castShadows == expected.m_castShadows
        && current.m_vegetationBudget == expected.m_vegetationBudget
        && current.m_lodBlend == expected.m_lodBlend && current.m_shadowLod == expected.m_shadowLod
        && current.m_maxDistance == expected.m_maxDistance && current.m_instanceSetRef.path == expected.m_instanceSetRef.path
        && current.m_instanceSetRef.type == expected.m_instanceSetRef.type && current.Snapshot() == expectedSnapshot;
}

/// @note 最初の配置を Redo で復元すると Component の寿命が変わる。後続ストロークにも復元した寿命を伝える。
auto& ScatterLifetimes()
{
    static std::unordered_map<uint64_t, std::weak_ptr<uint64_t>> lifetimes;
    return lifetimes;
}

std::shared_ptr<uint64_t> ScatterLifetime(uint64_t lifetime)
{
    auto& lifetimes = ScatterLifetimes();
    std::erase_if(lifetimes, [](const auto& entry) { return entry.second.expired(); });
    auto& entry = lifetimes[lifetime];
    if (auto shared = entry.lock()) {
        return shared;
    }
    auto shared = std::make_shared<uint64_t>(lifetime);
    entry = shared;
    return shared;
}

bool IsPaintOwnerTransform(const scene::GameObject& node)
{
    return !node.GetParent() && node.transform.position == math::Vector3::ZERO
        && node.transform.rotation == math::Quaternion::Identity() && node.transform.scale == math::Vector3::ONE;
}

struct ScatterChange {
    std::string node, newName, diskPath; ///< 対象ノードの GUID、新規作成時の名前、配置アセットのディスク上のパス。
    std::optional<scene::InstancedMeshComponent> before; ///< 適用前のインスタンスコンポーネント。新規作成なら空。
    scene::InstancedMeshComponent after; ///< 適用後のインスタンスコンポーネント。
    std::shared_ptr<uint64_t> lifetime; ///< インスタンスコンポーネントの寿命トークン。
    std::shared_ptr<const renderer::InstanceSetData> beforeSnapshot, afterSnapshot; ///< 適用前後のインスタンス集合の写し。
    std::shared_ptr<asset::MeshInstancesAsset> beforeAsset, afterAsset; ///< 適用前後の配置アセット。
};

asset::MeshInstancesAsset* ResolvePlacement(const std::string& path)
{
    if (asset::ClassifyAssetPath(asset::AssetManager::ResolveAssetPath(path)) != asset::AssetKind::MeshInstances) {
        return nullptr;
    }
    return asset::AssetManager::Get(asset::AssetManager::Load<asset::MeshInstancesAsset>(path));
}

void PublishPlacementDraft(const ScatterChange& change, const std::shared_ptr<asset::MeshInstancesAsset>& value)
{
    if (auto* current = ResolvePlacement(change.diskPath)) {
        *current = *value;
    }
    AssetDirtyRegistry::RegisterDraft(change.diskPath, change.after.m_instanceSetRef.path, "MESH INSTANCES", value, [path = change.diskPath](const asset::MeshInstancesAsset& draft) {
            const auto* current = ResolvePlacement(path);
            return current && asset::MeshInstancesAssetsEqual(*current, draft) && asset::SaveMeshInstancesAsset(path, draft); }, [path = change.diskPath] { (void)asset::AssetManager::ReloadPath(path); });
}

class ScatterCommand final : public ICommand {
public:
    ScatterCommand(EditorContext& context, std::vector<ScatterChange> changes)
        : m_context(context), m_scene(context.activeScene), m_sceneGeneration(m_scene->GetRenderSceneGeneration()),
          m_discardEpoch(AssetDirtyRegistry::DiscardEpoch()), m_changes(std::move(changes)) {}

    void Execute() override
    {
        std::string reason;
        (void)TryExecute(reason);
    }
    void Undo() override
    {
        std::string reason;
        (void)TryUndo(reason);
    }
    bool TryExecute(std::string& reason) override { return Apply(true, reason); }
    bool TryUndo(std::string& reason) override { return Apply(false, reason); }
    bool SupportsLegacyComposition() const override { return false; }
    std::string GetDescription() const override { return "Scatter Terrain Instances"; }
    bool ValidateHistory(std::string& reason) const override
    {
        if (m_context.activeScene != m_scene || m_scene->GetRenderSceneGeneration() != m_sceneGeneration
            || AssetDirtyRegistry::DiscardEpoch() != m_discardEpoch) {
            reason = "The generation of the scene or unsaved data where the placement was made has changed.";
            return false;
        }
        for (const auto& change : m_changes) {
            const auto* currentAsset = ResolvePlacement(change.diskPath);
            const auto& expectedAsset = m_applied || !change.beforeAsset ? change.afterAsset : change.beforeAsset;
            if (!currentAsset || !expectedAsset || !asset::MeshInstancesAssetsEqual(*currentAsset, *expectedAsset)) {
                reason = "The contents of the placement asset have changed.";
                return false;
            }
            auto* node = m_scene->FindByGuid(change.node);
            if (!m_applied && !change.newName.empty() && !node) {
                continue;
            }
            const auto* component = node ? node->GetComponent<scene::InstancedMeshComponent>() : nullptr;
            const auto* expected = m_applied ? &change.after : (change.before ? &*change.before : nullptr);
            const auto& snapshot = m_applied ? change.afterSnapshot : change.beforeSnapshot;
            if (!node || (!m_applied && !change.newName.empty()) || (expected
                    ? (!component || !SameComponent(*component, *expected, snapshot)
                        || m_scene->GetComponentLifetime<scene::InstancedMeshComponent>(node->GetID()) != *change.lifetime)
                    : component != nullptr)) {
                reason = "The placement target Component or the placement asset has changed.";
                return false;
            }
        }
        return true;
    }
private:
    bool Apply(bool after, std::string& reason)
    {
        if (after == m_applied || !ValidateHistory(reason)) {
            return false;
        }
        size_t createCount = 0;
        for (const auto& change : m_changes) {
            if (after) {
                if (!util::file_io::Exists(util::path_util::FromUtf8(change.diskPath))
                    || (!change.beforeAsset && change.after.Snapshot() != change.afterSnapshot)) {
                    reason = "The generated placement asset was deleted or changed.";
                    return false;
                }
                if (!change.newName.empty()) {
                    ++createCount;
                }
            } else if (!change.newName.empty()) {
                auto* node = m_scene->FindByGuid(change.node);
                bool edited = node->GetChildCount() != 0 || !IsPaintOwnerTransform(*node)
                    || node->name != change.newName || node->tag != "Untagged" || node->layer != 0 || !node->activeSelf();
                scene::ForEachRegisteredComponent([&]<typename T, typename Registration>() {
                    if constexpr (!std::is_same_v<T, scene::InstancedMeshComponent>) {
                        edited = edited || node->GetComponent<T>() != nullptr;
                    }
                });
                if (edited) {
                    reason = "Cannot delete because the automatically generated placement target has been edited.";
                    return false;
                }
            }
        }
        if (createCount && !m_scene->CanCreateGameObjects(createCount)) {
            reason = "The GameObject limit of the placement target would be exceeded.";
            return false;
        }
        for (const auto& change : m_changes) {
            if (after) {
                PublishPlacementDraft(change, change.afterAsset);
            } else if (change.beforeAsset) {
                PublishPlacementDraft(change, change.beforeAsset);
            } else {
                AssetDirtyRegistry::MarkClean(change.diskPath);
            }
        }
        for (const auto& change : m_changes) {
            auto* node = m_scene->FindByGuid(change.node);
            if (after && !node) {
                node = &m_scene->CreateGameObject(change.newName);
                node->instanceId = change.node;
            }
            if (!after && !change.newName.empty()) {
                m_scene->DestroyGameObject(node->GetID());
                continue;
            }
            const auto* value = after ? &change.after : (change.before ? &*change.before : nullptr);
            if (value) {
                if (auto* current = node->GetComponent<scene::InstancedMeshComponent>()) {
                    *current = *value;
                } else {
                    node->AddComponent<scene::InstancedMeshComponent>(*value);
                    if (*change.lifetime) {
                        ScatterLifetimes().erase(*change.lifetime);
                    }
                    *change.lifetime = m_scene->GetComponentLifetime<scene::InstancedMeshComponent>(node->GetID());
                    ScatterLifetimes()[*change.lifetime] = change.lifetime;
                }
            } else {
                node->RemoveComponent<scene::InstancedMeshComponent>();
            }
        }
        m_applied = after;
        if (!after) {
            PruneSelection(m_context);
        }
        if (m_context.markSceneDirty) {
            m_context.markSceneDirty();
        }
        return true;
    }
    EditorContext& m_context; ///< 操作対象のエディターコンテキスト。
    scene::Scene* m_scene; ///< 対象シーン。
    uint64_t m_sceneGeneration, m_discardEpoch; ///< 記録時のレンダーシーン世代とアセット破棄の世代。変わったら Undo と Redo は実行しない。
    std::vector<ScatterChange> m_changes; ///< 適用する変更の一覧。
    bool m_applied = false; ///< 適用済みか。
};

bool ReadBrushPoints(const OpData& stroke, std::vector<math::Vector3>& points)
{
    if (!stroke.IsArray() || stroke.AsArray().empty() || stroke.AsArray().size() > TERRAIN_SCATTER_STROKE_LIMIT) {
        return false;
    }
    points.reserve(stroke.AsArray().size());
    for (const auto& value : stroke.AsArray()) {
        if (value.IsVec3()) {
            points.push_back(value.AsVec3());
            continue;
        }
        if (!value.IsArray() || value.AsArray().size() != 3) {
            return false;
        }
        const auto& xyz = value.AsArray();
        float coordinates[3]{};
        for (size_t i = 0; i < 3; ++i) {
            if (xyz[i].IsInt()) {
                coordinates[i] = static_cast<float>(xyz[i].AsInt64());
            } else if (!xyz[i].TryGetFloat(coordinates[i])) {
                return false;
            }
        }
        points.emplace_back(coordinates[0], coordinates[1], coordinates[2]);
    }
    return true;
}

bool ReadSettings(const OpArgs& args, TerrainScatterSettings& settings)
{
    settings.spacing = args.GetFloat("spacing", settings.spacing);
    settings.density = args.GetFloat("density", settings.density);
    const int seed = args.GetInt("seed", 1), maxInstances = args.GetInt("maxInstances", 100000);
    const int cellCap = args.GetInt("maxPlacementsPerCell", 0);
    if (seed < 0 || maxInstances < 1 || cellCap < 0) {
        return false;
    }
    settings.seed = static_cast<uint32_t>(seed);
    settings.maxInstances = static_cast<uint32_t>(maxInstances);
    settings.maxPlacementsPerCell = static_cast<uint32_t>(cellCap);
    settings.minHeight = args.GetFloat("minHeight", settings.minHeight);
    settings.maxHeight = args.GetFloat("maxHeight", settings.maxHeight);
    settings.minSlope = args.GetFloat("minSlope", settings.minSlope);
    settings.maxSlope = args.GetFloat("maxSlope", settings.maxSlope);
    settings.layer = args.GetInt("layer", settings.layer);
    settings.layerThreshold = args.GetFloat("layerThreshold", settings.layerThreshold);
    settings.minScale = args.GetFloat("minScale", settings.minScale);
    settings.maxScale = args.GetFloat("maxScale", settings.maxScale);
    settings.minYaw = args.GetFloat("minYaw", settings.minYaw);
    settings.maxYaw = args.GetFloat("maxYaw", settings.maxYaw);
    settings.alignToNormal = args.GetBool("alignToNormal", settings.alignToNormal);
    settings.alignDownslope = args.GetBool("alignDownslope", settings.alignDownslope);
    settings.downslopeJitter = args.GetFloat("downslopeJitter", settings.downslopeJitter);
    settings.embedDepth = args.GetFloat("embedDepth", settings.embedDepth);
    settings.minimumDistance = args.GetFloat("minimumDistance", settings.minimumDistance);
    return true;
}

std::optional<OpResult> StageSet(EditorContext& ctx, const asset::InstanceSetAsset& definition,
    std::span<const renderer::InstancePlacement> placements, const std::string& folder,
    const scene::InstancedMeshComponent* previous, ScatterChange& change, const std::string& source = {}, bool reusable = true)
{
    asset::MeshInstancesAsset staged;
    bool reuse = reusable && previous && util::path_util::IsChildPathText(
            asset::AssetManager::ResolveAssetPath(previous->m_instanceSetRef.path), asset::ProjectAssetsDirText(ctx.projectRoot))
        && asset::ClassifyAssetPath(asset::AssetManager::ResolveAssetPath(previous->m_instanceSetRef.path)) == asset::AssetKind::MeshInstances;
    if (reuse) {
        for (auto id : ctx.activeScene->GetEntities<scene::InstancedMeshComponent>()) {
            const auto* node = ctx.activeScene->GetGameObject(id);
            const auto* other = ctx.activeScene->GetComponent<scene::InstancedMeshComponent>(id);
            if (node && node->instanceId != change.node && other
                && asset::AssetManager::ResolveAssetPath(other->m_instanceSetRef.path)
                    == asset::AssetManager::ResolveAssetPath(previous->m_instanceSetRef.path)) {
                reuse = false;
            }
        }
    }
    std::string reference;
    if (reuse) {
        change.diskPath = asset::AssetManager::ResolveAssetPath(previous->m_instanceSetRef.path);
        const auto* current = ResolvePlacement(change.diskPath);
        if (!current) {
            return OpResult::Err("LOAD_FAILED", "Cannot load the current placement.");
        }
        change.beforeAsset = std::make_shared<asset::MeshInstancesAsset>(*current);
        staged = *current;
        reference = previous->m_instanceSetRef.path;
    }
    if (!staged.instances.Replace(definition.Parts(), definition.LodHeights(), placements)) {
        return OpResult::Err("INVALID_TEMPLATE", "The mesh, material or LOD of the placement or template is invalid.");
    }
    staged.terrainPaintRef = source;
    if (!reuse) {
        const auto relative = folder + asset::AssetDatabase::GenerateGuid() + ".meshinstances";
        change.diskPath = util::path_util::ToUtf8(util::path_util::FromUtf8(ctx.projectRoot) / relative);
        if (!asset::SaveMeshInstancesAsset(change.diskPath, staged)) {
            return OpResult::Err("WRITE_FAILED", "Could not save the generated placement: " + change.diskPath);
        }
        const auto guid = asset::AssetDatabase::GuidFromPath(change.diskPath);
        if (guid.empty()) {
            return OpResult::Err("META_FAILED", "Could not create the .meta of the placement: " + change.diskPath);
        }
        reference = "guid:" + guid + "|" + relative;
        const auto* loaded = ResolvePlacement(change.diskPath);
        if (!loaded) {
            return OpResult::Err("LOAD_FAILED", "Could not load the generated placement: " + change.diskPath);
        }
        staged = *loaded;
    }
    change.afterAsset = std::make_shared<asset::MeshInstancesAsset>(std::move(staged));
    if (previous) {
        change.before = *previous;
    }
    change.beforeSnapshot = previous ? previous->Snapshot() : nullptr;
    change.after = previous ? *previous : scene::InstancedMeshComponent{};
    change.after.m_instanceSetRef = {reference, asset::InstanceSetAsset::TYPE_NAME};
    change.after.ResetOverrides();
    change.afterSnapshot = change.afterAsset->instances.Snapshot();
    if (!change.afterSnapshot) {
        return OpResult::Err("LOAD_FAILED", "Could not load the generated placement: " + change.diskPath);
    }
    return std::nullopt;
}

OpResult PublishStroke(EditorContext& ctx, std::vector<ScatterChange> changes, size_t count, size_t changed, bool erase)
{
    OpResult result;
    if (changes.empty()) {
        result.noChange = true;
        result.message = "The placement in the brush range did not change.";
        return result;
    }
    const std::string reference = changes.front().after.m_instanceSetRef.path;
    auto command = std::make_unique<ScatterCommand>(ctx, std::move(changes));
    std::string reason;
    if (!command->TryExecute(reason)) {
        return OpResult::Err("SCATTER_FAILED", reason);
    }
    ctx.requests.Post(request::RefreshAssetBrowser{});
    result.command = std::move(command);
    result.data = OpData::MakeObject();
    result.data.Set("count", OpData(static_cast<uint32_t>(count)));
    result.data.Set("assetPath", OpData(reference));
    result.message = std::to_string(changed) + (erase ? " item(s) erased. " : " item(s) placed. ")
        + "Save the scene.";
    return result;
}

OpResult Scatter(OpContext& context, const OpArgs& args)
{
    auto& ctx = context.ctx;
    auto* terrainNode = ctx.activeScene->FindByGuid(args.GetString("terrain"));
    auto* targetNode = ctx.activeScene->FindByGuid(args.GetString("target"));
    auto* terrain = terrainNode ? terrainNode->GetComponent<scene::TerrainComponent>() : nullptr;
    if (!terrain || !terrain->enabled || !targetNode) {
        return OpResult::Err("NO_TARGET", "Specify a valid Terrain and a placement target GameObject.");
    }
    const auto* previous = targetNode->GetComponent<scene::InstancedMeshComponent>();
    const auto* stroke = args.GetData("stroke");
    std::vector<math::Vector3> points;
    if (stroke && !ReadBrushPoints(*stroke, points)) {
        return OpResult::Err("BAD_ARG", "stroke must be 1-512 XYZ coordinates.");
    }
    const bool erase = args.GetBool("erase");
    if (erase && !stroke) {
        return OpResult::Err("BAD_ARG", "stroke is required for erasing.");
    }
    const auto previousReference = previous ? previous->m_instanceSetRef.path : std::string{};
    if (erase && previousReference.empty()) {
        OpResult result;
        result.noChange = true;
        result.message = "There is no placement to erase.";
        return result;
    }
    const std::string reference = args.GetString("source");
    const std::string source = (reference.empty() || (stroke && !previousReference.empty())) ? previousReference : reference;
    auto* definition = source.empty() ? nullptr : ResolveSet(source);
    if (!definition || !definition->Snapshot()) {
        return OpResult::Err("NO_TEMPLATE", "Specify a valid .terrainpaint / .meshinstances or a legacy placement asset.");
    }
    TerrainScatterSettings settings;
    if (!ReadSettings(args, settings)) {
        return OpResult::Err("BAD_ARG", "seed or maxInstances is out of range.");
    }
    TerrainMapRaster densityMap;
    const auto densityPath = args.GetString("densityMap");
    if (!erase && !densityPath.empty() && !LoadTerrainScatterDensityMap(ctx.projectRoot, densityPath, *terrain, densityMap)) {
        return OpResult::Err("DENSITY_MAP_LOAD_FAILED", "Could not read the placement density map.");
    }
    std::vector<renderer::InstancePlacement> placements;
    if (stroke && !previousReference.empty()) {
        const auto snapshot = previous->Snapshot();
        if (!snapshot) {
            return OpResult::Err("INVALID_TEMPLATE", "Cannot load the current placement.");
        }
        for (const auto& placement : snapshot->placements)
            if (placement.active) {
                placements.push_back(placement);
            }
    }
    const size_t oldCount = placements.size();
    const TerrainScatterBrush brush{points, args.GetFloat("brushRadius", 5.0f), erase};
    std::string reason;
    scene::FlushWorldTransforms(*ctx.activeScene);
    if (!BuildTerrainScatter(*terrain, terrainNode->transform, targetNode->transform, settings, placements, reason,
            stroke ? &brush : nullptr, {}, nullptr, {}, densityMap.pixels.empty() ? nullptr : &densityMap)) {
        return OpResult::Err("INVALID_SCATTER", reason);
    }
    if (stroke && oldCount == placements.size()) {
        return PublishStroke(ctx, {}, 0, 0, erase);
    }
    ScatterChange change;
    change.node = targetNode->instanceId;
    const auto lifetime = ctx.activeScene->GetComponentLifetime<scene::InstancedMeshComponent>(targetNode->GetID());
    change.lifetime = lifetime ? ScatterLifetime(lifetime) : std::make_shared<uint64_t>(0);
    if (auto failure = StageSet(ctx, *definition, placements, "Assets/Terrain/Scatter/", previous, change, reference, stroke != nullptr)) {
        return std::move(*failure);
    }
    const size_t changed = erase ? oldCount - placements.size() : placements.size() - oldCount;
    std::vector<ScatterChange> changes;
    changes.push_back(std::move(change));
    return PublishStroke(ctx, std::move(changes), placements.size(), changed, erase);
}

struct PaintSet {
    std::string guid, name, ownerId, reference; ///< パレット項目の GUID、名前、所有者の ID、参照。
    const asset::InstanceSetAsset* definition = nullptr; ///< 配置の定義アセット。所有しない。
    scene::GameObject* owner = nullptr; ///< 配置を入れるオブジェクト。所有しない。
    std::vector<renderer::InstancePlacement> placements; ///< 配置するインスタンス。
    size_t beforeCount = 0; ///< 適用前の配置数。
    size_t sourceIndex = 0; ///< パレット内の元の項目の番号。
    float weight = 1.0f; ///< パレット項目の重み。
    const asset::TerrainPaintAsset* paintAsset = nullptr; ///< ペイントアセット。所有しない。
    std::vector<renderer::InstancePlacement> removed; ///< 消去された配置。
};

struct PaintPlan {
    std::string folder; ///< 配置の保存先フォルダ。
    std::vector<PaintSet> sets; ///< パレット項目ごとの配置集合。
    bool erase = false; ///< 消去として扱うか。
    TerrainPaintDiagnostics diagnostics; ///< 却下した理由などの診断。
};

OpResult PlanPaint(EditorContext& ctx, const OpArgs& args, PaintPlan& plan)
{
    if (!ctx.activeScene) {
        return OpResult::Err("NO_TARGET", "There is no scene.");
    }
    auto& scene = *ctx.activeScene;
    auto* terrainNode = scene.FindByGuid(args.GetString("terrain"));
    const auto* terrain = terrainNode ? terrainNode->GetComponent<scene::TerrainComponent>() : nullptr;
    if (!terrain || !terrain->enabled) {
        return OpResult::Err("NO_TARGET", "Specify a valid Terrain.");
    }
    const auto* sources = args.GetData("sources");
    const auto* stroke = args.GetData("stroke");
    std::vector<math::Vector3> points;
    if (!sources || !sources->IsArray() || sources->AsArray().empty()
        || sources->AsArray().size() > TERRAIN_SCATTER_PALETTE_LIMIT || !stroke || !ReadBrushPoints(*stroke, points)) {
        return OpResult::Err("BAD_ARG", "Specify the assets and the stroke.");
    }
    TerrainScatterSettings settings;
    if (!ReadSettings(args, settings)) {
        return OpResult::Err("BAD_ARG", "seed or maxInstances is out of range.");
    }
    const auto* weights = args.GetData("weights");
    if (weights && (!weights->IsArray() || weights->AsArray().size() != sources->AsArray().size())) {
        return OpResult::Err("BAD_ARG", "weights must have the same count as the assets.");
    }
    plan.erase = args.GetBool("erase");
    const TerrainScatterBrush brush{points, args.GetFloat("brushRadius", 5.0f), plan.erase, args.GetBool("polygon"), args.GetFloat("feather", 0)};
    plan.folder = "Assets/Terrain/Scatter/Painted/" + asset::AssetDatabase::DeriveGuid(terrainNode->instanceId, "Terrain Paint") + "/";
    auto& palette = plan.sets;
    for (size_t index = 0; index < sources->AsArray().size(); ++index) {
        float weight = 1.0f;
        if (weights) {
            const auto& value = weights->AsArray()[index];
            if (value.IsInt()) {
                weight = static_cast<float>(value.AsInt64());
            } else if (!value.TryGetFloat(weight)) {
                return OpResult::Err("BAD_ARG", "The mix ratios must be numbers.");
            }
        }
        if (!std::isfinite(weight) || weight < 0.0f || weight > 100.0f) {
            return OpResult::Err("BAD_ARG", "The mix ratios must be in the range 0-100.");
        }
        const auto reference = sources->AsArray()[index].AsString();
        const auto guid = asset::AssetDatabase::GuidFromRef(reference);
        const auto sourcePath = asset::AssetDatabase::PathFromGuid(guid);
        const auto* definition = sourcePath.empty() ? nullptr : ResolveSet(reference);
        if (!definition || !definition->Snapshot()
            || util::path_util::IsChildPathText(sourcePath, ctx.projectRoot + "/Assets/Terrain/Scatter/Painted")) {
            return OpResult::Err("NO_TEMPLATE", "Select a valid Terrain Paint asset.");
        }
        if (std::any_of(palette.begin(), palette.end(), [&](const PaintSet& set) { return set.guid == guid; })) {
            continue;
        }
        PaintSet set;
        set.guid = guid;
        set.reference = reference;
        if (asset::ClassifyAssetPath(sourcePath) == asset::AssetKind::TerrainPaint) {
            set.paintAsset = asset::AssetManager::Get(asset::AssetManager::Load<asset::TerrainPaintAsset>(reference));
        }
        set.sourceIndex = index;
        set.weight = weight;
        set.name = util::path_util::ToUtf8(util::path_util::FromUtf8(sourcePath).stem());
        if (set.paintAsset) {
            set.name = set.paintAsset->name;
        }
        set.definition = definition;
        set.ownerId = asset::AssetDatabase::DeriveGuid(terrainNode->instanceId, "Terrain Paint/" + guid);
        set.owner = scene.FindByGuid(set.ownerId);
        if (set.owner) {
            const auto* current = set.owner->GetComponent<scene::InstancedMeshComponent>();
            const auto snapshot = current ? current->Snapshot() : nullptr;
            const auto* placement = current ? ResolvePlacement(current->m_instanceSetRef.path) : nullptr;
            if (!snapshot || !placement || asset::AssetDatabase::GuidFromRef(placement->terrainPaintRef) != guid
                || (!plan.erase && !IsPaintOwnerTransform(*set.owner))) {
                return OpResult::Err("PLACEMENT_CHANGED", "The placement target has been edited. Check the placement target reference and its Transform.");
            }
            set.definition = ResolveSet(current->m_instanceSetRef.path);
            if (!set.definition) {
                return OpResult::Err("NO_TEMPLATE", "Cannot load the current placement definition.");
            }
            for (const auto& item : snapshot->placements)
                if (item.active) {
                    set.placements.push_back(item);
                }
        }
        set.beforeCount = set.placements.size();
        palette.push_back(std::move(set));
    }
    std::sort(palette.begin(), palette.end(), [](const PaintSet& a, const PaintSet& b) { return a.guid < b.guid; });
    scene::FlushWorldTransforms(scene);
    std::string reason;
    std::vector<renderer::InstancePlacement> validation;
    auto validationSettings=settings;
    validationSettings.density=0;
    if(!BuildTerrainScatter(*terrain,terrainNode->transform,scene::Transform{},validationSettings,validation,reason,&brush)) {
        return OpResult::Err("INVALID_SCATTER",reason);
    }
    if (plan.erase) {
        // 移行済み配置は来歴か部品の一致で選ぶ。葉と幹を分けた旧配置も同じ素材で編集できる。
        const auto selectedCount = palette.size();
        std::unordered_set<const scene::GameObject*> selectedOwners;
        for (const auto& source : palette)
            if (source.owner) {
                selectedOwners.insert(source.owner);
            }
        for (const auto id : scene.GetEntities<scene::InstancedMeshComponent>()) {
            auto* owner = scene.GetGameObject(id);
            const auto* component = scene.GetComponent<scene::InstancedMeshComponent>(id);
            if (!owner || !owner->activeInHierarchy() || !component || !component->m_enabled
                || selectedOwners.contains(owner)) {
                continue;
            }
            const auto* definition = ResolveSet(component->m_instanceSetRef.path);
            const auto snapshot = component->Snapshot();
            if (!definition || !snapshot) {
                continue;
            }
            const auto* placement = ResolvePlacement(component->m_instanceSetRef.path);
            const auto provenance = placement ? asset::AssetDatabase::GuidFromRef(placement->terrainPaintRef) : std::string{};
            const auto parts = definition->Parts();
            for (size_t sourceIndex = 0; sourceIndex < selectedCount; ++sourceIndex) {
                const auto& source = palette[sourceIndex];
                if (!provenance.empty()) {
                    if (provenance != source.guid) {
                        continue;
                    }
                } else {
                    const auto expected = source.definition->Parts();
                    const bool matching = !parts.empty() && std::all_of(parts.begin(), parts.end(), [&](const auto& part) {
                        return std::any_of(expected.begin(), expected.end(), [&](const auto& other) {
                            return part.meshPath == other.meshPath && part.materialPath == other.materialPath && part.lod == other.lod;
                        });
                    });
                    if (!matching && (!placement || !source.guid.empty())) {
                        continue;
                    }
                }
                PaintSet set;
                set.guid = source.guid;
                set.name = source.name;
                set.reference = source.reference;
                set.sourceIndex = source.sourceIndex;
                set.weight = source.weight;
                set.paintAsset = source.paintAsset;
                set.owner = owner;
                set.ownerId = owner->instanceId;
                set.definition = definition;
                for (const auto& item : snapshot->placements) if (item.active) set.placements.push_back(item);
                set.beforeCount = set.placements.size();
                palette.push_back(std::move(set));
                break;
            }
        }
        for (auto& set : palette) {
            if (!set.owner) {
                continue;
            }
            const auto before = set.placements;
            if (!BuildTerrainScatter(*terrain, terrainNode->transform, set.owner->transform, settings, set.placements, reason, &brush)) {
                return OpResult::Err("INVALID_SCATTER", reason);
            }
            std::unordered_set<uint32_t> retained;
            for (const auto& item : set.placements) {
                retained.insert(item.id);
            }
            for (const auto& item : before) if (!retained.contains(item.id)) set.removed.push_back(item);
        }
    } else {
        double totalWeight = 0.0;
        for (const auto& set : palette) {
            totalWeight += set.weight;
        }
        if (totalWeight == 0.0) {
            return OpResult::Ok();
        }
        const bool equalWeights = std::all_of(palette.begin(), palette.end(), [&](const PaintSet& set) {
            return set.weight == palette.front().weight;
        });
        std::vector<renderer::InstancePlacement> candidates;
        std::vector<bool> groundCover;
        float margin = std::max(settings.spacing, settings.minimumDistance);
        for (const auto& set : palette) if (set.paintAsset) margin = std::max(margin, set.paintAsset->placement.spacing);
        const auto inverseTerrainRotation = terrainNode->transform.worldRotation.Inverse();
        const auto project = [&](const math::Vector3& p) { return inverseTerrainRotation * (p - terrainNode->transform.worldPosition); };
        math::Vector3 low{INFINITY, 0, INFINITY}, high{-INFINITY, 0, -INFINITY};
        for (const auto& point : points) {
            const auto p = project(point);
            low.x = std::min(low.x, p.x);
            low.z = std::min(low.z, p.z);
            high.x = std::max(high.x, p.x);
            high.z = std::max(high.z, p.z);
        }
        margin += brush.radius;
        for (const auto id : scene.GetEntities<scene::InstancedMeshComponent>()) {
            const auto* owner = scene.GetGameObject(id);
            const auto* component = scene.GetComponent<scene::InstancedMeshComponent>(id);
            if (!owner || !owner->activeInHierarchy() || !component || !component->m_enabled) {
                continue;
            }
            const auto snapshot = component->Snapshot();
            if (!snapshot) {
                continue;
            }
            const auto* stored = ResolvePlacement(component->m_instanceSetRef.path);
            const auto* paint = stored && asset::ClassifyAssetPath(asset::AssetManager::ResolveAssetPath(stored->terrainPaintRef)) == asset::AssetKind::TerrainPaint
                ? asset::AssetManager::Get(asset::AssetManager::Load<asset::TerrainPaintAsset>(stored->terrainPaintRef)) : nullptr;
            const bool grass = paint && paint->category == asset::TerrainPaintCategory::GRASS;
            const auto world = owner->transform.GetWorldMatrix();
            for (const auto& item : snapshot->placements) {
                if (!item.active) {
                    continue;
                }
                auto obstacle = item;
                const auto position = world * math::Vector4{item.position.x, item.position.y, item.position.z, 1.0f};
                obstacle.position = {position.x, position.y, position.z};
                const auto p = project(obstacle.position);
                if (p.x < low.x - margin || p.x > high.x + margin || p.z < low.z - margin || p.z > high.z + margin) {
                    continue;
                }
                candidates.push_back(obstacle);
                groundCover.push_back(grass);
            }
        }
        const size_t existingCount = candidates.size();
        std::vector<std::pair<const scene::WaterComponent*, const scene::Transform*>> water;
        if (args.GetBool("avoidWater", true)) for (const auto id : scene.GetEntities<scene::WaterComponent>()) {
            const auto* owner = scene.GetGameObject(id);
            const auto* component = scene.GetComponent<scene::WaterComponent>(id);
            if (owner && owner->activeInHierarchy() && component && component->enabled) {
                water.emplace_back(component, &owner->transform);
            }
        }
        const int excludedLayer = args.GetInt("excludedLayer", -1);
        if (excludedLayer < -1 || excludedLayer >= terrain->LayerCount()) {
            return OpResult::Err("BAD_ARG", "The terrain layer to exclude is out of range.");
        }
        std::vector<int> excludedLayers;
        if (excludedLayer >= 0) {
            excludedLayers.push_back(excludedLayer);
        }
        if (args.GetBool("avoidPaths", true)) for (int i = 0; i < terrain->LayerCount(); ++i) {
            auto name = asset::AssetManager::ResolveAssetPath(terrain->layerMaterials[i]);
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            const auto stem = util::path_util::ToUtf8(util::path_util::FromUtf8(name).stem());
            if (stem.find("path") != std::string::npos || stem.find("road") != std::string::npos || stem.find("trail") != std::string::npos) {
                excludedLayers.push_back(i);
            }
        }
        if(const auto* materials=args.GetData("excludedMaterials")) {
            if(!materials->IsArray()||materials->AsArray().size()>256) {
                return OpResult::Err("BAD_ARG","Check the surface assets to exclude.");
            }
            for(const auto& ref:materials->AsArray()) {
                if(!ref.IsString()||ref.AsString().empty()) {
                    return OpResult::Err("BAD_ARG","The surface assets to exclude are invalid.");
                }
                const auto guid=asset::AssetDatabase::GuidFromRef(ref.AsString());
                const auto path=asset::AssetManager::ResolveAssetPath(ref.AsString());
                for(int i=0;i<terrain->LayerCount();++i) {
                    if((!guid.empty()&&asset::AssetDatabase::GuidFromRef(terrain->layerMaterials[i])==guid)
                        ||(!path.empty()&&util::path_util::SamePathText(asset::AssetManager::ResolveAssetPath(terrain->layerMaterials[i]),path))) {
                        excludedLayers.push_back(i);
                    }
                }
            }
        }
        std::sort(excludedLayers.begin(), excludedLayers.end());
        excludedLayers.erase(std::unique(excludedLayers.begin(), excludedLayers.end()), excludedLayers.end());
        float maxWater=0,maxPath=0,sourceWater=0,sourcePath=0;
        for (const auto& set : palette) {
            if (set.paintAsset) {
                maxWater = std::max(maxWater, set.paintAsset->placement.waterClearance);
                maxPath = std::max(maxPath, set.paintAsset->placement.pathClearance);
            }
        }
        const auto clearance=BuildTerrainPaintClearance(*terrain,terrainNode->transform,brush,excludedLayers,water,maxWater,maxPath);
        struct Obstacle {
            math::Matrix4 inverse; ///< 障害物のワールドからローカルへの逆行列。
            math::Vector3 center, extents; ///< 障害物のローカル中心と半分の大きさ [m]。
        };
        std::vector<Obstacle> obstacles;
        for (const auto id : scene.GetEntities<scene::MeshRenderer>()) {
            const auto* owner = scene.GetGameObject(id);
            const auto* meshRenderer = scene.GetComponent<scene::MeshRenderer>(id);
            if (!owner || !owner->activeInHierarchy() || !meshRenderer || !meshRenderer->enabled) {
                continue;
            }
            if (const auto* material = scene.GetComponent<scene::MaterialComponent>(id)) {
                if (!material->enabled || !material->IsVisible()) {
                    continue;
                }
                const auto snapshot = material->ReadAuthoring();
                if (!snapshot) {
                    continue;
                }
                const auto& values = snapshot->Data();
                const auto* definition = asset::AssetManager::Get(material->GetMaterialAsset());
                if (!definition && !material->GetMaterialPath().empty()) {
                    definition = asset::AssetManager::Get(asset::AssetManager::Load<asset::MaterialAsset>(material->GetMaterialPath()));
                }
                const auto blend = values.hasBlendModeOverride ? values.blendModeOverride
                    : definition ? definition->Authoring().blendMode : renderer::BlendMode::OPAQUE_BLEND;
                if (!IsOpaqueBlend(blend)) {
                    continue;
                }
            }
            const auto scale = owner->transform.worldScale;
            if (!std::isfinite(scale.x) || !std::isfinite(scale.y) || !std::isfinite(scale.z)
                || std::abs(scale.x) < 0.00001f || std::abs(scale.y) < 0.00001f || std::abs(scale.z) < 0.00001f) {
                continue;
            }
            const auto* mesh = meshRenderer->mesh;
            if (!mesh && ctx.resources) {
                mesh = scene::ResolveMeshPath(meshRenderer->meshPath, *ctx.resources);
            }
            if (!mesh || mesh->boundsRadius <= 0.0f) {
                continue;
            }
            obstacles.push_back({math::Matrix4::Inverse(owner->transform.GetWorldMatrix()), mesh->boundsCenter, mesh->boundsExtents});
        }
        const auto classify = [&](const math::Vector3& position) {
            for (const auto& [surface, transform] : water) {
                scene::WaterSurfaceHeightSample sample;
                if (scene::TrySampleWaterSurfaceHeightWorld(*surface, *transform, position, 0.0f, sample)
                    && sample.insideSurface && !sample.excluded && position.y <= sample.position.y + 0.15f) {
                    return TerrainPaintReason::WATER;
                }
            }
            if(clearance.NearWater(position,sourceWater)) {
                return TerrainPaintReason::WATER;
            }
            if(clearance.NearPath(position,sourcePath)) {
                return TerrainPaintReason::PATH;
            }
            for (const auto& obstacle : obstacles) {
                const auto local = obstacle.inverse * math::Vector4{position + math::Vector3{0, 0.5f, 0}, 1};
                const auto delta = math::Vector3{local.x, local.y, local.z} - obstacle.center;
                if (std::abs(delta.x) <= obstacle.extents.x && std::abs(delta.z) <= obstacle.extents.z
                    && std::abs(delta.y) <= obstacle.extents.y) {
                    return TerrainPaintReason::OBSTACLE;
                }
            }
            if (!excludedLayers.empty()) {
                const auto point = terrainNode->transform.worldRotation.Inverse() * (position - terrainNode->transform.worldPosition);
                const math::Vector3 local{point.x / terrainNode->transform.worldScale.x,
                    point.y / terrainNode->transform.worldScale.y, point.z / terrainNode->transform.worldScale.z};
                const float gx = local.x / terrain->cellSize, gz = local.z / terrain->cellSize;
                const int x = std::clamp(static_cast<int>(gx), 0, terrain->columns - 2);
                const int z = std::clamp(static_cast<int>(gz), 0, terrain->rows - 2);
                const float fx = std::clamp(gx - x, 0.0f, 1.0f), fz = std::clamp(gz - z, 0.0f, 1.0f);
                for (int layer : excludedLayers) {
                    const auto weight = [&](int dx, int dz) { return terrain->GetLayerWeightAtGrid(x + dx, z + dz, layer); };
                    if (std::lerp(std::lerp(weight(0, 0), weight(1, 0), fx), std::lerp(weight(0, 1), weight(1, 1), fx), fz) >= 0.35f) {
                        return TerrainPaintReason::PATH;
                    }
                }
            }
            return TerrainPaintReason::ACCEPTED;
        };
        const bool assetSettings = std::any_of(palette.begin(), palette.end(), [](const PaintSet& set) { return set.paintAsset != nullptr; });
        if (assetSettings) {
            for (auto& set : palette) {
                if (set.weight == 0.0f) {
                    continue;
                }
                sourceWater=sourcePath=0;
                auto sourceSettings = settings;
                if (set.paintAsset) {
                    const auto& p = set.paintAsset->placement;
                    sourceWater=p.waterClearance;
                    sourcePath=p.pathClearance;
                    sourceSettings.spacing = p.spacing;
                    sourceSettings.density *= p.density;
                    sourceSettings.minScale = p.minScale;
                    sourceSettings.maxScale = p.maxScale;
                    sourceSettings.minYaw = p.minYaw;
                    sourceSettings.maxYaw = p.maxYaw;
                    sourceSettings.minSlope = p.minSlope;
                    sourceSettings.maxSlope = p.maxSlope;
                    sourceSettings.alignToNormal = p.alignToNormal;
                    sourceSettings.alignDownslope = p.alignDownslope;
                    sourceSettings.downslopeJitter = p.downslopeJitter;
                    sourceSettings.embedDepth = p.embedDepth;
                }
                if (sourceSettings.minSlope > sourceSettings.maxSlope) {
                    continue;
                }
                sourceSettings.density *= static_cast<float>(set.weight / totalWeight);
                const bool grass = set.paintAsset && set.paintAsset->category == asset::TerrainPaintCategory::GRASS;
                if (set.paintAsset && set.paintAsset->category == asset::TerrainPaintCategory::TREE) {
                    sourceSettings.minimumDistance = std::max(sourceSettings.minimumDistance, sourceSettings.spacing * 0.45f);
                }
                for (unsigned char character : set.guid) {
                    sourceSettings.seed = sourceSettings.seed * 16777619u ^ character;
                }
                std::vector<renderer::InstancePlacement> sourceCandidates;
                for (size_t i = 0; i < candidates.size(); ++i) if (groundCover[i] == grass) sourceCandidates.push_back(candidates[i]);
                const size_t before = sourceCandidates.size();
                if (!BuildTerrainScatter(*terrain, terrainNode->transform, scene::Transform{}, sourceSettings, sourceCandidates, reason, &brush, {}, &plan.diagnostics, classify)) {
                    return OpResult::Err("INVALID_SCATTER", reason);
                }
                if (set.placements.size() + sourceCandidates.size() - before > settings.maxInstances) {
                    return OpResult::Err("INVALID_SCATTER", "The placement count exceeds the limit. Increase the limit.");
                }
                std::unordered_set<uint32_t> usedIds;
                for (const auto& item : set.placements) {
                    usedIds.insert(item.id);
                }
                uint32_t nextId = 1;
                for (size_t i = before; i < sourceCandidates.size(); ++i) {
                    if (usedIds.insert(sourceCandidates[i].id).second) {
                        continue;
                    }
                    while (!usedIds.insert(nextId).second) {
                        ++nextId;
                    }
                    sourceCandidates[i].id = nextId++;
                }
                plan.diagnostics.sources[set.sourceIndex]+=sourceCandidates.size()-before;
                set.placements.insert(set.placements.end(), sourceCandidates.begin() + before, sourceCandidates.end());
                candidates.insert(candidates.end(), sourceCandidates.begin() + before, sourceCandidates.end());
                groundCover.insert(groundCover.end(), sourceCandidates.size() - before, grass);
            }
            return OpResult::Ok();
        }
        if (!BuildTerrainScatter(*terrain, terrainNode->transform, scene::Transform{}, settings, candidates, reason, &brush, {}, &plan.diagnostics, classify)) {
            return OpResult::Err("INVALID_SCATTER", reason);
        }
        for (size_t index = existingCount; index < candidates.size(); ++index) {
            const auto& item = candidates[index];
            // 配合を変えても候補位置と総密度は同じ。GUID 順の累積比だけで素材を割り当てる。
            uint32_t key = item.id;
            key ^= key >> 16;
            key *= 0x7feb352du;
            key ^= key >> 15;
            if (equalWeights) {
                ++plan.diagnostics.sources[palette[key % palette.size()].sourceIndex];
                palette[key % palette.size()].placements.push_back(item);
                continue;
            }
            key *= 0x846ca68bu;
            key ^= key >> 16;
            double choice = (static_cast<double>(key) / 4294967296.0) * totalWeight;
            for (auto& set : palette) {
                if (choice < set.weight) {
                    ++plan.diagnostics.sources[set.sourceIndex];
                    set.placements.push_back(item);
                    break;
                }
                choice -= set.weight;
            }
        }
    }
    return OpResult::Ok();
}

OpResult PaintPalette(OpContext& context, const OpArgs& args)
{
    auto& ctx = context.ctx;
    auto& scene = *ctx.activeScene;
    PaintPlan plan;
    if (auto result = PlanPaint(ctx, args, plan); !result.ok) {
        return result;
    }
    std::vector<ScatterChange> changes;
    size_t count = 0, changed = 0;
    for (const auto& set : plan.sets) {
        count += set.placements.size();
        if (set.placements.size() == set.beforeCount) {
            continue;
        }
        changed += plan.erase ? set.beforeCount - set.placements.size() : set.placements.size() - set.beforeCount;
        ScatterChange change;
        change.node = set.ownerId;
        const auto* previous = set.owner ? set.owner->GetComponent<scene::InstancedMeshComponent>() : nullptr;
        if (!set.owner) {
            change.newName = set.name + " (Terrain Paint)";
        }
        change.lifetime = set.owner
            ? ScatterLifetime(scene.GetComponentLifetime<scene::InstancedMeshComponent>(set.owner->GetID()))
            : std::make_shared<uint64_t>(0);
        if (auto failure = StageSet(ctx, *set.definition, set.placements, plan.folder + set.guid + "/", previous, change, set.reference)) {
            return std::move(*failure);
        }
        changes.push_back(std::move(change));
    }
    return PublishStroke(ctx, std::move(changes), count, changed, plan.erase);
}
} // namespace terrain_scatter_operators

OpResult CommitTerrainInstanceEdits(EditorContext& context, std::vector<TerrainInstanceEdit> edits, size_t affected)
{
    using namespace terrain_scatter_operators;
    if (!context.activeScene) {
        return OpResult::Err("NO_TARGET", "There is no scene.");
    }
    std::vector<ScatterChange> changes;
    size_t count = 0;
    for (auto& edit : edits) {
        auto* owner = context.activeScene->FindByGuid(edit.owner);
        const auto* previous = owner ? owner->GetComponent<scene::InstancedMeshComponent>() : nullptr;
        if ((!previous && edit.newName.empty()) || (owner && !edit.newName.empty())) {
            return OpResult::Err("PLACEMENT_CHANGED", "The placement target has changed.");
        }
        const auto* definition = ResolveSet(edit.definition);
        if (!definition) {
            return OpResult::Err("NO_TEMPLATE", "Cannot resolve the placement asset.");
        }
        ScatterChange change;
        change.node = edit.owner;
        change.newName = edit.newName;
        change.lifetime = previous ? ScatterLifetime(context.activeScene->GetComponentLifetime<scene::InstancedMeshComponent>(owner->GetID()))
            : std::make_shared<uint64_t>(0);
        if (auto failure = StageSet(context, *definition, edit.placements, "Assets/Terrain/Scatter/Edited/", previous, change, edit.provenance)) {
            return std::move(*failure);
        }
        count += edit.placements.size();
        changes.push_back(std::move(change));
    }
    auto result = PublishStroke(context, std::move(changes), count, affected, false);
    if (result.ok && !result.noChange) {
        result.message = std::to_string(affected) + " placement(s) edited. Saving confirms them.";
    }
    return result;
}

bool BuildTerrainPaintPreview(EditorContext& ctx, const OpArgs& args, std::vector<TerrainPaintPreviewPoint>& points,
    size_t& total, std::string& reason, TerrainPaintDiagnostics* diagnostics)
{
    if(diagnostics) {
        *diagnostics={};
    }
    points.clear();
    total = 0;
    terrain_scatter_operators::PaintPlan plan;
    const auto result = terrain_scatter_operators::PlanPaint(ctx, args, plan);
    reason = result.message;
    if (!result.ok) {
        return false;
    }
    if (plan.erase) {
        for (const auto& set : plan.sets) {
            plan.diagnostics.sources[set.sourceIndex] += set.removed.size();
        }
    }
    if(diagnostics) {
        *diagnostics=std::move(plan.diagnostics);
    }
    for (const auto& set : plan.sets) total += plan.erase ? set.removed.size() : set.placements.size() - set.beforeCount;
    // プレビューの描画数は一定に保ち、ストローク全体から等間隔に拾う。
    constexpr size_t DISPLAY_LIMIT = 384;
    const size_t stride = std::max<size_t>(1, (total + DISPLAY_LIMIT - 1) / DISPLAY_LIMIT);
    size_t index = 0;
    for (const auto& set : plan.sets) {
        const auto& placements = plan.erase ? set.removed : set.placements;
        for (size_t i = plan.erase ? 0 : set.beforeCount; i < placements.size(); ++i) {
            if (index++ % stride != 0) {
                continue;
            }
            const auto world = set.owner ? set.owner->transform.GetWorldMatrix() : math::Matrix4::Identity();
            const auto p = world * math::Vector4{placements[i].position, 1.0f};
            points.push_back({{p.x, p.y, p.z}, set.sourceIndex, placements[i], world,
                set.owner ? set.owner->GetComponent<scene::InstancedMeshComponent>()->m_instanceSetRef.path : set.reference, plan.erase});
        }
    }
    return true;
}

void RegisterTerrainScatterOperators(OperatorRegistry& registry)
{
    RegisterTerrainPaintAssetOperators(registry);
    RegisterTerrainPaintMixOperators(registry);
    RegisterTerrainInstanceEditingOperators(registry);
    using namespace terrain_scatter_operators;
    EditorOperator op;
    op.id = "terrain.scatter";
    op.label = "Scatter Trees and Rocks";
    op.category = "Terrain";
    op.desc = "Places trees and rocks from the terrain and commits them to an independent placement asset. When stroke is specified, adds or erases within the area.";
    op.caution = "If stroke is omitted, the placement target is fully replaced. Can be undone with Undo. The generated asset remains after Undo.";
    op.kind = OpKind::Mutation;
    op.undoLabel = "Scatter Terrain Instances";
    op.params = {
        Parameter("terrain", OpParamType::NodeId, std::string{}, "instanceId of the Terrain to place on."),
        Parameter("target", OpParamType::NodeId, std::string{}, "instanceId of the placement target. An empty GameObject can also be added."),
        Parameter("source", OpParamType::String, std::string{}, "Reference to an InstanceSetAsset. If empty, the current asset of the placement target."),
        Parameter("spacing", OpParamType::Float, 6.0f, "Width of the candidate grid along the terrain axes [world m]. 0.25-10000."),
        Parameter("density", OpParamType::Float, 1.0f, "Candidate acceptance rate [0,1]. The weight of the specified layer is also multiplied."),
        Parameter("seed", OpParamType::Int, 1, "Reproducible placement seed, 0 or greater."),
        Parameter("minHeight", OpParamType::Float, -100000.0f, "Minimum elevation [world m]."),
        Parameter("maxHeight", OpParamType::Float, 100000.0f, "Maximum elevation [world m]."),
        Parameter("minSlope", OpParamType::Float, 0.0f, "Minimum slope [degrees]."),
        Parameter("maxSlope", OpParamType::Float, 40.0f, "Maximum slope [degrees]. 0-90."),
        Parameter("layer", OpParamType::Int, -1, "Saved layer index of the terrain. -1 means all layers."),
        Parameter("layerThreshold", OpParamType::Float, 0.25f, "Minimum weight of the specified layer [0,1]."),
        Parameter("minScale", OpParamType::Float, 0.8f, "Minimum world scale applied to the model. 0.01-100."),
        Parameter("maxScale", OpParamType::Float, 1.2f, "Maximum world scale applied to the model. 0.01-100."),
        Parameter("minYaw", OpParamType::Float, 0.0f, "Minimum rotation [degrees]. -360-360."),
        Parameter("maxYaw", OpParamType::Float, 360.0f, "Maximum rotation [degrees]. -360-360."),
        Parameter("alignToNormal", OpParamType::Bool, false, "If true, aligns the model's up direction to the terrain world normal."),
        Parameter("alignDownslope", OpParamType::Bool, false, "Aligns the model's +Y to the surface normal and +Z to the downhill direction. On flat ground the normal yaw is used."),
        Parameter("downslopeJitter", OpParamType::Float, 0.0f, "Left/right rotation range around the downhill direction [degrees]. 0-180."),
        Parameter("embedDepth", OpParamType::Float, 0.0f, "Distance to embed against the surface normal [world m]. 0-100."),
        Parameter("stroke", OpParamType::Data, std::monostate{}, "If omitted, the placement is fully replaced. If specified, a list of circle centers in world XYZ (1-512 points)."),
        Parameter("brushRadius", OpParamType::Float, 5.0f, "Radius of each stroke circle [world m]. 0.25-1024."),
        Parameter("erase", OpParamType::Bool, false, "If true, erases existing placements inside the stroke circles."),
        Parameter("maxInstances", OpParamType::Int, 100000, "Placement limit. 1-1000000. If exceeded, the whole operation is rejected."),
        Parameter("maxPlacementsPerCell", OpParamType::Int, 0, "Placement limit per 128 m cell for whole-terrain scattering. 0 means no limit.")};
    op.params[0].required = true;
    op.params[1].required = true;
    op.poll = [](const OpContext& context, const OpArgs&) {
        return context.ctx.activeScene && !context.ctx.projectRoot.empty()
            && (!context.ctx.playMode || context.ctx.playMode->IsInEditor());
    };
    op.exec = Scatter;
    auto paint = op;
    paint.id = "terrain.paint_instances";
    paint.label = "Paint Terrain Instances";
    paint.desc = "Paints mesh grass, trees and rocks with the rules of the selected placement assets, recorded as one Undo.";
    paint.caution = "The generated asset remains after Undo.";
    paint.params.erase(paint.params.begin() + 1, paint.params.begin() + 3);
    auto sources = Parameter("sources", OpParamType::Data, std::monostate{}, "Array of GUID references to Instance Sets (1-16).");
    sources.required = true;
    paint.params.push_back(sources);
    paint.params.push_back(Parameter("weights", OpParamType::Data, std::monostate{}, "Relative mix ratios in asset order (0-100). If omitted, an equal mix."));
    paint.params.push_back(Parameter("avoidWater", OpParamType::Bool, true, "Excludes candidates under the water surface."));
    paint.params.push_back(Parameter("avoidPaths", OpParamType::Bool, true, "Avoids saved layers whose material name contains Path / Road / Trail."));
    paint.params.push_back(Parameter("excludedLayer", OpParamType::Int, -1, "Additional layer index to exclude. -1 means none."));
    paint.params.push_back(Parameter("polygon", OpParamType::Bool, false, "Paints the stroke as a closed polygon."));
    paint.params.push_back(Parameter("feather", OpParamType::Float, 0.0f, "Width of the density falloff at the boundary relative to the radius [0,1]."));
    paint.params.push_back(Parameter("excludedMaterials", OpParamType::Data, std::monostate{}, "Array of GUID references of the surface materials to exclude."));
    paint.params.push_back(Parameter("minimumDistance", OpParamType::Float, 0.0f, "Minimum spacing between existing and new placements [world m]."));
    for (auto& parameter : paint.params) {
        if (parameter.name != "stroke") {
            continue;
        }
        parameter.required = true;
        parameter.desc = "List of circle centers in world XYZ (1-512 points).";
    }
    paint.exec = PaintPalette;
    op.params.push_back(Parameter("densityMap", OpParamType::String, std::string{},
        "Optional linear image over the target terrain's local XZ. Black rejects and white keeps the original density."));

    EditorOperator palette;
    palette.id = "terrain.select_paint_palette";
    palette.label = "Paint on Terrain";
    palette.category = "Terrain";
    palette.desc = "Passes the Asset Browser selection to the Terrain Paint placement palette.";
    palette.kind = OpKind::Action;
    palette.params = {std::move(sources)};
    palette.poll = [canScatter = op.poll](const OpContext& context, const OpArgs& args) {
        return context.ctx.terrainTool && canScatter(context, args);
    };
    palette.exec = [](OpContext& context, const OpArgs& args) {
        const auto* values = args.GetData("sources");
        if (!values || !values->IsArray() || values->AsArray().empty() || values->AsArray().size() > TERRAIN_SCATTER_PALETTE_LIMIT) {
            return OpResult::Err("BAD_ARG", "Select 1-16 placement assets.");
        }
        std::vector<std::string> references;
        for (const auto& value : values->AsArray()) {
            const auto reference = value.AsString();
            if (asset::AssetDatabase::GuidFromRef(reference).empty()) {
                return OpResult::Err("NO_TEMPLATE", "Specify the GUID references of the placement assets.");
            }
            references.push_back(reference);
        }
        auto& ctx = context.ctx;
        if (ctx.mapEditingMode) {
            ActivateMapTool(ctx, EditorContext::MapTool::TerrainPaint);
        } else {
            ctx.showTerrainTool = true;
        }
        ctx.terrainTool->InstancePaint().SetPalette(std::move(references), !ctx.mapEditingMode);
        OpArgs panel;
        panel.Set("panel", std::string("Scene"));
        (void)InvokeOperator(ctx, "panel.focus", panel);
        return OpResult::Ok();
    };
    registry.Register(std::move(op));
    registry.Register(std::move(paint));
    registry.Register(std::move(palette));
}
} // namespace fbzz::editor
