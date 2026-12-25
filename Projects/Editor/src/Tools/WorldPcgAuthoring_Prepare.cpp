/// @file    WorldPcgAuthoring_Prepare.cpp
/// @brief   World PCG の計画作り。地形・水・バイオーム・既存の生成物を読み取り、ルールを評価して PcgPlan を作る (シーンは変更しない)。
/// @author  Hasegawa Jin
/// @date    2026-12-09
#include "WorldPcgAuthoringInternal.hpp"

namespace fbzz::editor {
namespace world_pcg_authoring {

class PcgPointIndex {
public:
    template<class BoundsFor>
    PcgPointIndex(std::size_t count, BoundsFor boundsFor)
    {
        m_entries.reserve(count);
        m_matches.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            if (const auto bounds = boundsFor(i)) {
                m_entries.push_back({*bounds, i});
            } else {
                m_fallback.push_back(i);
            }
        }
        if (!m_entries.empty()) {
            Build(0, m_entries.size());
        }
    }

    /// @note 重なる範囲と、保守的な範囲を持たない供給元は、元の標本取りの順を保つ。
    std::span<const std::size_t> Query(float x, float z)
    {
        if (m_nodes.empty()) {
            return m_fallback;
        }
        m_matches.assign(m_fallback.begin(), m_fallback.end());
        Collect(0, x, z);
        if (m_matches.size() > 1) {
            std::sort(m_matches.begin(), m_matches.end());
        }
        return m_matches;
    }

private:
    struct Entry {
        scene::WorldCellBounds bounds; ///< 点の XZ 範囲 (保守的な外接範囲)。
        std::size_t source; ///< 範囲を返した元の点番号。
    };
    struct Node {
        scene::WorldCellBounds bounds; ///< この節以下の全項目を覆う XZ 範囲。
        std::size_t first, end, right; ///< first, end は m_entries 内の担当区間 [first,end)。right は右の子の節番号で、0 なら葉。左の子は次の節。
    };

    static bool Contains(const scene::WorldCellBounds& bounds, float x, float z)
    {
        return x >= bounds.min.x && x <= bounds.max.x && z >= bounds.min.z && z <= bounds.max.z;
    }

    std::size_t Build(std::size_t first, std::size_t end)
    {
        auto bounds = m_entries[first].bounds;
        for (auto i = first + 1; i < end; ++i) {
            IncludeXZ(bounds, m_entries[i].bounds);
        }
        const auto node = m_nodes.size();
        m_nodes.push_back({bounds, first, end, 0});
        if (end - first <= 4) {
            return node;
        }

        const bool alongX = static_cast<double>(bounds.max.x) - bounds.min.x
            >= static_cast<double>(bounds.max.z) - bounds.min.z;
        const auto center = [alongX](const auto& entry) {
            return alongX ? static_cast<double>(entry.bounds.min.x) + entry.bounds.max.x
                : static_cast<double>(entry.bounds.min.z) + entry.bounds.max.z;
        };
        const auto middle = first + (end - first) / 2;
        std::nth_element(m_entries.begin() + first, m_entries.begin() + middle, m_entries.begin() + end,
            [&](const Entry& a, const Entry& b) { return center(a) < center(b); });
        Build(first, middle);
        m_nodes[node].right = Build(middle, end);
        return node;
    }

    void Collect(std::size_t index, float x, float z)
    {
        const auto& node = m_nodes[index];
        if (!Contains(node.bounds, x, z)) {
            return;
        }
        if (node.right) {
            Collect(index + 1, x, z);
            Collect(node.right, x, z);
            return;
        }
        if (node.end - node.first == 1) {
            m_matches.push_back(m_entries[node.first].source);
            return;
        }
        for (auto i = node.first; i < node.end; ++i)
            if (Contains(m_entries[i].bounds, x, z)) {
                m_matches.push_back(m_entries[i].source);
            }
    }

