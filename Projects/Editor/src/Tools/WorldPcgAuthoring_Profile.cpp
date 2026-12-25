/// @file    WorldPcgAuthoring_Profile.cpp
/// @brief   World PCG のプロファイルとボリュームの編集。プロファイルの検査・保存、ボリュームの設定・検査・切り離しと、その Undo トークンおよびチェック付きコマンド。
/// @author  Hasegawa Jin
/// @date    2026-12-09
#include "WorldPcgAuthoringInternal.hpp"

namespace fbzz::editor {
namespace world_pcg_profile_draft {

bool ReadProfileBytes(const std::string& path, std::string& bytes)
{
    // filesystem::path のオーバーロードはバイナリのまま。string のオーバーロードは Windows で CRLF を正規化する。
    std::error_code error;
    const auto size = std::filesystem::file_size(util::path_util::FromUtf8(path), error);
    if(error||size>8*1024*1024) {
        return false;
    }
    return util::file_io::ReadText(util::path_util::FromUtf8(path), bytes);
}

std::string ExistingReference(const std::string& path)
{
    const auto guid=asset::AssetDatabase::TryGetGuidFromPath(path);
    const auto relative=util::path_util::FromUtf8(path).lexically_relative(
        util::path_util::FromUtf8(asset::AssetDatabase::ProjectRoot()));
    const auto hint=util::path_util::ToUtf8(relative);
    return guid.empty()?hint:"guid:"+guid+"|"+hint;
}

OpData ProfileData(const std::string& path,const std::string& text,const scene::WorldPcgProfile& profile)
{
    auto data=OpData::MakeObject();
    data.Set("path",path);
    data.Set("text",text);
    data.Set("fingerprint",world_pcg_authoring::HashText(text));
    data.Set("reference",path.empty()?std::string{}:ExistingReference(path));
    data.Set("key",profile.key);
    data.Set("name",profile.name);
    data.Set("ruleCount",static_cast<int64_t>(profile.rules.size()));
    data.Set("maxPlacementsPerCell", static_cast<int64_t>(profile.maxPlacementsPerCell));
    data.Set("placementBudgetCellSize", scene::VEGETATION_BUDGET_CELL_SIZE);
    return data;
}

template<typename T> bool Same(const T& a,const T& b)
{
    if constexpr(std::is_same_v<T,scene::WorldPcgVolumeComponent>)
        return a.enabled==b.enabled&&a.profilePath==b.profilePath&&a.overrideBounds==b.overrideBounds
            &&a.boundsMin==b.boundsMin&&a.boundsMax==b.boundsMax&&a.overrideSeed==b.overrideSeed
            &&a.seed==b.seed&&a.protectManual==b.protectManual;
    else return a.volumeId==b.volumeId&&a.ruleKey==b.ruleKey&&a.signature==b.signature
        &&a.cellX==b.cellX&&a.cellZ==b.cellZ&&a.manualOverride==b.manualOverride&&a.includeHlod==b.includeHlod;
}

template<typename Ignored> std::string SnapshotMetadata(scene::Scene& scene,scene::GameObject& node)
{
    std::ostringstream out;
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    const auto text = [&](std::string_view value) { out << value.size() << ':' << value << ';'; };
    text(node.instanceId);
    text(node.name);
    text(node.tag);
    text(node.prefabAssetPath);
    text(node.prefabSourceId);
    text(node.prefabSourceSnapshot);
    text(node.GetParent()?node.GetParent()->instanceId:std::string{});
    out<<node.layer<<';'<<node.activeSelf()<<';'<<node.IsRuntimeGenerated()<<';';
    const auto vec = [&](const math::Vector3& v) { out << v.x << ',' << v.y << ',' << v.z << ';'; };
    vec(node.transform.position);
    vec(node.transform.scale);
    const auto q=node.transform.rotation;
    out<<q.x<<','<<q.y<<','<<q.z<<','<<q.w<<';';
    out<<node.GetChildCount()<<';';
    for(int i=0;i<node.GetChildCount();++i) {
        text(node.GetChild(i)->instanceId);
    }
    scene::ForEachRegisteredComponent([&]<typename T,typename Registration>(){
        if constexpr(!std::is_same_v<T,Ignored>){const auto lifetime=scene.GetComponentLifetime<T>(node.GetID());
            if(lifetime) {
                text(Registration::serializedName);
                out<<(std::is_same_v<T,scene::InstancedMeshComponent>?0:lifetime)<<';';
            }}
    });
    if(const auto* instances=node.GetComponent<scene::InstancedMeshComponent>()){
        text(instances->m_instanceSetRef.path);
        out<<instances->m_enabled<<';'<<instances->m_castShadows<<';'<<instances->m_maxDistance<<';';
        out << instances->m_lodBlend << ';' << instances->m_shadowLod << ';';
        const auto& budget = instances->m_vegetationBudget;
        out << budget.enabled << ';' << budget.drawDetailPerCell << ';' << budget.nearDetailPerCell << ';'
            << budget.shadowDetailPerCell << ';';
        const auto snapshot=instances->Snapshot();
        out<<(snapshot?snapshot->revision:0)<<';';
    }
    return out.str();
}

std::shared_ptr<NodeIdentity> NodeToken(WorldPcgAuthoringState& state,uint64_t generation,const std::string& id,scene::EntityID entity)
{
    PruneExpiredTokens(state.nodeTokens, state.nodeTokensNextPrune);
    auto& weak=state.nodeTokens[{generation,id}];
    if(auto current=weak.lock()) {
        return current;
    }
    auto token=std::make_shared<NodeIdentity>();
    token->entity=entity;
    weak=token;
    return token;
}

void SyncGeneratedToken(WorldPcgAuthoringState& state,uint64_t generation,scene::GameObject& owner,const std::shared_ptr<uint64_t>& token,const std::shared_ptr<uint64_t>& instanceToken)
{
    NodeToken(state,generation,owner.instanceId,owner.GetID())->entity=owner.GetID();
    const auto lifetime=owner.GetScene()->GetComponentLifetime<scene::WorldPcgGeneratedComponent>(owner.GetID());
    *token=lifetime;
    if(lifetime) {
        state.LifetimeTokens<scene::WorldPcgGeneratedComponent>().tokens[lifetime]=token;
    }
    const auto instances=owner.GetScene()->GetComponentLifetime<scene::InstancedMeshComponent>(owner.GetID());
    *instanceToken=instances;
    if(instances) {
        state.LifetimeTokens<scene::InstancedMeshComponent>().tokens[instances]=instanceToken;
    }
}

template<typename T> class CheckedPcgComponentCommand final : public ICommand {
public:
    CheckedPcgComponentCommand(EditorContext& context,std::string id,std::optional<T> before,
        std::optional<T> after,bool created,std::string label)
        :m_context(context),m_scene(context.editScene),m_generation(m_scene->GetRenderSceneGeneration()),
         m_id(std::move(id)),m_before(std::move(before)),m_after(std::move(after)),m_created(created),m_label(std::move(label))
    {
        scene::EntityID entity{};
        uint64_t lifetime = 0;
        if(auto* node=m_scene->FindByGuid(m_id)) {
            entity=node->GetID();
            lifetime=m_scene->GetComponentLifetime<T>(entity);
            m_metadata=SnapshotMetadata<T>(*m_scene,*node);
        }
        m_identity=NodeToken(AuthoringState(context),m_generation,m_id,entity);
        m_lifetime=LifetimeToken<T>(AuthoringState(context),lifetime);
    }
    std::string GetDescription() const override { return m_label; }
    bool SupportsLegacyComposition() const override { return false; }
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
    bool ValidateHistory(std::string& reason) const override { return Check(reason); }
    bool TryExecute(std::string& reason) override
    {
        if(m_applied) {
            return Reject(reason,"PCG command is already applied");
        }
        if(!Check(reason)) {
            return false;
        }
        auto* node=m_scene->FindByGuid(m_id);
        if (m_created) {
            node = m_scene->TryCreateGameObject("World PCG Volume");
            if (!node) {
                return Reject(reason, "Scene entity capacity exhausted");
            }
            node->instanceId = m_id;
            m_identity->entity = node->GetID();
        }
        Apply(*node,m_after);
        m_applied=true;
        Capture(*node);
        m_context.sceneDirty=true;
        if(m_context.markSceneDirty) {
            m_context.markSceneDirty();
        }
        reason.clear();
        return true;
    }
    bool TryUndo(std::string& reason) override
    {
        if(!m_applied) {
            return Reject(reason,"PCG command is not applied");
        }
        if(!Check(reason)) {
            return false;
        }
        auto* node=m_scene->FindByGuid(m_id);
        if(m_created){
            size_t count=0;
            scene::ForEachRegisteredComponent([&]<typename U, typename Registration>() {(void)sizeof(Registration);if(m_scene->HasComponent<U>(m_identity->entity)){++count;
} });
            if(count!=1||node->GetChildCount()!=0) {
                return Reject(reason,"Created PCG volume contains manual additions");
            }
            if(!m_scene->DestroyGameObject(m_identity->entity)) {
                return Reject(reason,"PCG volume could not be removed");
            }
            *m_lifetime = 0;
            m_identity->entity = {};
            m_metadata.clear();
        }else {
            Apply(*node,m_before);
            Capture(*node);
        }
        m_applied=false;
        m_context.sceneDirty=true;
        if(m_context.markSceneDirty) {
            m_context.markSceneDirty();
        }
        reason.clear();
        return true;
    }
private:
    static bool Reject(std::string& reason, const char* text)
    {
        reason = text;
        return false;
    }
    bool Check(std::string& reason) const
    {
        if(!world_pcg_authoring::Editable(m_context)||m_context.editScene!=m_scene||m_scene->GetRenderSceneGeneration()!=m_generation) {
            return Reject(reason,"PCG editing Scene changed");
        }
        auto* node=m_scene->FindByGuid(m_id);
        if (m_created && !m_applied) {
            if (node) {
                return Reject(reason, "PCG volume identity is already occupied");
            }
            if (!m_scene->CanCreateGameObjects()) {
                return Reject(reason, "Scene entity capacity exhausted");
            }
            reason.clear();
            return true;
        }
        if(!node||node->GetID()!=m_identity->entity||SnapshotMetadata<T>(*m_scene,*node)!=m_metadata) {
            return Reject(reason,"PCG node was changed outside this command");
        }
        const auto& expected=m_applied?m_after:m_before;
        const auto* current=node->GetComponent<T>();
        if(static_cast<bool>(expected)!=(current!=nullptr)||m_scene->GetComponentLifetime<T>(m_identity->entity)!=*m_lifetime
            ||(current&& !Same(*current,*expected))) {
            return Reject(reason,"PCG component value or lifetime changed");
        }
        reason.clear();
        return true;
    }
    void Apply(scene::GameObject& node,const std::optional<T>& value)
    {
        if (value) {
            if (auto* current = node.GetComponent<T>()) {
                *current = *value;
            } else {
                node.AddComponent<T>(*value);
            }
        } else {
            node.RemoveComponent<T>();
        }
    }
    void Capture(scene::GameObject& node)
    {
        *m_lifetime = m_scene->GetComponentLifetime<T>(node.GetID());
        if (*m_lifetime) {
            AuthoringState(m_context).LifetimeTokens<T>().tokens[*m_lifetime] = m_lifetime;
        }
        m_metadata = SnapshotMetadata<T>(*m_scene, node);
    }
    EditorContext& m_context; ///< 操作対象のエディターコンテキスト。
    scene::Scene* m_scene; ///< 対象シーン。
    uint64_t m_generation = 0; ///< 記録時のシーン世代。
    std::shared_ptr<uint64_t> m_lifetime; ///< コンポーネントの寿命トークン。
    std::shared_ptr<NodeIdentity> m_identity; ///< ノードの同一性。
    std::string m_id, m_metadata; ///< m_id は対象の識別子、m_metadata は記録したメタデータ。
    std::optional<T> m_before, m_after; ///< 適用前後のコンポーネント値。
    bool m_created = false, m_applied = false; ///< m_created は新規作成か、m_applied は適用済みか。
    std::string m_label; ///< コマンドの表示名。
};

template<typename T> OpResult ApplyChecked(EditorContext& context,std::string node,std::optional<T> before,
    std::optional<T> after,bool created,const char* label)
{
    auto command=std::make_unique<CheckedPcgComponentCommand<T>>(context,node,std::move(before),std::move(after),created,label);
    std::string reason;
    if (!command->TryExecute(reason)) {
        return OpResult::Err("CONFLICT", reason);
    }
    auto data=OpData::MakeObject();
    data.Set("node",node);
    data.Set("volume",node);
    data.Set("created",created);
    auto result=OpResult::Data(std::move(data));
    result.command=std::move(command);
    return result;
}

} // namespace world_pcg_profile_draft

OpResult InspectWorldPcgProfile(OpContext& context,const OpArgs& args)
{
    using namespace world_pcg_profile_draft;
    const auto input=args.GetString("path");
    std::string path,text,diagnostic;
    scene::WorldPcgProfile profile;
    const auto preset = args.GetString("preset");
    if (!preset.empty() && (!input.empty() || preset != "rocks")) {
        return OpResult::Err("BAD_ARG", "Use preset=rocks without a saved path");
    }
    if(input.empty()){
        if (preset == "rocks") {
            const auto rock = args.GetString("rockSource"), pebble = args.GetString("pebbleSource");
            if (rock.empty() || pebble.empty()) {
                return OpResult::Err("BAD_ARG", "Rock and pebble prototype references are required");
            }
            profile = scene::CreateRockNaturePcgProfile(rock, pebble);
        } else {
            scene::WorldPcgRule rule;
            rule.key = "trees";
            rule.name = "Trees";
            rule.parts = {{"primitive:cube", "Assets/Materials/Default.mat", 0}};
            rule.lodHeights = {0};
            profile.rules.push_back(std::move(rule));
        }
        if(!scene::SerializeWorldPcgProfile(profile,text,diagnostic)) {
            return OpResult::Err("BAD_PROFILE",diagnostic);
        }
    }else{
        path=world_pcg_authoring::ProfilePath(context.ctx,input,false);
        if(path.empty()) {
            return OpResult::Err("BAD_PATH","Choose an existing .pcg inside the project Assets directory");
        }
        if(!ReadProfileBytes(path,text)||!scene::DeserializeWorldPcgProfile(text,profile,diagnostic)) {
            return OpResult::Err("BAD_PROFILE",diagnostic.empty()?"Profile could not be read":diagnostic);
        }
    }
    auto data=ProfileData(path,text,profile);
    data.Set("example",input.empty());
    data.Set("format","fbzz.pcg");
    data.Set("version",1);
    data.Set("boundsCoordinates","world half-open XZ; Y ignored");
    auto vegetation = OpData::MakeObject();
    vegetation.Set("minSpacing", "Minimum XZ separation within this rule in metres. Zero disables it.");
    vegetation.Set("patchGroup/minPatch/maxPatch", "Optional shared habitat mask and accepted [0,1] band. Use the same noiseScale for a shared mask.");
    vegetation.Set("neighborRule/minNeighborDistance/maxNeighborDistance", "Filter by an earlier rule's emitted placements in world XZ metres. Zero upper bound is unlimited.");
    vegetation.Set("waterFade", "Metres used to feather density at the shoreline distance limits. Zero disables it.");
    vegetation.Set("heightFade/slopeFade", "Feather density inside height bounds in world metres and slope bounds in degrees. Zero disables each fade.");
    vegetation.Set("aspectHeading/aspectHalfAngle/aspectMinSlope/aspectFade", "Downhill sector in degrees: +Z is 0, +X is 90. Half-angle 180 disables it; slopes below aspectMinSlope stay neutral.");
    vegetation.Set("canopySourceGroup/canopyGroup/canopyRadius/minCanopyCount/maxCanopyCount", "Count emitted roots from multiple rules inside a world XZ radius. Counts are inclusive; -1 is an unlimited maximum.");
    vegetation.Set("scaleCompetitionRadius", "Multiply the rule's competition radius by the chosen placement scale.");
    vegetation.Set("scaleBias", "Scale distribution exponent [0.1,8]. Above one favors small stones; one preserves uniform legacy sizes.");
    vegetation.Set("embedJitter", "Stable additional embedding [0,embedJitter] in world metres. Does not move the unembedded sampling site.");
    vegetation.Set("alignDownslope/downslopeJitter", "Align +Y to the surface and +Z downhill, with a seeded angular spread in degrees. Flat sites use yaw.");
    vegetation.Set("waterLevelFade", "Feather density inside both signed water-height limits in metres. Requires useWaterLevel.");
    vegetation.Set("useWaterLevel/minWaterOffset/maxWaterOffset", "Signed height in metres above the water level. Negative bands allow underwater plants.");
    vegetation.Set("minNearRelief/maxNearRelief/minFarRelief/maxFarRelief", "Signed height relative to neighboring terrain at 16 m and 64 m.");
    vegetation.Set("maxCliffDistance/cliffFarScale", "Taper rock density and size outward from an uphill cliff face.");
    vegetation.Set("pathMaterial/minPathDistance/maxPathDistance/pathFade", "Set pathMaterial on the profile and define each rule's band beyond its painted edge in world metres.");
    vegetation.Set("includeMaterial/minMaterialWeight", "Require this saved terrain material and multiply density by its weight. Default minimum 0.25.");
    vegetation.Set("excludeMaterial/excludeMaterialWeight", "Reject sites painted with this material. Default threshold 0.35.");
    vegetation.Set("competitionGroup/competitionRadius/competitionPriority", "Keep exclusion discs in this group apart. Radii use world metres; higher priority wins within a dependency stage.");
    data.Set("vegetationRules", std::move(vegetation));
    data.Set("rockPreset", "preset=rocks, rockSource and pebbleSource returns six editable rules without modifying files or the Scene. Tune scales for your source geometry; material masks distinguish river and sea beds.");
    return OpResult::Data(std::move(data));
}

OpResult SaveWorldPcgProfile(OpContext& context,const OpArgs& args)
{
    using namespace world_pcg_profile_draft;
    const auto* play=context.ctx.playMode;
    if(context.ctx.projectRoot.empty()||context.ctx.managedBuildBusy||(play&&(!play->IsInEditor()||play->HasPendingRestore()))) {
        return OpResult::Err("NOT_EDITABLE","PCG profile saving requires an open project in Edit mode without a pending restore or managed build");
    }
    const auto path=world_pcg_authoring::ProfilePath(context.ctx,args.GetString("path"),true);
    if(path.empty()) {
        return OpResult::Err("BAD_PATH","Choose a .pcg path inside the project Assets directory");
    }
    std::string diagnostic;
    scene::WorldPcgProfile profile;
    if(!scene::DeserializeWorldPcgProfile(args.GetString("text"),profile,diagnostic)) {
        return OpResult::Err("BAD_PROFILE",diagnostic);
    }
    std::string canonical;
    if (!scene::SerializeWorldPcgProfile(profile, canonical, diagnostic)) {
        return OpResult::Err("BAD_PROFILE", diagnostic);
    }
    std::error_code error;
    const bool exists = std::filesystem::exists(util::path_util::FromUtf8(path), error);
    if(error) {
        return OpResult::Err("IO_FAILED","Cannot inspect the current profile file");
    }
    std::string before;
    if (exists && !ReadProfileBytes(path, before)) {
        return OpResult::Err("IO_FAILED", "Cannot read the current profile file");
    }
    if(args.Has("expected")&&args.GetString("expected")!=(exists?world_pcg_authoring::HashText(before):std::string{})) {
        return OpResult::Err("CONFLICT","Profile changed since it was inspected");
    }
    if(exists&&canonical==before) {
        auto result=OpResult::Data(ProfileData(path,before,profile));
        result.noChange=true;
        return result;
    }
    if(exists&&!args.Has("expected")) {
        return OpResult::Err("CONFLICT","Replacing a profile requires its inspected fingerprint");
    }
    if(!scene::SaveWorldPcgProfile(path,profile,diagnostic)) {
        return OpResult::Err("IO_FAILED",diagnostic);
    }
    if(asset::AssetDatabase::GuidFromPath(path).empty()) {
        return OpResult::Err("META_FAILED","Profile was saved but its metadata could not be registered: "+path);
    }
    context.ctx.requests.Post(request::RefreshAssetBrowser{});
    std::string saved;
    if (!ReadProfileBytes(path, saved)) {
        return OpResult::Err("IO_FAILED", "Profile was saved but could not be read back: " + path);
    }
    return OpResult::Data(ProfileData(path,saved,profile));
}

OpResult ConfigureWorldPcgVolume(OpContext& context,const OpArgs& args)
{
    if(!context.undo.IsRecordingEnabled()) {
        return OpResult::Err("NOT_AVAILABLE","PCG volume editing requires enabled Undo recording");
    }
    using namespace world_pcg_profile_draft;
    auto& ctx=context.ctx;
    if(!world_pcg_authoring::Editable(ctx)||!ctx.editScene) {
        return OpResult::Err("NOT_EDITABLE","PCG authoring requires the Edit Scene");
    }
    const auto requested=args.GetString("volume");
    auto* node=requested.empty()?nullptr:ctx.editScene->FindByGuid(requested);
    if(!requested.empty()&&!node) {
        return OpResult::Err("NOT_FOUND","PCG volume node does not exist");
    }
    std::optional<scene::WorldPcgVolumeComponent> before;
    if (node) {
        if (const auto* old = node->GetComponent<scene::WorldPcgVolumeComponent>()) {
            before = *old;
        }
    }
    scene::WorldPcgVolumeComponent after=before.value_or(scene::WorldPcgVolumeComponent{});
    const auto input=args.Has("profile")?args.GetString("profile"):after.profilePath;
    if(input.empty()) {
        return OpResult::Err("BAD_ARG","A profile is required when creating a PCG volume");
    }
    const auto path=world_pcg_authoring::ProfilePath(ctx,input,false);
    if(path.empty()) {
        return OpResult::Err("BAD_PATH","Choose an existing .pcg profile in project Assets");
    }
    scene::WorldPcgProfile profile;
    std::string diagnostic;
    if (!scene::LoadWorldPcgProfile(path, profile, diagnostic)) {
        return OpResult::Err("BAD_PROFILE", diagnostic);
    }
    if(args.Has("boundsMin")!=args.Has("boundsMax")) {
        return OpResult::Err("BAD_ARG","Provide both boundsMin and boundsMax");
    }
    if(args.GetBool("useProfileBounds")&&args.Has("boundsMin")) {
        return OpResult::Err("BAD_ARG","useProfileBounds cannot be combined with explicit bounds");
    }
    if(args.Has("profile")||!before) {
        after.profilePath=ExistingReference(path);
    }
    if(args.Has("enabled")) {
        after.enabled=args.GetBool("enabled");
    }
    if(args.Has("protectManual")) {
        after.protectManual=args.GetBool("protectManual");
    }
    if(args.GetBool("useProfileBounds")) {
        after.overrideBounds=false;
    }
    if(args.Has("boundsMin")) {
        after.overrideBounds=true;
        after.boundsMin=args.GetVec3("boundsMin");
        after.boundsMax=args.GetVec3("boundsMax");
    }
    if(after.overrideBounds) {
        profile.bounds={after.boundsMin,after.boundsMax};
    }
    if (args.Has("seed")) {
        const int seed = args.GetInt("seed", -1);
        if (seed < -1) {
            return OpResult::Err("BAD_ARG", "Seed must be -1 or a nonnegative Int");
        }
        after.overrideSeed = seed >= 0;
        after.seed = seed >= 0 ? seed : 1;
    }
    if (after.overrideSeed) {
        if (after.seed < 0) {
            return OpResult::Err("BAD_ARG", "Seed override must be nonnegative");
        }
        profile.seed = static_cast<uint64_t>(after.seed);
    }
    if(!scene::ValidateWorldPcgProfile(profile,diagnostic)) {
        return OpResult::Err("BAD_ARG",diagnostic);
    }
    if(before&&Same(*before,after)) {
        auto data=OpData::MakeObject();
        data.Set("node",node->instanceId);
        data.Set("volume",node->instanceId);
        data.Set("created",false);
        auto result=OpResult::Data(std::move(data));
        result.noChange=true;
        return result;
    }
    const auto id=node?node->instanceId:asset::AssetDatabase::GenerateGuid();
    return ApplyChecked<scene::WorldPcgVolumeComponent>(ctx,id,std::move(before),after,node==nullptr,"Configure World PCG Volume");
}

OpResult InspectWorldPcgVolume(OpContext& context, const OpArgs& args)
{
    auto* scene = context.ctx.activeScene;
    auto* node = scene ? scene->FindByGuid(args.GetString("volume")) : nullptr;
    const auto* volume = node ? node->GetComponent<scene::WorldPcgVolumeComponent>() : nullptr;
    if (!volume) {
        return OpResult::Err("NO_VOLUME", "Choose a PCG volume");
    }
    const auto path = world_pcg_authoring::ProfilePath(context.ctx, volume->profilePath, false);
    scene::WorldPcgProfile profile;
    std::string diagnostic;
    if (path.empty() || !scene::LoadWorldPcgProfile(path, profile, diagnostic)) {
        return OpResult::Err("BAD_PROFILE", diagnostic.empty() ? "The volume profile could not be loaded" : diagnostic);
    }
    if (volume->overrideBounds) {
        profile.bounds = {volume->boundsMin, volume->boundsMax};
    }
    if (!scene::ValidateWorldPcgProfile(profile, diagnostic)) {
        return OpResult::Err("BAD_PROFILE", diagnostic);
    }
    auto data = OpData::MakeObject();
    data.Set("volume", node->instanceId);
    data.Set("profile", volume->profilePath);
    data.Set("profileReference", volume->profilePath);
    data.Set("enabled", volume->enabled);
    world_pcg_authoring::DescribePcgBounds(data, profile);
    return OpResult::Data(std::move(data));
}

OpResult DetachWorldPcg(OpContext& context,const OpArgs& args)
{
    if(!context.undo.IsRecordingEnabled()) {
        return OpResult::Err("NOT_AVAILABLE","PCG detaching requires enabled Undo recording");
    }
    using namespace world_pcg_profile_draft;
    auto& ctx=context.ctx;
    if(!world_pcg_authoring::Editable(ctx)||!ctx.editScene) {
        return OpResult::Err("NOT_EDITABLE","PCG authoring requires the Edit Scene");
    }
    auto* node=ctx.editScene->FindByGuid(args.GetString("node"));
    if(!node) {
        return OpResult::Err("NOT_FOUND","Generated PCG node does not exist");
    }
    const auto* generated=node->GetComponent<scene::WorldPcgGeneratedComponent>();
    if(!generated) {
        auto result=OpResult::Ok();
        result.noChange=true;
        return result;
    }
    return ApplyChecked<scene::WorldPcgGeneratedComponent>(ctx,node->instanceId,*generated,std::nullopt,false,"Detach World PCG Output");
}
} // namespace fbzz::editor
