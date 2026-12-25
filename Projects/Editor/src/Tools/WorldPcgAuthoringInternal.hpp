/// @file    WorldPcgAuthoringInternal.hpp
/// @brief   World PCG オーサリングの翻訳単位間で共有する補助関数・計画・コマンドの宣言。src 配下で閉じる内部ヘッダー。
/// @author  Hasegawa Jin
/// @date    2026-12-09
#pragma once

#include "WorldAuthoring.hpp"
#include "TerrainBrush.hpp"
#include "TerrainPaintClearance.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Tools/WorldPcgAuthoringState.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/References/GuidRefCodec.hpp>
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Components/World/WorldPartitionComponent.hpp>
#include <Engine/Scene/Components/World/WorldPcgAuthoringComponent.hpp>
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Engine/Scene/World/WorldPartitionManifest.hpp>
#include <Engine/Scene/World/WorldPcg.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_set>
#include <unordered_map>
#include <type_traits>
#include <utility>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

/// @brief context が持つ World PCG の状態を返す。最初の呼び出しで作る。
/// @param[in,out] context 状態の持ち主の EditorContext。
/// @return context が持つ World PCG の状態。
WorldPcgAuthoringState& AuthoringState(EditorContext& context);

namespace world_pcg_profile_draft {

/// @brief プロファイルのファイルをバイナリのまま読む。
/// @param[in] path 読むファイルのパス。
/// @param[out] bytes 読んだバイト列。
/// @return 読めたら true。
bool ReadProfileBytes(const std::string& path,std::string& bytes);

/// @brief 生成ノードの同一性トークンを返す。無ければ作る。
/// @param[in,out] state World PCG の状態。
/// @param[in] generation シーン世代。
/// @param[in] id ノード ID。
/// @param[in] entity 現在のエンティティ。
/// @return ノード同一性トークン。
std::shared_ptr<NodeIdentity> NodeToken(WorldPcgAuthoringState& state,uint64_t generation,const std::string& id,scene::EntityID entity);

/// @brief 期限切れの弱参照を表から取り除く。表が前回の掃除の 2 倍 (最低 256) に育ったときだけ走らせる。
/// @param[in,out] entries 弱参照の表。
/// @param[in,out] nextPrune 次に掃除する件数の閾値。
template<typename Entries>
void PruneExpiredTokens(Entries& entries, std::size_t& nextPrune)
{
    if (entries.size() < nextPrune) {
        return;
    }
    std::erase_if(entries, [](const auto& item) { return item.second.expired(); });
    nextPrune = (std::max)(std::size_t{256}, entries.size() * 2);
}

/// @brief コンポーネントの寿命番号に対応する Undo 用トークンを返す。無ければ作る。
/// @param[in,out] state World PCG の状態。
/// @param[in] lifetime コンポーネントの寿命番号。
/// @return 寿命トークン。
template<typename T> std::shared_ptr<uint64_t> LifetimeToken(WorldPcgAuthoringState& state,uint64_t lifetime)
{
    auto& table=state.LifetimeTokens<T>();
    PruneExpiredTokens(table.tokens, table.nextPrune);
    if (lifetime) {
        if (auto token = table.tokens[lifetime].lock()) {
            return token;
        }
    }
    auto token=std::make_shared<uint64_t>(lifetime);
    if(lifetime) {
        table.tokens[lifetime]=token;
    }
    return token;
}

/// @brief 生成物の所有者に合わせてノードと寿命のトークンを同期する。
/// @param[in,out] state World PCG の状態。
/// @param[in] generation シーン世代。
/// @param[in,out] owner 生成物の所有者。
/// @param[in] token メタデータコンポーネントの寿命トークン。
/// @param[in] instanceToken インスタンスコンポーネントの寿命トークン。
void SyncGeneratedToken(WorldPcgAuthoringState& state,uint64_t generation,scene::GameObject& owner,const std::shared_ptr<uint64_t>& token,const std::shared_ptr<uint64_t>& instanceToken);

} // namespace world_pcg_profile_draft

