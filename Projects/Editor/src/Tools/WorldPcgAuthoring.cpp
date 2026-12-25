/// @file    WorldPcgAuthoring.cpp
/// @brief   読み取り専用の PCG 計画と、セルが所有する生成物の検証つき編集トランザクションの公開入口。所有者署名・パス解決などの共有補助も持つ。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#include "WorldPcgAuthoringInternal.hpp"

namespace fbzz::editor {
/// @brief context が持つ World PCG の状態を返す。最初の呼び出しで作る。
WorldPcgAuthoringState& AuthoringState(EditorContext& context)
{
    if (!context.worldPcgAuthoring) {
        context.worldPcgAuthoring = std::make_shared<WorldPcgAuthoringState>();
    }
    return *context.worldPcgAuthoring;
}

namespace world_pcg_authoring {

std::string Hex(uint64_t hash)
{
    std::ostringstream text;
    text << std::hex << hash;
    return text.str();
}

std::string HashText(std::string_view text)
{
    uint64_t hash = ::fbzz::util::FBZZ_STABLE_HASH_BASIS;
    for (unsigned char c : text) {
        AddHash(hash, c);
    }
    return Hex(hash);
}
bool Editable(EditorContext& context)
{
    return context.activeScene&&!context.managedBuildBusy&&(context.editScene==nullptr||context.editScene==context.activeScene)
        &&(!context.playMode||(context.playMode->IsInEditor()&&!context.playMode->HasPendingRestore()));
}
std::string ProfilePath(EditorContext& context,const std::string& input,bool allowMissing)
{
    if(input.empty()||context.projectRoot.empty()) {
        return {};
    }
    auto value=input.starts_with("guid:")?asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(input)):input;
    if(value.empty()) {
        return {};
    }
    auto path=util::path_util::FromUtf8(value);
    if(path.is_relative()) {
        path=util::path_util::FromUtf8(context.projectRoot)/path;
    }
    std::error_code error;
    path = std::filesystem::weakly_canonical(path, error);
    if (error || asset::ClassifyAssetExtension(util::path_util::ToUtf8(path.extension())) != asset::AssetKind::Pcg) {
        return {};
    }
    const auto root=std::filesystem::weakly_canonical(asset::ProjectAssetsDirPath(util::path_util::FromUtf8(context.projectRoot)),error);
    if(error) {
        return {};
    }
    const auto relative=path.lexically_relative(root);
    if(relative.empty()||relative=="."||relative.is_absolute()||*relative.begin()=="..") {
        return {};
    }
    if(!allowMissing&&!std::filesystem::is_regular_file(path,error)) {
        return {};
    }
    if(error) {
        return {};
    }
    return util::path_util::ToUtf8(path);
}

bool ReadWorld(const scene::GameObject& object,scene::Transform& out)
{
    if (!object.GetParent()) {
        out = object.transform;
        scene::UpdateWorldTransform(out, nullptr);
        return math::IsFinite(out.worldPosition) && math::IsFinite(out.worldScale)
            && std::isfinite(out.worldRotation.Length()) && out.worldRotation.Length() >= 0.000001f;
    }
    std::vector<const scene::GameObject*> chain;
    for(auto* node=&object;node;node=node->GetParent()){
        if(chain.size()>=4096||std::find(chain.begin(),chain.end(),node)!=chain.end()) {
            return false;
        }
        chain.push_back(node);
    }
    scene::Transform world;
    bool parent = false;
    for(auto iterator=chain.rbegin();iterator!=chain.rend();++iterator){auto next=(*iterator)->transform;
        scene::UpdateWorldTransform(next, parent ? &world : nullptr);
        if (!math::IsFinite(next.worldPosition) || !math::IsFinite(next.worldScale) || !std::isfinite(next.worldRotation.Length()) || next.worldRotation.Length() < 0.000001f) {
            return false;
        }
        world=next;
        parent=true;}
    out=world;
    return true;
}

bool SameGenerated(const scene::WorldPcgGeneratedComponent& a,const scene::WorldPcgGeneratedComponent& b)
{
    return a.volumeId == b.volumeId && a.ruleKey == b.ruleKey && a.cellX == b.cellX && a.cellZ == b.cellZ && a.signature == b.signature && a.manualOverride == b.manualOverride && a.includeHlod == b.includeHlod;
}

asset::MeshInstancesAsset* PlacementAsset(const std::string& reference, std::string* resolvedPath)
{
    return asset::LoadMeshInstancesReference(reference, resolvedPath);
}

std::string_view PcgAssetIdentity(std::string_view encodedReference)
{
    return asset::AssetDatabase::IsGuidRef(encodedReference)
        ? encodedReference.substr(0, encodedReference.find(asset::AssetDatabase::kRefHintSeparator))
        : encodedReference;
}

std::string OwnerSignature(scene::GameObject& owner, const scene::WorldPcgGeneratedComponent& metadata,
    const scene::InstancedMeshComponent& component, const asset::MeshInstancesAsset& asset,
    const scene::Transform& world, const renderer::InstanceSetData& snapshot, std::string_view placementRef)
{
    uint64_t hash=::fbzz::util::FBZZ_STABLE_HASH_BASIS;
    AddHash(hash,owner.instanceId);
    AddHash(hash,owner.name);
    AddHash(hash,owner.tag);
    AddHash(hash,static_cast<uint64_t>(owner.layer));
    AddHash(hash,owner.activeSelf()?1:0);
    AddHash(hash,owner.GetChildCount());
    AddHash(hash,owner.GetParent()?owner.GetParent()->instanceId:std::string{});
    AddVector(hash,world.worldPosition);
    AddVector(hash,world.worldScale);
    AddFloat(hash,world.worldRotation.x);
    AddFloat(hash,world.worldRotation.y);
    AddFloat(hash,world.worldRotation.z);
    AddFloat(hash,world.worldRotation.w);
    AddHash(hash,metadata.volumeId);
    AddHash(hash,metadata.ruleKey);
    AddHash(hash,static_cast<uint32_t>(metadata.cellX));
    AddHash(hash,static_cast<uint32_t>(metadata.cellZ));
    AddHash(hash,metadata.includeHlod?1:0);
    AddHash(hash, placementRef);
    AddHash(hash,component.m_enabled?1:0);
    AddHash(hash,component.m_castShadows?1:0);
    AddFloat(hash,component.m_maxDistance);
    AddHash(hash,asset.terrainPaintRef);
    size_t extraComponents=0;
    scene::ForEachRegisteredComponent([&]<typename T, typename Registration>() {
        (void)sizeof(Registration);if constexpr(!std::is_same_v<T,scene::InstancedMeshComponent>&&!std::is_same_v<T,scene::WorldPcgGeneratedComponent>)
            if(owner.GetComponent<T>()){++extraComponents;
} });
    AddHash(hash, extraComponents);
    for(const auto& part:asset.instances.Parts()) {
        AddHash(hash,part.meshPath);
        AddHash(hash,part.materialPath);
        AddHash(hash,part.lod);
        // 倍率の無い部品は混ぜず、記録済みの署名をそのまま有効にする。
        if (part.tint != math::Vector3::ONE) {
            AddVector(hash, part.tint);
        }
    }
    for(float height:asset.instances.LodHeights()) {
        AddFloat(hash,height);
    }
    for(const auto& p:snapshot.placements) {
        AddHash(hash,p.id);
        AddHash(hash,p.active?1:0);
        AddVector(hash,p.position);
        AddVector(hash,p.eulerRadians);
        AddVector(hash,p.scale);
    }
    return Hex(hash);
}

std::string OwnerSignature(scene::GameObject& owner, const scene::WorldPcgGeneratedComponent& metadata,
    const scene::InstancedMeshComponent& component, const asset::MeshInstancesAsset& asset)
{
    scene::Transform world;
    if (!ReadWorld(owner, world)) {
        return {};
    }
    const auto snapshot = component.Snapshot(asset.instances);
    if (!snapshot) {
        return {};
    }
    const auto reference = asset::EncodeGuidRef(component.m_instanceSetRef.path);
    return OwnerSignature(owner, metadata, component, asset, world, *snapshot, PcgAssetIdentity(reference));
}

} // namespace world_pcg_authoring

OpResult PreviewWorldPcg(OpContext& context,const OpArgs& args)
{
    world_pcg_authoring::PcgPlan plan;
    if (auto result = world_pcg_authoring::PreparePcg(context, args, plan, true); !result.ok) {
        return result;
    }
    return OpResult::Data(std::move(plan.summary));
}

bool SameWorldPcgProfile(EditorContext& context, const std::string& first, const std::string& second)
{
    const auto path = world_pcg_authoring::ProfilePath(context, first, true);
    const auto other = world_pcg_authoring::ProfilePath(context, second, true);
    if (path.empty() || other.empty()) {
        return false;
    }
    if (path == other) {
        return true;
    }
    std::error_code error;
    return std::filesystem::equivalent(util::path_util::FromUtf8(path), util::path_util::FromUtf8(other), error);
}
OpResult GenerateWorldPcg(OpContext& context, const OpArgs& args)
{
    return world_pcg_authoring::BakePcg(context, args);
}
} // namespace fbzz::editor
