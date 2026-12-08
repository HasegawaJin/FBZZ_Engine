/// @file    WorldPcgAuthoring_Bake.cpp
/// @brief   World PCG の生成の確定。保存済み配置の基準読み込み、配置アセットのドラフト公開、計画を検証して Undo コマンドとして適用する BakePcg。
/// @author  Hasegawa Jin
/// @date    2026-12-09
#include "WorldPcgAuthoringInternal.hpp"

namespace fbzz::editor {
namespace world_pcg_authoring {

bool ReadPlacementBytes(const std::string& path, std::string& bytes)
{
    std::ifstream file(util::path_util::FromUtf8(path), std::ios::binary | std::ios::ate);
    if (!file) {
        return false;
    }
    const auto size = file.tellg();
    if (size < 0 || size > std::streamoff{512 * 1024 * 1024}) {
        return false;
    }
    bytes.resize(static_cast<std::size_t>(size));
    if (!file.seekg(0) || !file.read(bytes.data(), static_cast<std::streamsize>(size))) {
        return false;
    }
    return file.peek() == std::char_traits<char>::eof() && !file.bad();
}

std::shared_ptr<PersistedPlacement> LoadPersistedPlacement(WorldPcgAuthoringState& state, const std::string& path)
{
    auto& snapshots = state.persistedPlacements;
    if (state.persistedEpoch != AssetDirtyRegistry::DiscardEpoch()) {
        snapshots.clear();
        state.persistedEpoch = AssetDirtyRegistry::DiscardEpoch();
    }
    auto& entry = snapshots[path];
    if (auto known = entry.lock()) {
        return known;
    }
    auto disk = std::make_shared<PersistedPlacement>();
    if (!ReadPlacementBytes(path, disk->bytes)
        || !asset::DeserializeMeshInstancesAsset(disk->bytes, path, disk->asset)) {
        return {};
    }
    entry = disk;
    return disk;
}

bool MatchesPersistedPlacement(const std::string& path, PersistedPlacement& persisted)
{
    std::string bytes;
    if (!ReadPlacementBytes(path, bytes)) {
        return false;
    }
    if (!persisted.bytes.empty() && bytes == persisted.bytes) {
        return true;
    }
    asset::MeshInstancesAsset disk;
    if (!asset::DeserializeMeshInstancesAsset(bytes, path, disk) || !asset::MeshInstancesAssetsEqual(disk, persisted.asset)) {
        return false;
    }
    persisted.bytes = std::move(bytes);
    return true;
}

std::string PlacementPathKey(std::string path)
{
    path = util::path_util::NormalizePathSeparators(std::move(path));
    for (auto& c : path) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return path;
}


PlacementReferences CountPlacementReferences(scene::Scene& scene)
{
    PlacementReferences references;
    const auto entities = scene.GetEntities<scene::InstancedMeshComponent>();
    references.reserve(entities.size());
    for (const auto id : entities) {
        if (!scene.GetGameObject(id)) {
            continue;
        }
        const auto* component = scene.GetComponent<scene::InstancedMeshComponent>(id);
        if (component->m_instanceSetRef.path.empty()) {
            continue;
        }
        auto path = asset::FindLoadedMeshInstancesPath(component->m_instanceSetRef.path);
        if (path.empty()) {
            path = asset::AssetManager::ResolveAssetPath(component->m_instanceSetRef.path);
        }
        ++references[PlacementPathKey(std::move(path))];
    }
    return references;
}

void PublishDraft(const PcgChange& change,const std::shared_ptr<asset::MeshInstancesAsset>& value)
{
    if(auto* current=PlacementAsset(change.path)) {
        *current=*value;
    }
    AssetDirtyRegistry::RegisterDraft(change.path, change.reference, "PCG MESH INSTANCES", value, [path = change.path, persisted = change.persisted](const asset::MeshInstancesAsset& draft) {
            const auto* current = PlacementAsset(path);
            if (!current || !asset::MeshInstancesAssetsEqual(*current, draft)
                || !MatchesPersistedPlacement(path, *persisted)
                || !asset::SaveMeshInstancesAsset(path, draft)) {
                return false;
            }
            persisted->asset = draft;
            // 保存のたびに書いたばかりのファイルを解析せず、新しいバイト列は次の読み込みで検証する。
            persisted->bytes.clear();
            return true; }, [path = change.path] { (void)asset::AssetManager::ReloadPath(path); });
}

OpResult BakePcg(OpContext& context, const OpArgs& args, std::span<const scene::WorldCellBounds> terrainEdits,
    std::unique_ptr<PcgCommand>* terrainHistory)
{
    FBZZ_PROFILE_SCOPE("WorldPcg::Generate");
    if(!context.undo.IsRecordingEnabled()) {
        return OpResult::Err("NOT_AVAILABLE","PCG generation requires enabled Undo recording");
    }
    PcgPlan plan;
    if(auto result=PreparePcg(context,args,plan,false,terrainEdits);!result.ok || result.noChange) {
        return result;
    }
    if(!plan.terrainRefresh && (args.GetString("expected").empty()||args.GetString("expected")!=plan.expected)) {
        return OpResult::Err("PCG_CONFLICT","PCG inputs changed; preview again before generation");
    }
    auto& ctx=context.ctx;
    auto& scene=*ctx.activeScene;
    std::map<GroupKey,const scene::WorldPcgCellGroup*> desired;for(const auto& group:plan.generated.groups)desired.emplace(GroupKey{group.cell,group.ruleKey},&group);
    std::set<GroupKey> touched;
    for (const auto& [key, group] : desired) {
        (void)group;
        touched.insert(key);
    }
    for(const auto& [key,owned]:plan.owned){
        if (plan.terrainRefresh && (owned.outside || owned.IsProtected())) {
            continue;
        }
        const auto& snapshot = owned.snapshot;
        if(!snapshot || !owned.validPose) {
            return OpResult::Err("PCG_CONFLICT","Generated snapshot or transform is invalid");
        }
        const auto matrix = owned.world.GetWorldMatrix();
        for (const auto& p : snapshot->placements) {
            if (p.active) {
                const auto v = matrix * math::Vector4{p.position, 1};
                if (InBounds(plan.profile.bounds, {v.x, v.y, v.z})) {
                    touched.insert(key);
                    break;
                }
            }
        }
    }
    std::vector<PcgChange> changes;
    size_t keptOutside = 0;
    std::unordered_set<std::string> plannedOwners;
    std::optional<PlacementReferences> references;
    std::size_t totalPlacements = 0;
    if (plan.terrainRefresh) for (auto& [key, owned] : plan.owned) {
        const bool replaces = touched.contains(key);
        if (replaces && owned.outside) {
            owned.ReadSignature();
        }
        if (!replaces || owned.IsProtected()) {
            totalPlacements += owned.asset->instances.Snapshot()->placements.size();
        }
    }
    const auto profileReference = touched.empty() ? std::string{} : asset::EncodeGuidRef(plan.profilePath);
    for(const auto& key:touched){
        const auto old=plan.owned.find(key);
        const auto wanted=desired.find(key);
        const Owned* owned=old==plan.owned.end()?nullptr:&old->second;
        if(owned && owned->IsProtected()) {
            if (plan.terrainRefresh) {
                continue;
            }
            return OpResult::Err("PCG_MANUAL_OVERRIDE","A generated owner was edited; detach it before regeneration: "+owned->owner->instanceId);
        }
        PcgChange change;
        change.created=owned==nullptr;
        change.ownerId=owned?owned->owner->instanceId:asset::AssetDatabase::DeriveGuid(plan.volume->instanceId,"PCG/"+scene::WorldCellName(key.first)+"/"+key.second);
        if(change.created){
            uint64_t ordinal=0;
            while(scene.FindByGuid(change.ownerId)||plannedOwners.contains(change.ownerId)){
                if(auto* occupied=scene.FindByGuid(change.ownerId))if(const auto* metadata=occupied->GetComponent<scene::WorldPcgGeneratedComponent>();metadata&&metadata->volumeId==plan.volume->instanceId)
                    return OpResult::Err("PCG_MANUAL_OVERRIDE","An incomplete generated owner still claims this identity; detach it before regeneration");
                if(++ordinal>scene.GameObjectCount()+plannedOwners.size()+1) {
                    return OpResult::Err("PCG_CONFLICT","No free generated owner identity is available");
                }
                change.ownerId=asset::AssetDatabase::DeriveGuid(plan.volume->instanceId,"PCG/"+scene::WorldCellName(key.first)+"/"+key.second+"/owner/"+std::to_string(ordinal));
            }
            plannedOwners.insert(change.ownerId);
        }
        std::vector<renderer::InstancePlacement> placements;
        std::vector<asset::InstanceMeshPart> parts;
        std::vector<float> lods;
        if(owned){
            const auto& snapshot=owned->snapshot;
            const auto& world = owned->world;
            if(world.worldPosition!=math::Vector3::ZERO||world.worldScale!=math::Vector3::ONE||world.worldRotation!=math::Quaternion::Identity()) {
                return OpResult::Err("PCG_CONFLICT","Generated owner requires its original identity transform; detach it before editing");
            }
            for(const auto& p:snapshot->placements)if(p.active&&!InBounds(plan.profile.bounds,p.position)){
                scene::WorldCellId retainedCell;if(!scene::TryLocateWorldCell(plan.profile.grid,p.position,retainedCell)||retainedCell!=key.first)
                    return OpResult::Err("PCG_PARTIAL_REPARTITION","Grid changes require regenerating all owned rows; partial regeneration preserves outside ownership");
                placements.push_back(p);
                ++keptOutside;}
            parts.assign(owned->asset->instances.Parts().begin(),owned->asset->instances.Parts().end());
            lods.assign(owned->asset->instances.LodHeights().begin(),owned->asset->instances.LodHeights().end());
        }
        if(wanted!=desired.end()){
            const auto& group=*wanted->second;
            if(!placements.empty()){
                const auto oldParts=owned->asset->instances.Parts();
                const auto oldLods=owned->asset->instances.LodHeights();
                const bool same = owned->metadata->includeHlod == group.includeHlod && oldParts.size() == group.parts.size() && oldLods.size() == group.lodHeights.size() && std::equal(oldLods.begin(), oldLods.end(), group.lodHeights.begin()) && std::equal(oldParts.begin(), oldParts.end(), group.parts.begin(), [](const auto& a, const auto& b) { return a.meshPath == b.meshPath && a.materialPath == b.materialPath && a.lod == b.lod; });
                if(!same)return OpResult::Err("PCG_PARTIAL_DEFINITION_CHANGE","Changing a rule definition requires regenerating all its owned rows or using a new rule key");}
            parts=group.parts;
            lods=group.lodHeights;
            const auto origin=scene::WorldCellOrigin(plan.profile.grid,group.cell);
            for(auto p:group.placements) {
                p.position=p.position+origin;
                placements.push_back(p);
            }
        }
        if (plan.terrainRefresh) {
            totalPlacements += placements.size();
            if (owned && wanted != desired.end()) {
                const auto old = owned->asset->instances.Snapshot();
                std::unordered_map<uint32_t, std::size_t> order;
                for (std::size_t index = 0; index < old->placements.size(); ++index) {
                    order.emplace(old->placements[index].id, index);
                }
                const auto rank = [&](uint32_t id) {
                    const auto found = order.find(id);
                    return found == order.end() ? old->placements.size() : found->second;
                };
                std::stable_sort(placements.begin(), placements.end(),
                    [&](const auto& a, const auto& b) { return rank(a.id) < rank(b.id); });
            }
        }
        auto after=std::make_shared<asset::MeshInstancesAsset>();
        after->terrainPaintRef = profileReference;
        if (owned) {
            const auto& beforeProfile = owned->asset->terrainPaintRef;
            const auto encodedBefore = asset::EncodeGuidRef(beforeProfile);
            if (PcgAssetIdentity(encodedBefore) == PcgAssetIdentity(after->terrainPaintRef)) {
                after->terrainPaintRef = beforeProfile;
            }
        }
        if(!after->instances.Replace(parts,lods,placements)) {
            return OpResult::Err("PCG_OUTPUT_INVALID","PCG output contains conflicting stable IDs or invalid definitions");
        }
        const bool includeHlod=wanted!=desired.end()?wanted->second->includeHlod:owned->metadata->includeHlod;
        if(owned&&asset::MeshInstancesAssetsEqual(*after,*owned->asset)&&owned->metadata->includeHlod==includeHlod) {
            continue;
        }
        change.name="PCG "+key.second+" ["+scene::WorldCellName(key.first)+"]";
        change.entity = owned ? owned->owner->GetID() : scene::EntityID{};
        change.identity = world_pcg_profile_draft::NodeToken(AuthoringState(context.ctx), scene.GetRenderSceneGeneration(), change.ownerId, change.entity);
        change.metadataLifetime = world_pcg_profile_draft::LifetimeToken<scene::WorldPcgGeneratedComponent>(
            AuthoringState(context.ctx), owned ? scene.GetComponentLifetime<scene::WorldPcgGeneratedComponent>(change.entity) : 0);
        change.instanceLifetime = world_pcg_profile_draft::LifetimeToken<scene::InstancedMeshComponent>(
            AuthoringState(context.ctx), owned ? scene.GetComponentLifetime<scene::InstancedMeshComponent>(change.entity) : 0);
        change.afterAsset=after;
        change.afterMetadata.volumeId=plan.volume->instanceId;
        change.afterMetadata.ruleKey=key.second;
        change.afterMetadata.cellX=key.first.x;
        change.afterMetadata.cellZ=key.first.z;
        change.afterMetadata.includeHlod=includeHlod;
        if(owned){
            change.before=*owned->component;
            change.beforeMetadata=*owned->metadata;
            change.beforeSignature=owned->signature;
            change.path=owned->path;
            change.reuse=util::path_util::IsChildPathText(change.path,asset::ProjectAssetsDirText(ctx.projectRoot));
            if (change.reuse) {
                if (!references) {
                    references = CountPlacementReferences(scene);
                }
                const auto found = references->find(PlacementPathKey(change.path));
                change.reuse = found != references->end() && found->second == 1;
            }
            if(change.reuse) {
                change.beforeAsset=std::make_shared<asset::MeshInstancesAsset>(*owned->asset);
                change.reference=owned->component->m_instanceSetRef.path;
            }
            change.after=*owned->component;
        }
        if (!change.reuse) {
            const auto file = asset::AssetDatabase::GenerateGuid();
            const auto folder = asset::AssetDatabase::DeriveGuid(plan.volume->instanceId, "PCG Assets");
            change.path = ctx.projectRoot + "/Assets/World/PCG/" + folder + "/" + file + ".meshinstances";
            if (util::file_io::Exists(util::path_util::FromUtf8(change.path))) {
                return OpResult::Err("PCG_FILE_CONFLICT", "PCG output path already exists without exclusive ownership: " + change.path);
            }
        }
        changes.push_back(std::move(change));
    }
    if(changes.empty()) {
        auto result=OpResult::Data(plan.summary);
        result.noChange=true;
        return result;
    }
    if (plan.terrainRefresh && totalPlacements > plan.profile.maxInstances) {
        return OpResult::Err("PCG_FAILED", "PCG instance budget exceeded after including retained placements");
    }
    size_t createCount=0;
    for(const auto& change:changes)if(change.created)++createCount;
    if(!scene.CanCreateGameObjects(createCount)) {
        return OpResult::Err("SCENE_CAPACITY","PCG owner budget exceeds scene capacity");
    }
    for(auto& change:changes){
        if(!change.reuse){
            if(!asset::SaveMeshInstancesAsset(change.path,*change.afterAsset)) {
                return OpResult::Err("WRITE_FAILED","PCG output could not be staged: "+change.path);
            }
            const auto guid=asset::AssetDatabase::GuidFromPath(change.path);
            if(guid.empty()) {
                return OpResult::Err("META_FAILED","PCG output metadata could not be staged: "+change.path);
            }
            const auto relative=util::path_util::ToUtf8(util::path_util::FromUtf8(change.path).lexically_relative(util::path_util::FromUtf8(ctx.projectRoot)));
            change.reference="guid:"+guid+"|"+relative;
            const auto* loaded=PlacementAsset(change.path);
            if(!loaded) {
                return OpResult::Err("LOAD_FAILED","PCG output readback failed: "+change.path);
            }
            change.afterAsset=std::make_shared<asset::MeshInstancesAsset>(*loaded);
            ctx.requests.Post(request::RefreshAssetBrowser{});
        }
        // 保存前の複数のストロークは最後に保存した基準を共有し、履歴が各下書きのリビジョンを持つ。
        change.persisted = LoadPersistedPlacement(AuthoringState(context.ctx), change.path);
        if (!change.persisted) {
            return OpResult::Err("LOAD_FAILED", "PCG saved placement baseline is missing: " + change.path);
        }
        if (change.reuse && !AssetDirtyRegistry::IsDirty(change.path)
            && !asset::MeshInstancesAssetsEqual(*change.beforeAsset, change.persisted->asset)) {
            return OpResult::Err("PCG_CONFLICT", "PCG placement differs from the saved baseline: " + change.path);
        }
        change.after.m_instanceSetRef={change.reference,asset::InstanceSetAsset::TYPE_NAME};
        change.after.ResetOverrides();
    }
    auto command=std::make_unique<PcgCommand>(ctx,std::move(changes));
    std::string diagnostic;
    if(!command->TryExecute(diagnostic)) {
        return OpResult::Err("PCG_CONFLICT",diagnostic);
    }
    auto result = OpResult::Data(plan.summary);
    result.data.Set("applied", true);
    result.data.Set("preservedOutsideCount", static_cast<int64_t>(keptOutside));
    if (terrainHistory) {
        *terrainHistory = std::move(command);
    } else {
        result.command = std::move(command);
    }
    return result;
}

} // namespace world_pcg_authoring
} // namespace fbzz::editor