namespace world_pcg_authoring {

/// @brief プロファイルの入力 (パスまたは GUID 参照) をプロジェクト Assets 内の .pcg の絶対パスへ解決する。
/// @param[in,out] context エディターの状態。
/// @param[in] input パスまたは GUID 参照。
/// @param[in] allowMissing ファイルが無くても許すか。
/// @return 解決したパス。解決できなければ空。
std::string ProfilePath(EditorContext& context,const std::string& input,bool allowMissing);

/// @brief ハッシュ値を 16 進文字列にする。
/// @param[in] hash ハッシュ値。
/// @return 16 進文字列。
std::string Hex(uint64_t hash);

/// @brief 文字列の安定ハッシュを 16 進文字列で返す。
/// @param[in] text ハッシュ対象。
/// @return 16 進のハッシュ文字列。
std::string HashText(std::string_view text);

/// @brief PCG の編集ができる状態か。
/// @param[in,out] context エディターの状態。
/// @return 編集できるなら true。
bool Editable(EditorContext& context);

/// @name ハッシュの畳み込み
/// @{
inline void AddHash(uint64_t& hash, uint64_t value)
{
    hash = (hash ^ value) * ::fbzz::util::FNV1A_64_PRIME;
}
inline void AddHash(uint64_t& hash,std::string_view value) {
    for(unsigned char c:value)AddHash(hash,c);AddHash(hash,0);
}
inline void AddFloat(uint64_t& hash, float value)
{
    AddHash(hash, std::bit_cast<uint32_t>(value));
}
inline void AddVector(uint64_t& hash, const math::Vector3& value)
{
    AddFloat(hash, value.x);
    AddFloat(hash, value.y);
    AddFloat(hash, value.z);
}
/// @}

/// @brief オブジェクトのワールド姿勢を親の連鎖から求める。
/// @param[in] object 対象のオブジェクト。
/// @param[out] out ワールド姿勢。
/// @return 有限で有効な姿勢が得られたら true。
bool ReadWorld(const scene::GameObject& object,scene::Transform& out);

/// @brief 2 つの生成メタデータが同じ内容か。
/// @param[in] a 比べる一方。
/// @param[in] b 比べる他方。
/// @return 同じなら true。
bool SameGenerated(const scene::WorldPcgGeneratedComponent& a,const scene::WorldPcgGeneratedComponent& b);

/// @brief 配置アセットの参照を読み込む。
/// @param[in] reference 配置アセットの参照。
/// @param[out] resolvedPath 解決したパスの出力先。不要なら nullptr。
/// @return 読み込んだ配置アセット。読めなければ nullptr。
asset::MeshInstancesAsset* PlacementAsset(const std::string& reference, std::string* resolvedPath = nullptr);

/// @brief エンコード済み参照から、パスヒントを除いたアセット同一性の部分を返す。
/// @param[in] encodedReference エンコード済みの参照。
/// @return アセット同一性を表す文字列。
std::string_view PcgAssetIdentity(std::string_view encodedReference);

/// @brief 所有オブジェクトと配置の現在内容から署名を求める。
/// @param[in,out] owner 所有オブジェクト。
/// @param[in] metadata 生成メタデータ。
/// @param[in] component 所有する InstancedMeshComponent。
/// @param[in] asset 配置アセット。
/// @param[in] world 所有オブジェクトのワールド姿勢。
/// @param[in] snapshot インスタンス集合の写し。
/// @param[in] placementRef 署名に使う配置アセットの参照。
/// @return 署名文字列。
std::string OwnerSignature(scene::GameObject& owner, const scene::WorldPcgGeneratedComponent& metadata,
    const scene::InstancedMeshComponent& component, const asset::MeshInstancesAsset& asset,
    const scene::Transform& world, const renderer::InstanceSetData& snapshot, std::string_view placementRef);

/// @brief 所有オブジェクトの現在内容から署名を求める。姿勢やスナップショットが取れなければ空を返す。
/// @param[in,out] owner 所有オブジェクト。
/// @param[in] metadata 生成メタデータ。
/// @param[in] component 所有する InstancedMeshComponent。
/// @param[in] asset 配置アセット。
/// @return 署名文字列。取れなければ空。
std::string OwnerSignature(scene::GameObject& owner, const scene::WorldPcgGeneratedComponent& metadata,
    const scene::InstancedMeshComponent& component, const asset::MeshInstancesAsset& asset);

/// @brief 点が範囲の XZ 内 (min 含む・max 含まず) にあるか。
bool InBounds(const scene::WorldCellBounds& bounds,const math::Vector3& point);

/// @brief 2 つの範囲が XZ で交差するか。
bool IntersectsXZ(const scene::WorldCellBounds& a, const scene::WorldCellBounds& b);

/// @brief 範囲が閉区間の問い合わせ範囲と XZ で重なるか。
bool OverlapsQueryXZ(const scene::WorldCellBounds& bounds, const scene::WorldCellBounds& closed);

/// @brief 回転が厳密な恒等回転か。
bool ExactIdentityRotation(const math::Quaternion& rotation);

/// @brief 姿勢が厳密な恒等姿勢か。
bool ExactIdentityPose(const scene::Transform& pose);

/// @brief 配置スナップショットの有効な行の XZ 範囲を返す。結果は state にキャッシュする。
/// @param[in,out] state World PCG の状態。
/// @param[in] snapshot インスタンス集合の写し。
/// @return 有効な行の XZ 範囲。行が無ければ空。
std::optional<scene::WorldCellBounds> PlacementBounds(WorldPcgAuthoringState& state,
    const std::shared_ptr<const renderer::InstanceSetData>& snapshot);

/// @brief bounds を other を含むところまで XZ で広げる。
void IncludeXZ(scene::WorldCellBounds& bounds, const scene::WorldCellBounds& other);

/// @brief 地形の問い合わせ範囲を XZ で返す。
std::optional<scene::WorldCellBounds> HeightfieldQueryBounds(const scene::TerrainComponent& terrain,
    const scene::Transform& world);

/// @brief スプライン水面の問い合わせ範囲を XZ で返す。
std::optional<scene::WorldCellBounds> SplineWaterQueryBounds(const scene::WaterComponent& water);

/// @brief 水平線水面の濡れ判定の高さ上限を返す。上限が無ければ無限大。
float HorizonWetHeightLimit(const scene::WaterComponent& water, const scene::Transform& world);

/// @brief 地形編集で再計算が必要な範囲を返す。全体が必要なら全ボリューム。
/// @param[in] profile 生成プロファイル。
/// @param[in] edits 地形編集の範囲。
/// @return 再計算が必要な範囲。無ければ空。
std::optional<scene::WorldCellBounds> TerrainRefreshBounds(const scene::WorldPcgProfile& profile,
    std::span<const scene::WorldCellBounds> edits);

using GroupKey=std::pair<scene::WorldCellId,std::string>;
struct Owned {
    scene::GameObject* owner=nullptr; ///< この配置を所有する GameObject。
    /// @note 同期の計画は、トランザクションの公開までシーンのコンポーネントを借りる。
    const scene::WorldPcgGeneratedComponent* metadata = nullptr;
    const scene::InstancedMeshComponent* component = nullptr; ///< 所有する InstancedMeshComponent。
    const asset::MeshInstancesAsset* asset = nullptr; ///< 所有する InstancedMeshComponent の配置アセット。
    std::shared_ptr<const renderer::InstanceSetData> snapshot; ///< 読み取り時点のインスタンス集合の写し。
    scene::Transform world; ///< 所有オブジェクトのワールド姿勢。
    std::string signature; ///< 現在の配置内容から求めた署名。生成時の署名との比較に使う。
    std::string path; ///< 配置アセットのパス。
    bool outside = false; ///< 配置が生成範囲の外にあるか。
    bool validPose = false; ///< 姿勢と配置データが署名の計算に使える状態か。
    bool matchesSignature = false; ///< 署名が生成時の記録と一致するか。一致しなければ手編集とみなす。