    std::vector<Entry> m_entries; ///< 空間分割の葉が参照する項目。分割中に並べ替える。
    std::vector<Node> m_nodes; ///< 二分木の節。親の次に左の子を並べた配列。
    std::vector<std::size_t> m_fallback; ///< 保守的な範囲を持たず、常に候補として返す点番号。
    std::vector<std::size_t> m_matches; ///< 直近の Query が返す点番号の作業領域。
};

OpResult PreparePcg(OpContext& context,const OpArgs& args,PcgPlan& plan,bool preview,
    std::span<const scene::WorldCellBounds> terrainEdits)
{
    FBZZ_PROFILE_SCOPE("WorldPcg::Prepare");
    const int maxPoints = args.GetInt("maxPoints", 256);
    const int maxRejected = args.GetInt("maxRejectedPoints", 0);
    if (maxPoints < 0 || maxPoints > 1024 || maxRejected < 0 || maxRejected > static_cast<int>(scene::MAX_WORLD_PCG_DEBUG_SAMPLES)) {
        return OpResult::Err("BAD_ARG", "Preview point limits must be 0..1024");
    }
    auto& ctx=context.ctx;
    if(!Editable(ctx)) {
        return OpResult::Err("NOT_AVAILABLE","PCG authoring requires the editable scene");
    }
    auto& scene=*ctx.activeScene;
    plan.volume=scene.FindByGuid(args.GetString("volume"));
    const auto* savedVolume=plan.volume?plan.volume->GetComponent<scene::WorldPcgVolumeComponent>():nullptr;
    if(!savedVolume) {
        return OpResult::Err("NO_VOLUME","An enabled PCG volume is required");
    }
    const bool live = args.GetBool("live");
    const bool draft = args.Has("draftProfilePath") || args.Has("draftProfileText") || args.Has("draftSeed")
        || args.Has("draftBoundsMin") || args.Has("draftBoundsMax") || args.GetBool("draftUseProfileBounds")
        || args.Has("draftProtectManual") || args.Has("draftEnabled");
    if (!preview && (draft || live)) {
        return OpResult::Err("BAD_ARG", "Draft and live parameters belong to pcg.preview");
    }
    auto settings = *savedVolume;
    if (draft) {
        if (args.Has("draftBoundsMin") != args.Has("draftBoundsMax")
            || (args.Has("draftBoundsMin") && args.GetBool("draftUseProfileBounds"))) {
            return OpResult::Err("BAD_ARG", "Provide paired draft bounds or choose profile bounds");
        }
        if (args.Has("draftProfilePath")) {
            settings.profilePath = args.GetString("draftProfilePath");
        }
        if (args.GetBool("draftUseProfileBounds")) {
            settings.overrideBounds = false;
        }
        if (args.Has("draftBoundsMin")) {
            settings.overrideBounds = true;
            settings.boundsMin = args.GetVec3("draftBoundsMin");
            settings.boundsMax = args.GetVec3("draftBoundsMax");
        }
        if (args.Has("draftSeed")) {
            const int seed = args.GetInt("draftSeed", -1);
            if (seed < -1) {
                return OpResult::Err("BAD_ARG", "Draft seed must be -1 or nonnegative");
            }
            settings.overrideSeed = seed >= 0;
            settings.seed = seed >= 0 ? seed : 1;
        }
        settings.protectManual = args.GetBool("draftProtectManual", settings.protectManual);
        settings.enabled = args.GetBool("draftEnabled", settings.enabled);
    }
    const auto* volume = &settings;
    if (!volume->enabled) {
        return OpResult::Err("NO_VOLUME", "An enabled PCG volume is required");
    }
    const bool draftText = args.Has("draftProfileText");
    std::string diagnostic;
    {
        FBZZ_PROFILE_SCOPE("WorldPcg::PrepareProfile");
        plan.profilePath=ProfilePath(ctx,volume->profilePath,draftText);
        if (draftText) {
            plan.profileText = args.GetString("draftProfileText");
        }
        if(plan.profilePath.empty()||(!draftText&&!world_pcg_profile_draft::ReadProfileBytes(plan.profilePath,plan.profileText))
            ||!scene::DeserializeWorldPcgProfile(plan.profileText,plan.profile,diagnostic)) {
            return OpResult::Err("INVALID_PROFILE",diagnostic.empty()?"PCG profile cannot be read":diagnostic);
        }
    }
    if(volume->overrideBounds) {
        plan.profile.bounds={volume->boundsMin,volume->boundsMax};
    }
    if (volume->overrideSeed) {
        if (volume->seed < 0) {
            return OpResult::Err("BAD_ARG", "PCG seed must be nonnegative");
        }
        plan.profile.seed = static_cast<uint64_t>(volume->seed);
    }
    if(args.Has("boundsMin")!=args.Has("boundsMax")) {
        return OpResult::Err("BAD_ARG","Both boundsMin and boundsMax are required");
    }
    if(args.Has("boundsMin")) {
        plan.profile.bounds={args.GetVec3("boundsMin"),args.GetVec3("boundsMax")};
    }
    scene::GameObject* partitionOwner=nullptr;
    if(!args.GetString("partition").empty()){
        partitionOwner=scene.FindByGuid(args.GetString("partition"));
        if(!partitionOwner||!partitionOwner->GetComponent<scene::WorldPartitionComponent>()) {
            return OpResult::Err("NO_PARTITION","Configured partition owner is missing");
        }
    }else for(auto id:scene.GetEntities<scene::WorldPartitionComponent>()){
        auto* owner=scene.GetGameObject(id);
        if(!owner||owner->IsRuntimeGenerated()) {
            continue;
        }
        if(partitionOwner) {
            return OpResult::Err("AMBIGUOUS_PARTITION","Choose a partition explicitly when multiple configured controllers exist");
        }
        partitionOwner=owner;
    }
    if(partitionOwner) {
        const auto* partition=partitionOwner->GetComponent<scene::WorldPartitionComponent>();
        plan.profile.grid.origin=partition->gridOrigin;
        plan.profile.grid.cellSize=partition->cellSize;
    }
    if(!scene::ValidateWorldPcgProfile(plan.profile,diagnostic)) {
        return OpResult::Err("BAD_PROFILE",diagnostic);
    }
    plan.terrainRefresh = !terrainEdits.empty();
    if (plan.terrainRefresh) {
        const auto region = TerrainRefreshBounds(plan.profile, terrainEdits);
        if (!region) {
            auto result = OpResult::Ok();
            result.noChange = true;
            return result;
        }
        plan.profile.bounds = *region;
    }
    if (live && !FitsLiveCandidateBudget(plan.profile)) {
        return LivePreviewBudgetExceeded();
    }
    for(auto& rule:plan.profile.rules)if(rule.parts.empty()){
        const auto* definition=asset::ResolveMeshInstanceDefinition(rule.prototypeRef);
        if(!definition) {
            return OpResult::Err("NO_TEMPLATE","Cannot resolve PCG prototype: "+rule.prototypeRef);
        }
        rule.parts.assign(definition->Parts().begin(),definition->Parts().end());
        rule.lodHeights.assign(definition->LodHeights().begin(),definition->LodHeights().end());}
    struct Ground {
        const scene::TerrainComponent* data; ///< サンプリング対象の地形。所有しない。
        scene::Transform world; ///< 地形のワールド姿勢。
        std::string id; ///< 地形の識別子。
        std::map<std::string_view, std::vector<int>> materialLayers; ///< 材質名ごとのスプラット層番号。
        math::Matrix4 worldToLocal = math::Matrix4::Identity(); ///< ワールドから地形ローカルへの変換行列。
        bool uprightHeightfield = false; ///< 回転が恒等で追加メッシュを持たず、高さ場として直接問い合わせできるか。
    };
    struct Water {
        const scene::WaterComponent* data; ///< 水面コンポーネント。所有しない。
        scene::Transform world; ///< 水面のワールド姿勢。
        float wetHeightLimit; ///< 地点の最高高さ (ワールド Y) がこれを超える水面は候補から外す。制限なしは無限大。
    };
    struct Biome {
        const scene::WorldBiomeVolumeComponent* data; ///< バイオームボリューム。所有しない。
        std::string id; ///< バイオームの識別子。
    };
    std::vector<Ground> grounds;
    std::vector<Water> waters;
    std::vector<Biome> biomes;
    uint64_t guard=::fbzz::util::FBZZ_STABLE_HASH_BASIS;
    if (!plan.terrainRefresh) {
        AddHash(guard,scene.GetRenderSceneGeneration());
        AddHash(guard,context.undo.GetRevision());
        AddHash(guard,AssetDirtyRegistry::DiscardEpoch());
        AddHash(guard,HashText(plan.profileText));
        AddHash(guard,plan.volume->instanceId);
        AddHash(guard,volume->profilePath);
        AddHash(guard,volume->protectManual?1:0);
        AddHash(guard,partitionOwner?partitionOwner->instanceId:std::string{});
        AddHash(guard,volume->overrideBounds?1:0);
        AddVector(guard,volume->boundsMin);
        AddVector(guard,volume->boundsMax);
        AddHash(guard,volume->overrideSeed?1:0);
        AddHash(guard,static_cast<uint64_t>(volume->seed));
    }
    for(auto id:scene.GetEntities<scene::TerrainComponent>()){
        auto* owner=scene.GetGameObject(id);
        const auto* data = scene.GetComponent<scene::TerrainComponent>(id);
        scene::Transform world;
        if(!owner||!owner->activeInHierarchy()||!data||!data->enabled) {
            continue;
        }
        if(!ReadWorld(*owner,world)) {
            return OpResult::Err("INVALID_TRANSFORM","Terrain transform is invalid");
        }
        grounds.push_back({data,world,owner->instanceId});
        grounds.back().uprightHeightfield = ExactIdentityRotation(world.worldRotation)
            && data->surfaceIndices.empty();
        if (!plan.terrainRefresh) {
            AddHash(guard,owner->instanceId);
            AddHash(guard,data->surfaceRevision);
            AddHash(guard,data->vegetationRevision);
            AddVector(guard,world.worldPosition);
            AddVector(guard,world.worldScale);
            AddFloat(guard,world.worldRotation.x);
            AddFloat(guard,world.worldRotation.y);
            AddFloat(guard,world.worldRotation.z);
            AddFloat(guard,world.worldRotation.w);
        }
    }
    if(grounds.empty() && !plan.terrainRefresh) {
        return OpResult::Err("NO_TERRAIN","PCG requires authored terrain samples");
    }
    if (live && grounds.size() > 8) {
        return LivePreviewBudgetExceeded();
    }
    std::unordered_map<std::string_view, std::string> materialIdentities;
    const auto materialIdentity = [&](const std::string& reference) -> const std::string& {
        auto [entry, inserted] = materialIdentities.try_emplace(reference);
        if (inserted) {
            auto guid = asset::AssetDatabase::GuidFromRef(reference);
            if (guid.empty()) {
                guid = asset::AssetDatabase::TryGetGuidFromPath(asset::AssetManager::ResolveAssetPath(reference));
            }
            entry->second = guid.empty() ? NormalizeAssetPath(reference) : "guid:" + guid;
        }
        return entry->second;
    };
    std::map<std::string, std::set<std::string_view>> requestedMaterials;
    {
        FBZZ_PROFILE_SCOPE("WorldPcg::PrepareMaterials");
        if (!plan.profile.pathMaterial.empty()) {
            requestedMaterials[materialIdentity(plan.profile.pathMaterial)].insert(plan.profile.pathMaterial);
        }
        for (const auto& rule : plan.profile.rules) {
            for (const auto* material : {&rule.includeMaterial, &rule.excludeMaterial})
                if (!material->empty()) {
                    requestedMaterials[materialIdentity(*material)].insert(*material);
                }
        }
        if (!requestedMaterials.empty()) {
            for (auto& ground : grounds) {
                if (!ground.data->HasValidSplat()) {
                    continue;
                }
                for (int layer = 0; layer < ground.data->LayerCount(); ++layer) {
                    const auto& material = ground.data->layerMaterials[layer];
                    if (material.empty()) {
                        continue;
                    }
                    const auto matches = requestedMaterials.find(materialIdentity(material));
                    if (matches == requestedMaterials.end()) {
                        continue;
                    }
                    for (const auto ref : matches->second) {
                        ground.materialLayers[ref].push_back(layer);
                    }
                }
                if (!ground.materialLayers.empty()) {
                    ground.worldToLocal = math::Matrix4::Inverse(ground.world.GetWorldMatrix());
                }
            }
        }
    }
    for(auto id:scene.GetEntities<scene::WaterComponent>()){
        auto* owner=scene.GetGameObject(id);
        const auto* data = scene.GetComponent<scene::WaterComponent>(id);
        scene::Transform world;
        if(owner&&owner->activeInHierarchy()&&data&&data->enabled&&ReadWorld(*owner,world))
            waters.push_back({data, world, HorizonWetHeightLimit(*data, world)});}
    for(auto id:scene.GetEntities<scene::WorldBiomeVolumeComponent>()){
        const auto* owner=scene.GetGameObject(id);
        const auto* data=scene.GetComponent<scene::WorldBiomeVolumeComponent>(id);
        if (!owner || !owner->activeInHierarchy() || !data || !data->enabled) {
            continue;
        }

        // バイオームの水平範囲と高さの順序を確認し、次に適用する配置密度を検査する。
        constexpr char INVALID_BIOME[] = "Biome volume bounds or density are invalid";
        const auto& minimum = data->boundsMin;
        const auto& maximum = data->boundsMax;
        const bool validBounds = math::IsFinite(minimum) && math::IsFinite(maximum)
            && minimum.x < maximum.x && minimum.y <= maximum.y && minimum.z < maximum.z;
        if (!validBounds) {
            return OpResult::Err("BAD_BIOME", INVALID_BIOME);
        }
        if (!std::isfinite(data->density) || data->density < 0.0f || data->density > 1.0f) {
            return OpResult::Err("BAD_BIOME", INVALID_BIOME);
        }
        biomes.push_back({data, owner->instanceId});
    }
    std::sort(biomes.begin(), biomes.end(), [](const auto& a, const auto& b) { return a.data->priority == b.data->priority ? a.id < b.id : a.data->priority > b.data->priority; });
    if (live && (waters.size() > 8 || biomes.size() > 32)) {
        return LivePreviewBudgetExceeded();
    }
    std::size_t remainingRows = 65536;
    const auto spendRows = [&](std::size_t count) {
        if (!live) {
            return true;
        }
        if (count > remainingRows) {
            return false;
        }
        remainingRows -= count;
        return true;
    };
    auto protectionBounds = plan.profile.bounds;
    float protectionMargin = 0.0f;
    for (const auto& rule : plan.profile.rules)
        if (rule.protectedDistance > 0.0f) {
            protectionMargin = (std::max)(protectionMargin, rule.protectedDistance + rule.embedDepth + rule.embedJitter);
        }
    protectionBounds.min.x -= protectionMargin;
    protectionBounds.min.z -= protectionMargin;
    protectionBounds.max.x += protectionMargin;
    protectionBounds.max.z += protectionMargin;
    const bool sampleProtected = volume->protectManual && (!plan.terrainRefresh || protectionMargin > 0.0f);
    const bool validateOutsideDependencies = std::any_of(plan.profile.rules.begin(), plan.profile.rules.end(),
        [](const auto& rule) { return !rule.competitionGroup.empty() || !rule.canopyGroup.empty(); });
    auto ownedBounds = plan.profile.bounds;
    if (plan.profile.maxPlacementsPerCell) {
        const float padding = scene::VEGETATION_BUDGET_CELL_SIZE;
        ownedBounds.min.x -= padding;
        ownedBounds.min.z -= padding;
        ownedBounds.max.x += padding;
        ownedBounds.max.z += padding;
    }
    if (sampleProtected) {
        IncludeXZ(ownedBounds, protectionBounds);
    }
    std::vector<math::Vector3> protectedPositions;
    const auto protect = [&](const math::Vector3& position) {
        if (!plan.terrainRefresh || InBounds(protectionBounds, position)) {
            protectedPositions.push_back(position);
        }
    };
    const auto collectOwner = [&](scene::EntityID id) {
        auto* owner=scene.GetGameObject(id);
        const auto* component=scene.GetComponent<scene::InstancedMeshComponent>(id);
        if(!owner||owner->IsRuntimeGenerated()||!component) {
            return OpResult::Ok();
        }
        const auto* metadata=owner->GetComponent<scene::WorldPcgGeneratedComponent>();
        if(metadata&&metadata->volumeId==plan.volume->instanceId){
            Owned owned;
            auto* source=PlacementAsset(component->m_instanceSetRef.path, &owned.path);
            if(!source) {
                return OpResult::Err("MISSING_OUTPUT","Generated placement asset is missing; detach this owner before replacing it");
            }
            const auto base = source->instances.Snapshot();
            if (!base) {
                return OpResult::Err("MISSING_OUTPUT", "Generated placement data is invalid");
            }
            if (!spendRows(base->placements.size())) {
                return LivePreviewBudgetExceeded();
            }
            owned.owner=owner;
            owned.metadata=metadata;
            owned.component=component;
            owned.asset=source;
            owned.snapshot = component->Snapshot(source->instances);
            owned.validPose = ReadWorld(*owner, owned.world);
            const GroupKey key{{metadata->cellX,metadata->cellZ},metadata->ruleKey};
            if (plan.terrainRefresh && !validateOutsideDependencies && owned.snapshot && owned.validPose && ExactIdentityPose(owned.world)
                && !IntersectsXZ(plan.profile.bounds, scene::WorldCellFootprint(plan.profile.grid, key.first))) {
                const auto rows = PlacementBounds(AuthoringState(context.ctx), owned.snapshot);
                owned.outside = rows && !OverlapsQueryXZ(ownedBounds, *rows);
            }
            if (!owned.outside && owned.validPose) {
                owned.ReadSignature();
            }
            if (!plan.terrainRefresh) {
                AddHash(guard,owner->instanceId);
                AddHash(guard,owned.signature);
                AddHash(guard,metadata->signature);
                AddHash(guard,metadata->manualOverride?1:0);
                const auto& budget = component->m_vegetationBudget;
                AddHash(guard, budget.enabled ? 1 : 0);
                AddHash(guard, static_cast<uint64_t>(budget.drawDetailPerCell));
                AddHash(guard, static_cast<uint64_t>(budget.nearDetailPerCell));
                AddHash(guard, static_cast<uint64_t>(budget.shadowDetailPerCell));
                AddFloat(guard, component->m_lodBlend);
                AddHash(guard, static_cast<uint64_t>(component->m_shadowLod));
            }
            const bool protectOwner = !owned.outside && (metadata->manualOverride || (plan.terrainRefresh && owned.IsProtected()));
            if(!plan.owned.emplace(key,std::move(owned)).second) {
                return OpResult::Err("DUPLICATE_OUTPUT","PCG ownership keys are duplicated");
            }
            if(!protectOwner) {
                return OpResult::Ok();
            }
        }
        if(!sampleProtected||!owner->activeInHierarchy()||!component->m_enabled) {
            return OpResult::Ok();
        }
        const auto snapshot=component->Snapshot();
        scene::Transform world;
        if(!snapshot||!ReadWorld(*owner,world)) {
            return OpResult::Err("INVALID_PLACEMENT","Manual placement cannot be sampled");
        }
        if (!spendRows(snapshot->placements.size())) {
            return LivePreviewBudgetExceeded();
        }
        const auto matrix=world.GetWorldMatrix();
        for(const auto& p:snapshot->placements)if(p.active){const auto v=matrix*math::Vector4{p.position,1};protect({v.x,v.y,v.z});}
        return OpResult::Ok();
    };
    {
        FBZZ_PROFILE_SCOPE("WorldPcg::CollectOwners");
        const auto entities = plan.terrainRefresh && !sampleProtected
            ? scene.GetEntities<scene::WorldPcgGeneratedComponent>() : scene.GetEntities<scene::InstancedMeshComponent>();
        for (const auto id : entities) {
            auto result = collectOwner(id);
            if (!result.ok) {
                return result;
            }
        }
    }
    if(sampleProtected)for(auto id:scene.GetEntities<scene::MeshRenderer>()){
        auto* owner=scene.GetGameObject(id);
        if(!owner||owner->IsRuntimeGenerated()||!owner->activeInHierarchy()||owner->GetComponent<scene::WorldPcgGeneratedComponent>()) {
            continue;
        }
        scene::Transform world;if(ReadWorld(*owner,world)) {
            if (!spendRows(1)) {
                return LivePreviewBudgetExceeded();
            }
            protect(world.worldPosition);
        }}
    if (!plan.terrainRefresh) {
        for (const auto& point : protectedPositions) {
            AddVector(guard, point);
        }
    }
    float waterMargin = 0.0f, pathMargin = 0.0f, embedMargin = 0.0f;
    bool useWaterLevel = false, usePathBand = false;
    for (const auto& rule : plan.profile.rules) {
        const float distance = rule.maxWaterDistance < 1000000.0f ? rule.maxWaterDistance
            : rule.minWaterDistance + rule.waterFade;
        waterMargin = (std::max)(waterMargin, distance);
        embedMargin = (std::max)(embedMargin, rule.embedDepth + rule.embedJitter);
        useWaterLevel |= rule.useWaterLevel;
        if (rule.UsesPathBand()) {
            usePathBand = true;
            pathMargin = (std::max)(pathMargin, rule.maxPathDistance < 1000000.0f
                ? rule.maxPathDistance : rule.minPathDistance + rule.pathFade);
        }
    }
    if(waterMargin>10000) {
        return OpResult::Err("WATER_DISTANCE_BUDGET","Authoring water clearance is limited to 10000 world metres");
    }
    constexpr float WATER_LEVEL_SEARCH_RADIUS = 128.0f;
    const float waterSearch = useWaterLevel ? (std::max)(waterMargin, WATER_LEVEL_SEARCH_RADIUS) : waterMargin;
    std::vector<TerrainPaintClearance> clearances;
    std::size_t remainingClearanceWork = 131072;
    bool hasPathLayer = false;
    if ((waterSearch > 0 && !waters.empty()) || usePathBand) {
        std::vector<std::pair<const scene::WaterComponent*,const scene::Transform*>> views;for(const auto& water:waters)views.push_back({water.data,&water.world});
        const auto& b = plan.profile.bounds;
        const float embed = plan.terrainRefresh ? embedMargin : 0.0f;
        const std::vector<math::Vector3> corners{{b.min.x - embed, 0, b.min.z - embed}, {b.max.x + embed, 0, b.min.z - embed},
            {b.max.x + embed, 0, b.max.z + embed}, {b.min.x - embed, 0, b.max.z + embed}};
        const TerrainScatterBrush region{corners,0.25f,false,true,0};
        for (const auto& ground : grounds) {
            const auto found = ground.materialLayers.find(plan.profile.pathMaterial);
            const auto layers = found == ground.materialLayers.end() ? std::span<const int>{} : std::span<const int>{found->second};
            hasPathLayer |= usePathBand && !layers.empty();
            auto clearance = BuildTerrainPaintClearance(*ground.data, ground.world, region, layers, views,
                waters.empty() ? 0.0f : waterSearch, !usePathBand || layers.empty() ? 0.0f : (std::max)(0.25f, pathMargin),
                true, live ? &remainingClearanceWork : nullptr, useWaterLevel || clearances.empty());
            if (clearance.budgetExceeded) {
                return LivePreviewBudgetExceeded();
            }
            clearances.push_back(std::move(clearance));
        }
    }
    std::vector<scene::WorldPcgMaterialWeight> materialWeights;
    PcgPointIndex groundIndex(grounds.size(), [&](std::size_t i) -> std::optional<scene::WorldCellBounds> {
        const auto& ground = grounds[i];
        return ground.uprightHeightfield ? HeightfieldQueryBounds(*ground.data, ground.world) : std::nullopt;
    });
    PcgPointIndex waterIndex(waters.size(), [&](std::size_t i) { return SplineWaterQueryBounds(*waters[i].data); });
    PcgPointIndex biomeIndex(biomes.size(), [&](std::size_t i) -> std::optional<scene::WorldCellBounds> {
        return scene::WorldCellBounds{biomes[i].data->boundsMin, biomes[i].data->boundsMax};
    });
    const auto sampleGround = [&](float x, float z, scene::TerrainSurfaceSample& highest) {
        const Ground* highestGround = nullptr;
        for (const auto i : groundIndex.Query(x, z)) {
            const auto& ground = grounds[i];
            if (ground.uprightHeightfield) {
                const auto& world = ground.world;
                const auto& terrain = *ground.data;
                // ハイトフィールドの問い合わせと同じローカルの除算と、倍精度の端の範囲を使う。
                const float lx = (x - world.worldPosition.x) / world.worldScale.x;
                const float lz = (z - world.worldPosition.z) / world.worldScale.z;
                if (lx < 0.0f || lz < 0.0f || lx > (terrain.columns - 1) * static_cast<double>(terrain.cellSize)
                    || lz > (terrain.rows - 1) * static_cast<double>(terrain.cellSize)) {
                    continue;
                }
            }
            scene::TerrainSurfaceSample one;
            if (!scene::TrySampleTerrainWorld(*ground.data, ground.world, x, z, one)) {
                continue;
            }
            if (!highestGround || one.position.y > highest.position.y
                || (!requestedMaterials.empty() && one.position.y == highest.position.y && ground.id < highestGround->id)) {
                highest = one;
                highestGround = &ground;
            }
        }
        return highestGround;
    };
    struct WaterReading {
        scene::WaterSurfaceHeightSample sample; ///< 水面高さの取得結果。
        bool attempted = false; ///< 水面高さを問い合わせたか。
        bool valid = false; ///< 取得結果が有効か。
    };
    std::vector<WaterReading> waterReadings;
    waterReadings.resize(waters.size());
    std::span<const std::size_t> waterCandidates;
    std::optional<math::Vector3> waterPoint;
    // 基底と生息域の問い合わせは、同じワールド座標について順序付きの共通の接頭辞を共有する。
    const auto prepareWaterPoint = [&](const math::Vector3& position) {
        if (waterPoint && waterPoint->x == position.x && waterPoint->y == position.y && waterPoint->z == position.z) {
            return;
        }
        waterCandidates = waterIndex.Query(position.x, position.z);
        for (std::size_t i = 0; i < waterCandidates.size(); ++i) {
            waterReadings[i].attempted = false;
        }
        waterPoint = position;
    };
    const auto readWater = [&](std::size_t i) -> const WaterReading& {
        auto& reading = waterReadings[i];
        if (!reading.attempted) {
            const auto& water = waters[waterCandidates[i]];
            reading.valid = scene::TrySampleInsideWaterSurfaceHeightWorld(*water.data, water.world, *waterPoint, 0, reading.sample);
            reading.attempted = true;
        }
        return reading;
    };
    constexpr float DIAGONAL = 0.70710678f;
    constexpr float CLIFF_NORMAL_Y = 0.64278761f;
    const std::array<math::Vector2, 8> directions{{{1,0},{DIAGONAL,DIAGONAL},{0,1},{-DIAGONAL,DIAGONAL},
        {-1,0},{-DIAGONAL,-DIAGONAL},{0,-1},{DIAGONAL,-DIAGONAL}}};
    std::size_t remainingProbes = live ? 262144 : 4'000'000;
    bool habitatBudgetExceeded = false;
    const auto probe = [&](float x, float z, scene::TerrainSurfaceSample& surface) {
        if (remainingProbes < grounds.size()) {
            habitatBudgetExceeded = true;
            return false;
        }
        remainingProbes -= grounds.size();
        return sampleGround(x, z, surface) != nullptr;
    };
    /// @see https://pro.arcgis.com/en/pro-app/latest/tool-reference/spatial-analyst/how-surface-parameters-works.htm Esri Surface Parameters, Topographic Position Index.
    const auto relief = [&](const math::Vector3& position, float radius, float& value) {
        double sum = 0.0;
        int count = 0;
        for (const auto& direction : directions) {
            scene::TerrainSurfaceSample neighbor;
            if (!probe(position.x + direction.x * radius, position.z + direction.y * radius, neighbor)) {
                continue;
            }
            sum += neighbor.position.y;
            ++count;
        }
        if (count >= 4) {
            value = static_cast<float>(position.y - sum / count);
        }
    };
    const auto sampler=[&](float x,float z,scene::WorldPcgSurfaceSample& out){
        if (habitatBudgetExceeded) {
            return false;
        }
        scene::TerrainSurfaceSample highest;
        const auto* highestGround = sampleGround(x, z, highest);
        if (!highestGround) {
            return false;
        }
        out.position = highest.position;
        out.normal = highest.normal;
        if (!highestGround->materialLayers.empty()) {
            const auto& terrain = *highestGround->data;
            const auto local = highestGround->worldToLocal * math::Vector4{highest.position, 1.0f};
            const float width = (terrain.columns - 1) * terrain.cellSize;
            const float depth = (terrain.rows - 1) * terrain.cellSize;
            materialWeights.clear();
            if (local.x >= -0.001f && local.z >= -0.001f && local.x <= width + 0.001f && local.z <= depth + 0.001f) {
                for (const auto& [material, layers] : highestGround->materialLayers) {
                    float weight = 0.0f;
                    for (const int layer : layers) {
                        weight += SampleTerrainLayerWeight(terrain, local.x, local.z, layer);
                    }
                    materialWeights.push_back({material, (std::min)(weight, 1.0f)});
                }
            }
            out.materialWeights = materialWeights;
        }
        for (const auto i : biomeIndex.Query(x, z)) {
            const auto& biome = *biomes[i].data;
            if (x < biome.boundsMax.x && z < biome.boundsMax.z
                && highest.position.y >= biome.boundsMin.y && highest.position.y <= biome.boundsMax.y) {
                out.biome = biome.biome;
                out.biomeDensity = biome.density;
                break;
            }
        }
        prepareWaterPoint(highest.position);
        for (std::size_t i = 0; i < waterCandidates.size(); ++i) {
            if (highest.position.y > waters[waterCandidates[i]].wetHeightLimit) {
                continue;
            }
            const auto& reading = readWater(i);
            if (reading.valid && highest.position.y <= reading.sample.position.y + 0.15f) {
                out.water = true;
                out.waterDistance = 0.0f;
                break;
            }
        }
        if (!out.water && waterMargin > 0)
            for (const auto& clearance : clearances) {
                out.waterDistance = (std::min)(out.waterDistance, clearance.WaterDistance(highest.position, waterMargin));
            }
        return true;
    };
    const auto sampleHabitat = [&](const scene::WorldPcgRule& rule, scene::WorldPcgSurfaceSample& out) {
        if (hasPathLayer && rule.UsesPathBand()) {
            out.pathDistance = 1000000.0f;
            for (const auto& [reference, weight] : out.materialWeights)
                if (reference == plan.profile.pathMaterial && weight >= 0.35f) {
                    out.onPath = true;
                }
            for (const auto& clearance : clearances) {
                out.pathDistance = (std::min)(out.pathDistance, clearance.PathDistance(out.position, (std::max)(0.25f, pathMargin)));
            }
        }
        if (rule.UsesNearRelief()) {
            relief(out.position, 16.0f, out.nearRelief);
        }
        if (rule.UsesFarRelief()) {
            relief(out.position, 64.0f, out.farRelief);
        }
        if (const float cliffRadius = rule.maxCliffDistance; cliffRadius > 0.0f) {
            for (float radius = (std::min)(0.5f, cliffRadius); !habitatBudgetExceeded;
                    radius = (std::min)(radius * 1.5f, cliffRadius)) {
                for (const auto& direction : directions) {
                    scene::TerrainSurfaceSample source;
                    if (probe(out.position.x + direction.x * radius, out.position.z + direction.y * radius, source)
                        && source.position.y > out.position.y && source.normal.y >= 0.0f
                        && source.normal.y <= CLIFF_NORMAL_Y
                        && source.normal.x * direction.x + source.normal.z * direction.y < 0.0f) {
                        out.cliffDistance = radius;
                        break;
                    }
                }
                if (std::isfinite(out.cliffDistance) || radius == cliffRadius) {
                    break;
                }
            }
        }
        if (!rule.useWaterLevel) {
            return;
        }
        prepareWaterPoint(out.position);
        for (std::size_t i = 0; i < waterCandidates.size(); ++i) {
            const auto& reading = readWater(i);
            if (!reading.valid) {
                continue;
            }
            const auto& water = waters[waterCandidates[i]];
            const float offset = (out.position.y - water.world.worldPosition.y) - reading.sample.baseHeightOffset;
            if (offset >= -reading.sample.waterDepthLimit
                && (!std::isfinite(out.waterOffset) || std::abs(offset) < std::abs(out.waterOffset))) {
                out.waterOffset = offset;
            }
        }
        if (!out.water && !std::isfinite(out.waterOffset)) {
            float nearestSquared = std::numeric_limits<float>::infinity();
            for (const auto& clearance : clearances) {
                math::Vector3 shore;
                if (!clearance.NearestWater(out.position, WATER_LEVEL_SEARCH_RADIUS, shore)) {
                    continue;
                }
                const float dx = out.position.x - shore.x, dz = out.position.z - shore.z;
                const float squared = dx * dx + dz * dz;
                if (squared < nearestSquared) {
                    nearestSquared = squared;
                    out.waterOffset = (std::max)(0.0f, out.position.y - shore.y);
                }
            }
        }
    };
    scene::WorldPcgDiagnostics samples;
    samples.maxSamples = static_cast<std::size_t>(maxRejected);
    bool generated;
    {
        FBZZ_PROFILE_SCOPE("WorldPcg::EvaluateRules");
        generated = scene::GenerateWorldPcg(plan.profile, sampler, protectedPositions,
            plan.generated, diagnostic, {sampleHabitat, maxRejected > 0 ? &samples : nullptr});
    }
    if (habitatBudgetExceeded) return live ? LivePreviewBudgetExceeded()
        : OpResult::Err("HABITAT_SAMPLE_BUDGET", "Narrow the region or increase placement spacing.");
    if (!generated) {
        return OpResult::Err("PCG_FAILED",diagnostic);
    }
    if (auto result = ValidateRetainedPlacements(plan); !result.ok) {
        return result;
    }
    if (plan.terrainRefresh) {
        return OpResult::Ok();
    }
    AddHash(guard,plan.generated.fingerprint);
    plan.expected=Hex(guard);
    auto& summary=plan.summary;
    summary.Set("schemaVersion",1);
    summary.Set("volume",plan.volume->instanceId);
    summary.Set("profile",plan.profilePath);
    if (draft) {
        summary.Set("draft", true);
    } else {
        summary.Set("expected",plan.expected);
    }
    summary.Set("partition",partitionOwner?partitionOwner->instanceId:std::string{});
    summary.Set("profileReference", savedVolume->profilePath);
    summary.Set("candidateCount",static_cast<int64_t>(plan.generated.stats.candidates));
    summary.Set("instanceCount",static_cast<int64_t>(plan.generated.stats.accepted));
    summary.Set("groupCount",static_cast<int64_t>(plan.generated.groups.size()));
    summary.Set("fingerprint",plan.generated.fingerprint);
    summary.Set("maxPlacementsPerCell", static_cast<int64_t>(plan.profile.maxPlacementsPerCell));
    summary.Set("placementBudgetCellSize", scene::VEGETATION_BUDGET_CELL_SIZE);
    DescribePcgBounds(summary, plan.profile);
    summary.Set("waterDistanceAccuracy","authored shoreline segments; 16-step distance bisection within requested clearance");
    auto rejected=OpData::MakeObject();
    const auto& stats=plan.generated.stats;
    rejected.Set("noSurface",static_cast<int64_t>(stats.noSurface));
    rejected.Set("biome",static_cast<int64_t>(stats.biomeRejected));
    rejected.Set("density",static_cast<int64_t>(stats.densityRejected));
    rejected.Set("height",static_cast<int64_t>(stats.heightRejected));
    rejected.Set("slope",static_cast<int64_t>(stats.slopeRejected));
    rejected.Set("water",static_cast<int64_t>(stats.waterRejected));
    rejected.Set("exclusion",static_cast<int64_t>(stats.exclusionRejected));
    rejected.Set("protected",static_cast<int64_t>(stats.protectedRejected));
    rejected.Set("cellBudget", static_cast<int64_t>(stats.cellBudgetRejected));
    rejected.Set("patch", static_cast<int64_t>(stats.patchRejected));
    rejected.Set("neighbor", static_cast<int64_t>(stats.neighborRejected));
    rejected.Set("spacing", static_cast<int64_t>(stats.spacingRejected));
    rejected.Set("material", static_cast<int64_t>(stats.materialRejected));
    rejected.Set("competition", static_cast<int64_t>(stats.competitionRejected));
    rejected.Set("aspect", static_cast<int64_t>(stats.aspectRejected));
    rejected.Set("canopy", static_cast<int64_t>(stats.canopyRejected));
    rejected.Set("waterLevel", static_cast<int64_t>(stats.waterLevelRejected));
    rejected.Set("relief", static_cast<int64_t>(stats.reliefRejected));
    rejected.Set("cliff", static_cast<int64_t>(stats.cliffRejected));
    rejected.Set("path", static_cast<int64_t>(stats.pathRejected));
    summary.Set("rejected",std::move(rejected));
    auto points = OpData::MakeArray();
    std::set<scene::WorldCellId> cells;
    std::map<std::string, int64_t> counts;
    for (const auto& rule : plan.profile.rules) {
        counts.emplace(rule.key, 0);
    }
    const auto pointCount = (std::min)(stats.accepted, static_cast<uint64_t>(maxPoints));
    uint64_t sampled = 0, groupStart = 0;
    for (const auto& group : plan.generated.groups) {
        cells.insert(group.cell);
        counts[group.ruleKey] += static_cast<int64_t>(group.placements.size());
        const auto groupEnd = groupStart + group.placements.size();
        while (sampled < pointCount) {
            const auto index = sampled * stats.accepted / pointCount;
            if (index >= groupEnd) {
                break;
            }
            const auto& placement = group.placements[static_cast<std::size_t>(index - groupStart)];
            auto point = OpData::MakeObject();
            point.Set("position", placement.position + scene::WorldCellOrigin(plan.profile.grid, group.cell));
            point.Set("rule", group.ruleKey);
            point.Set("id", static_cast<int64_t>(placement.id));
            points.Push(std::move(point));
            ++sampled;
        }
        groupStart = groupEnd;
    }
    auto ruleCounts = OpData::MakeObject();
    for (const auto& [rule, count] : counts) {
        ruleCounts.Set(rule, count);
    }
    summary.Set("ruleCounts", std::move(ruleCounts));
    auto rejectedPoints = OpData::MakeArray();
    for (const auto& site : samples.rejected) {
        auto point = OpData::MakeObject();
        point.Set("position", site.position);
        point.Set("rule", site.ruleKey);
        point.Set("reason", std::string(site.reason));
        rejectedPoints.Push(std::move(point));
    }
    summary.Set("rejectedPoints", std::move(rejectedPoints));
    summary.Set("cellCount",static_cast<int64_t>(cells.size()));
    summary.Set("points",std::move(points));
    summary.Set("applied",false);
    return OpResult::Ok();
}

} // namespace world_pcg_authoring
} // namespace fbzz::editor