    void ReadSignature()
    {
        if (!validPose || !snapshot) {
            return;
        }
        const auto& placementRef = component->m_instanceSetRef.path;
        const auto encoded = fbzz::asset::EncodeGuidRef(placementRef);
        const auto identity = PcgAssetIdentity(encoded);
        const auto hash = [&](std::string_view reference) {
            return OwnerSignature(*owner, *metadata, *component, *asset, world, *snapshot, reference);
        };
        signature = hash(identity);
        matchesSignature = signature == metadata->signature;
        if (matchesSignature || metadata->signature.empty()) {
            return;
        }
        // 出力シグネチャには、シーン読み込みが復号する GUID のパスヒントを含む形式もある。
        if (identity != encoded) {
            matchesSignature = hash(encoded) == metadata->signature;
        }
        // パスだけのハッシュは、元のアセットの GUID を記録していない。
        if (!matchesSignature && fbzz::asset::AssetDatabase::IsGuidRef(placementRef)) {
            const auto runtimeRef = fbzz::asset::DecodeGuidRef(placementRef);
            const auto encodedRuntime = fbzz::asset::EncodeGuidRef(runtimeRef);
            if (PcgAssetIdentity(encodedRuntime) == PcgAssetIdentity(placementRef)) {
                matchesSignature = hash(runtimeRef) == metadata->signature;
            }
        }
    }

    /// @brief 再生成で上書きしてはいけない配置か。
    /// @return 手編集の印が付いている、または現在の署名が生成時の記録と一致しなければ true。
    [[nodiscard]] bool IsProtected() const
    {
        return metadata->manualOverride || !matchesSignature;
    }
};
struct PcgPlan {
    scene::GameObject* volume=nullptr; ///< 生成元の WorldPcg ボリューム。
    scene::WorldPcgProfile profile; ///< 生成に使うプロファイル。
    scene::WorldPcgResult generated; ///< 生成結果。
    std::string profilePath,profileText,expected; ///< profilePath はプロファイルのパス、profileText はその本文、expected は期待する本文。
    std::map<GroupKey,Owned> owned; ///< ワールドセルとグループ名ごとの、既に存在する生成物。
    OpData summary=OpData::MakeObject(); ///< Op 応答へ返す集計。
    bool terrainRefresh = false; ///< 地形の再計算が必要か。
};

/// @brief 保持する配置が予算とグループ単位の再生成条件を満たすか検証する。
/// @param[in] plan 検証する計画。
/// @return 問題が無ければ Ok。
OpResult ValidateRetainedPlacements(const PcgPlan& plan);

/// @brief プロファイルの範囲と格子の情報を Op 応答へ書き出す。
/// @param[out] data 書き出し先。
/// @param[in] profile 生成プロファイル。
void DescribePcgBounds(OpData& data, const scene::WorldPcgProfile& profile);

/// @brief ライブプレビューの予算超過エラーを返す。
OpResult LivePreviewBudgetExceeded();

/// @brief ライブプレビューの候補数が予算に収まるか。
bool FitsLiveCandidateBudget(const scene::WorldPcgProfile& profile);

/// @brief 生成の計画を作る。シーンを変更しない。
/// @param[in,out] context Op の文脈。
/// @param[in] args Op の引数。
/// @param[out] plan 作った計画。
/// @param[in] preview プレビュー用の計画か。
/// @param[in] terrainEdits 地形編集の範囲。
/// @return 計画を作れたら Ok。
OpResult PreparePcg(OpContext& context,const OpArgs& args,PcgPlan& plan,bool preview = false,
    std::span<const scene::WorldCellBounds> terrainEdits = {});

struct PcgChange {
    std::string ownerId,name,path,reference; ///< ownerId は所有者、name は名前、path は配置アセットのパス、reference はその参照。
    bool created=false,reuse=false; ///< created は新規作成か、reuse は既存の配置アセットを再利用するか。
    scene::EntityID entity; ///< 対象エンティティ。
    std::shared_ptr<world_pcg_profile_draft::NodeIdentity> identity; ///< ノードの同一性。Undo と Redo で同じノードを辿る。
    std::shared_ptr<uint64_t> metadataLifetime; ///< メタデータコンポーネントの寿命トークン。
    std::shared_ptr<uint64_t> instanceLifetime; ///< インスタンスコンポーネントの寿命トークン。
    std::optional<scene::InstancedMeshComponent> before; ///< 適用前のインスタンスコンポーネント。新規作成なら空。
    std::optional<scene::WorldPcgGeneratedComponent> beforeMetadata; ///< 適用前のメタデータ。新規作成なら空。
    scene::InstancedMeshComponent after; ///< 適用後のインスタンスコンポーネント。
    scene::WorldPcgGeneratedComponent afterMetadata; ///< 適用後のメタデータ。
    std::shared_ptr<asset::MeshInstancesAsset> beforeAsset,afterAsset; ///< 適用前後の配置アセット。
    std::shared_ptr<PersistedPlacement> persisted; ///< 保存済みの配置データ。
    std::string beforeSignature,afterSignature; ///< 適用前後の署名。
};

/// @brief 配置アセットのドラフトを AssetDirtyRegistry へ公開する。
/// @param[in] change 公開する変更。
/// @param[in] value 公開する配置アセット。
void PublishDraft(const PcgChange& change,const std::shared_ptr<asset::MeshInstancesAsset>& value);

/// @brief ディスク上の配置アセットが保存済み基準と一致するか。
/// @param[in] path 配置アセットのパス。
/// @param[in,out] persisted 保存済み基準。
/// @return 一致したら true。
bool MatchesPersistedPlacement(const std::string& path, PersistedPlacement& persisted);

/// @brief 配置アセットのパスを参照の突き合わせ用に正規化する。
std::string PlacementPathKey(std::string path);

using PlacementReferences = std::unordered_map<std::string, std::size_t>;

/// @brief シーン内の InstancedMeshComponent が参照する配置アセットの数をパスごとに数える。
/// @param[in,out] scene 数える対象のシーン。
/// @return パスごとの参照数。
PlacementReferences CountPlacementReferences(scene::Scene& scene);

class PcgCommand final:public ICommand {
public:
    PcgCommand(EditorContext& context,std::vector<PcgChange> changes):m_context(context),m_scene(context.activeScene),
        m_generation(m_scene->GetRenderSceneGeneration()),m_epoch(AssetDirtyRegistry::DiscardEpoch()),m_changes(std::move(changes)){}
    void Execute() override
    {
        std::string diagnostic;
        (void)TryExecute(diagnostic);
    }
    void Undo() override
    {
        std::string diagnostic;
        (void)TryUndo(diagnostic);
    }
    bool TryExecute(std::string& diagnostic) override { return Apply(true, diagnostic); }
    bool TryUndo(std::string& diagnostic) override { return Apply(false, diagnostic); }
    bool SupportsLegacyComposition() const override { return false; }
    std::string GetDescription() const override { return "Generate World PCG"; }
    bool ApplyValidated(bool after, std::string& diagnostic)
    {
        if (after == m_applied || !Editable(m_context) || m_context.activeScene != m_scene
            || m_scene->GetRenderSceneGeneration() != m_generation || AssetDirtyRegistry::DiscardEpoch() != m_epoch) {
            diagnostic = "PCG scene or draft lifetime changed";
            return false;
        }
        return Publish(after, diagnostic);
    }
    bool ValidateHistory(std::string& diagnostic) const override
    {
        FBZZ_PROFILE_SCOPE("WorldPcg::ValidateOutputHistory");
        if(!Editable(m_context)||m_context.activeScene!=m_scene||m_scene->GetRenderSceneGeneration()!=m_generation||AssetDirtyRegistry::DiscardEpoch()!=m_epoch) {
            diagnostic="PCG scene or draft lifetime changed";
            return false;
        }
        std::optional<PlacementReferences> references;
        for(const auto& change:m_changes){
            const asset::MeshInstancesAsset* current = nullptr;
            auto* owner=m_scene->GetGameObject(change.identity->entity);
            if (!m_applied && change.created) {
                if (m_scene->FindByGuid(change.ownerId)) {
                    diagnostic = "PCG owner ID has been claimed";
                    return false;
                }
            } else {
                const auto* component=owner?owner->GetComponent<scene::InstancedMeshComponent>():nullptr;
                const auto* metadata=owner?owner->GetComponent<scene::WorldPcgGeneratedComponent>():nullptr;
                const auto& expectedMetadata=m_applied?change.afterMetadata:*change.beforeMetadata;
                const auto& expectedComponent = m_applied ? change.after : *change.before;
                std::string path;
                const auto* ownerAsset = component ? PlacementAsset(component->m_instanceSetRef.path, &path) : nullptr;
                // 生成時と同じオブジェクトとアセットを確認してから、コンポーネントの寿命と保存値を比較する。
                constexpr char OWNER_EDITED[] = "PCG generated owner was edited; detach it before regeneration";
                if (!owner || owner->instanceId != change.ownerId || !component || !metadata || !ownerAsset) {
                    diagnostic = OWNER_EDITED;
                    return false;
                }
                const bool lifetimesChanged =
                    m_scene->GetComponentLifetime<scene::WorldPcgGeneratedComponent>(owner->GetID()) != *change.metadataLifetime
                    || m_scene->GetComponentLifetime<scene::InstancedMeshComponent>(owner->GetID()) != *change.instanceLifetime;
                if (lifetimesChanged) {
                    diagnostic = OWNER_EDITED;
                    return false;
                }
                const bool placementChanged = !SameGenerated(*metadata, expectedMetadata)
                    || component->m_vegetationBudget != expectedComponent.m_vegetationBudget
                    || component->m_lodBlend != expectedComponent.m_lodBlend
                    || component->m_shadowLod != expectedComponent.m_shadowLod;
                const auto& expectedSignature = m_applied ? change.afterSignature : change.beforeSignature;
                if (placementChanged || OwnerSignature(*owner, *metadata, *component, *ownerAsset) != expectedSignature) {
                    diagnostic = OWNER_EDITED;
                    return false;
                }
                if(change.created&&(owner->GetChildCount()!=0||owner->GetParent()!=nullptr)) {
                    diagnostic="PCG owner acquired manual hierarchy changes";
                    return false;
                }
                if (path == change.path) {
                    current = ownerAsset;
                }
            }
            if (!current) {
                current = PlacementAsset(change.path);
            }
            const auto& expected=m_applied?change.afterAsset:(change.reuse?change.beforeAsset:change.afterAsset);
            if(!current||!expected||(current->instances.Snapshot() != expected->instances.Snapshot()
                && !asset::MeshInstancesAssetsEqual(*current,*expected)) || current->terrainPaintRef != expected->terrainPaintRef
                ||!MatchesPersistedPlacement(change.path,*change.persisted)){
                diagnostic="PCG placement asset was replaced or edited";
                return false;}
            if (change.reuse) {
                if (!references) {
                    references = CountPlacementReferences(*m_scene);
                }
                const auto found = references->find(PlacementPathKey(change.path));
                if (found == references->end() || found->second != 1) {
                    diagnostic="PCG placement asset became shared or moved; history cannot overwrite another owner";
                    return false;}
            }
        }
        diagnostic.clear();
        return true;
    }
private:
    bool Apply(bool after,std::string& diagnostic)
    {
        if(after==m_applied||!ValidateHistory(diagnostic)) {
            return false;
        }
        return Publish(after, diagnostic);
    }
    bool Publish(bool after, std::string& diagnostic)
    {
        size_t creates=0;
        for(const auto& change:m_changes)if(after&&change.created)++creates;
        if(!m_scene->CanCreateGameObjects(creates)) {
            diagnostic="PCG scene object budget exceeded";
            return false;
        }
        for (const auto& change : m_changes) {
            if (after) {
                PublishDraft(change, change.afterAsset);
            } else if (change.reuse) {
                PublishDraft(change, change.beforeAsset);
            } else {
                AssetDirtyRegistry::MarkClean(change.path);
            }
        }
        for(auto& change:m_changes){
            auto* owner=m_scene->GetGameObject(change.identity->entity);
            if(!after&&change.created) {
                m_scene->DestroyGameObject(owner->GetID());
                change.identity->entity={};
                *change.metadataLifetime=0;
                *change.instanceLifetime=0;
                continue;
            }
            if(after&&!owner) {
                owner=&m_scene->CreateGameObject(change.name);
                owner->instanceId=change.ownerId;
                change.entity=owner->GetID();
                change.identity->entity=change.entity;
            }
            const auto& component=after?change.after:*change.before;
            if(auto* current=owner->GetComponent<scene::InstancedMeshComponent>()) {
                *current=component;
            } else {
                owner->AddComponent<scene::InstancedMeshComponent>(component);
            }
            const auto& metadata=after?change.afterMetadata:*change.beforeMetadata;
            if(auto* current=owner->GetComponent<scene::WorldPcgGeneratedComponent>()) {
                *current=metadata;
            } else {
                owner->AddComponent<scene::WorldPcgGeneratedComponent>(metadata);
            }
            if(after) {
                change.afterSignature=OwnerSignature(*owner,change.afterMetadata,change.after,*change.afterAsset);
                owner->GetComponent<scene::WorldPcgGeneratedComponent>()->signature=change.afterSignature;
                change.afterMetadata.signature=change.afterSignature;
            }
            world_pcg_profile_draft::SyncGeneratedToken(AuthoringState(m_context),m_generation,*owner,change.metadataLifetime,change.instanceLifetime);
        }
        m_applied=after;
        PruneSelection(m_context);
        m_context.sceneDirty=true;
        if(m_context.markSceneDirty) {
            m_context.markSceneDirty();
        }
        diagnostic.clear();
        return true;
    }
    EditorContext& m_context; ///< 操作対象のエディターコンテキスト。
    scene::Scene* m_scene; ///< 対象シーン。
    uint64_t m_generation, m_epoch; ///< m_generation は記録時のレンダーシーン世代、m_epoch は記録時のアセット破棄世代。いずれかが変わると Undo と Redo は実行しない。
    std::vector<PcgChange> m_changes; ///< 適用する変更の一覧。
    bool m_applied = false; ///< 適用済みか。
};

/// @brief 計画を検証して適用し、Undo コマンドを積む。
/// @param[in,out] context Op の文脈。
/// @param[in] args Op の引数。
/// @param[in] terrainEdits 地形編集の範囲。
/// @param[out] terrainHistory 地形履歴へ合成するコマンドの出力先。不要なら nullptr。
/// @return 適用結果。
OpResult BakePcg(OpContext& context, const OpArgs& args, std::span<const scene::WorldCellBounds> terrainEdits = {},
    std::unique_ptr<PcgCommand>* terrainHistory = nullptr);

} // namespace world_pcg_authoring
} // namespace fbzz::editor
