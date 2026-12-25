/// @file    PrefabIdentityTests.cpp
/// @brief   プレファブの GUID・適用済み定義・プールの識別子が保存と移動を跨いで保たれることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-02
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/References/GuidRefCodec.hpp>
#include <Engine/Scene/Components/Animation/BoneComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Prefab/PrefabInstantiate.hpp>
#include <Engine/Scene/Prefab/PrefabPool.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Serialization/SceneSerializer.hpp>
#include <Core/Util/FileIO.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace fbzz::tests {

class PrefabIdentityTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
        std::filesystem::create_directories(m_temp.File("Assets"));
        m_path = m_temp.File("Assets/Original.prefab").generic_string();
        ASSERT_TRUE(util::file_io::WriteText(m_path, "version = 1\n"));
        asset::AssetDatabase::Init(m_temp.File("Assets").generic_string());
        m_reference = scene::CanonicalPrefabAssetRef(m_path);
        ASSERT_TRUE(asset::AssetDatabase::IsGuidRef(m_reference));
    }

    void TearDown() override
    {
        asset::AssetDatabase::Shutdown();
        EngineFixture::TearDown();
    }

    std::string MoveAsset()
    {
        const std::string destination = m_temp.File("Assets/Renamed.prefab").generic_string();
        std::filesystem::rename(m_path, destination);
        std::filesystem::rename(m_path + ".meta", destination + ".meta");
        asset::AssetDatabase::OnAssetMoved(m_path, destination);
        return destination;
    }

    testkit::TempDir m_temp{"prefab-identity"};
    std::string m_path;
    std::string m_reference;
};

/// @brief Scene round trip preserves GUID and opaque source snapshot.
TEST_F(PrefabIdentityTest, SceneRoundTripPreservesGuidAndOpaqueSourceSnapshot)
{
    scene::Scene source;
    auto& object = source.CreateGameObject("Instance");
    object.prefabAssetPath = m_reference;
    object.prefabSourceId = "source-root";
    object.prefabSourceSnapshot = "[[gameobjects]]\ninstanceId = 'source-root'\n"
                                  "prefabAssetPath = 'Assets/Original.prefab'\n";
    const std::string snapshot = object.prefabSourceSnapshot;
    const std::string instanceId = object.instanceId;
    const std::string text = scene::SceneSerializer::SaveToText(source);
    auto restored = scene::SceneSerializer::LoadDataFromText(text, m_temp.File("test.scene").generic_string());

    ASSERT_NE(restored, nullptr);
    const auto* loaded = restored->FindByGuid(instanceId);
    ASSERT_NE(loaded, nullptr);
    EXPECT_EQ(loaded->prefabAssetPath, m_reference);
    EXPECT_EQ(loaded->prefabSourceId, "source-root");
    EXPECT_EQ(loaded->prefabSourceSnapshot, snapshot);
}

/// @brief 同じプレハブを 2 回作っても、出どころの記録と骨・スキンの参照は、それぞれの生成で作った物どうしを指す。
TEST_F(PrefabIdentityTest, InstancesResolveReferencesAmongTheirOwnObjects)
{
    ASSERT_TRUE(util::file_io::WriteText(m_path,
        "version = 1\n"
        "[[gameobjects]]\nname = 'Rig'\ninstanceId = 'rig'\nparentInstanceId = ''\n"
        "[gameobjects.SkinnedMeshRenderer]\nskeletonRootGuid = 'bone'\n"
        "[[gameobjects]]\nname = 'Bone'\ninstanceId = 'bone'\nparent = 'Rig'\nparentInstanceId = 'rig'\n"
        "[gameobjects.BoneComponent]\nskinnedMeshOwnerGuid = 'rig'\n"
        "[[gameobjects]]\nname = 'Tip'\ninstanceId = 'tip'\nparent = 'Bone'\nparentInstanceId = 'bone'\n"));
    scene::Scene destination;
    destination.CreateGameObject("Rig");

    std::vector<scene::EntityID> instances;
    for (int copy = 0; copy < 2; ++copy) {
        SCOPED_TRACE(copy);
        std::vector<scene::EntityID> roots;
        ASSERT_TRUE(scene::InstantiatePrefabAsset(destination, m_path, roots));
        ASSERT_EQ(roots.size(), 1u);
        instances.push_back(roots.front());
    }

    for (const auto instance : instances) {
        auto* rig = destination.GetGameObject(instance);
        ASSERT_NE(rig, nullptr);
        ASSERT_EQ(rig->GetChildCount(), 1);
        auto* bone = rig->GetChild(0);
        ASSERT_EQ(bone->GetChildCount(), 1);
        EXPECT_EQ(rig->prefabSourceId, "rig");
        EXPECT_EQ(bone->prefabSourceId, "bone");
        EXPECT_EQ(bone->GetChild(0)->prefabSourceId, "tip");
        const auto* skin = rig->GetComponent<scene::SkinnedMeshRenderer>();
        const auto* boneComponent = bone->GetComponent<scene::BoneComponent>();
        ASSERT_NE(skin, nullptr);
        ASSERT_NE(boneComponent, nullptr);
        EXPECT_EQ(skin->skeletonRootEntity, bone->GetID());
        EXPECT_EQ(boneComponent->skinnedMeshEntity, rig->GetID());
    }
}

/// @brief 生成前からシーンにある骨組みや持ち主を GUID で指すプレハブは、その物へ結び付く。
TEST_F(PrefabIdentityTest, InstancesResolveReferencesToObjectsAlreadyInTheScene)
{
    ASSERT_TRUE(util::file_io::WriteText(m_path,
        "version = 1\n"
        "[[gameobjects]]\nname = 'Armor'\ninstanceId = 'armor'\nparentInstanceId = ''\n"
        "[gameobjects.SkinnedMeshRenderer]\nskeletonRootGuid = 'shared-bone'\n"
        "[[gameobjects]]\nname = 'Strap'\ninstanceId = 'strap'\nparent = 'Armor'\nparentInstanceId = 'armor'\n"
        "[gameobjects.BoneComponent]\nskinnedMeshOwnerGuid = 'shared-rig'\n"));
    scene::Scene destination;
    auto& sharedRig = destination.CreateGameObject("SharedRig");
    sharedRig.instanceId = "shared-rig";
    const auto sharedRigId = sharedRig.GetID();
    auto& sharedBone = destination.CreateGameObject("SharedBone");
    sharedBone.instanceId = "shared-bone";
    const auto sharedBoneId = sharedBone.GetID();

    std::vector<scene::EntityID> roots;
    ASSERT_TRUE(scene::InstantiatePrefabAsset(destination, m_path, roots));
    ASSERT_EQ(roots.size(), 1u);

    auto* armor = destination.GetGameObject(roots.front());
    ASSERT_NE(armor, nullptr);
    const auto* skin = armor->GetComponent<scene::SkinnedMeshRenderer>();
    ASSERT_NE(skin, nullptr);
    EXPECT_EQ(skin->skeletonRootEntity, sharedBoneId);
    ASSERT_EQ(armor->GetChildCount(), 1);
    const auto* strap = armor->GetChild(0)->GetComponent<scene::BoneComponent>();
    ASSERT_NE(strap, nullptr);
    EXPECT_EQ(strap->skinnedMeshEntity, sharedRigId);
}

/// @brief 追記する個体と同じ instanceId が前からシーンにあれば、その id への参照は前からある方へ解決する。
TEST_F(PrefabIdentityTest, AppendedIdsAlreadyInTheSceneResolveToTheExistingObject)
{
    scene::Scene destination;
    auto& existing = destination.CreateGameObject("Existing");
    existing.instanceId = "shared";
    const auto existingId = existing.GetID();
    const auto outsideId = [&] {
        auto& outside = destination.CreateGameObject("Outside");
        outside.instanceId = "outside";
        return outside.GetID();
    }();

    std::vector<scene::EntityID> roots;
    ASSERT_TRUE(scene::SceneSerializer::AppendObjects(destination,
        "[[gameobjects]]\nname = 'Duplicate'\ninstanceId = 'shared'\nparentInstanceId = ''\n"
        "[[gameobjects]]\nname = 'Child'\ninstanceId = 'child'\nparent = 'Duplicate'\nparentInstanceId = 'shared'\n"
        "[[gameobjects]]\nname = 'Guest'\ninstanceId = 'guest'\nparent = 'Outside'\nparentInstanceId = 'outside'\n"
        "[[gameobjects]]\nname = 'Lost'\ninstanceId = 'lost'\nparent = 'Nobody'\nparentInstanceId = 'nobody'\n",
        nullptr, roots));

    const auto parentOf = [&](const char* guid) {
        const auto* object = destination.FindByGuid(guid);
        const auto* parent = object ? object->GetParent() : nullptr;
        return parent ? parent->GetID() : scene::EntityID::INVALID;
    };
    EXPECT_EQ(parentOf("child"), existingId);
    EXPECT_EQ(parentOf("guest"), outsideId);
    EXPECT_EQ(parentOf("lost"), scene::EntityID::INVALID);
    ASSERT_NE(destination.Find("Duplicate"), nullptr);
    EXPECT_EQ(destination.Find("Duplicate")->GetChildCount(), 0);
}

/// @brief 連番は、シーンで使われていない最初の番号になる。プレハブの中の名前が、すでに連番の形でも同じ。
TEST_F(PrefabIdentityTest, InstanceNamesSkipNumbersUsedInTheScene)
{
    ASSERT_TRUE(util::file_io::WriteText(m_path,
        "version = 1\n"
        "[[gameobjects]]\nname = 'Wheel'\ninstanceId = 'front'\nparentInstanceId = ''\n"
        "[[gameobjects]]\nname = 'Wheel (1)'\ninstanceId = 'rear'\nparent = 'Wheel'\nparentInstanceId = 'front'\n"));
    scene::Scene destination;
    for (const char* name : {"Wheel (1)", "Wheel (2)", "Wheel (1) (1)", "Wheels", "(1)", ")"}) {
        destination.CreateGameObject(name);
    }

    const auto instantiate = [&] {
        std::vector<scene::EntityID> roots;
        EXPECT_TRUE(scene::InstantiatePrefabAsset(destination, m_path, roots));
        const auto* root = roots.size() == 1 ? destination.GetGameObject(roots.front()) : nullptr;
        const bool complete = root && root->GetChildCount() == 1;
        return complete ? root->name + " > " + root->GetChild(0)->name : std::string{};
    };
    EXPECT_EQ(instantiate(), "Wheel > Wheel (1) (2)");
    EXPECT_EQ(instantiate(), "Wheel (3) > Wheel (1) (3)");
}

/// @brief プレハブの中の guid: 参照は、生成した個体ではパスへ戻っている。
TEST_F(PrefabIdentityTest, InstancesUseAssetPathsInsteadOfGuidReferences)
{
    const auto prefab = m_temp.File("Assets/Holder.prefab").generic_string();
    ASSERT_TRUE(util::file_io::WriteText(prefab,
        "version = 1\n[[gameobjects]]\nname = 'Holder'\ninstanceId = 'holder'\nparentInstanceId = ''\n"
        "tag = '" + m_reference + "'\n"));
    scene::Scene destination;
    std::vector<scene::EntityID> roots;
    ASSERT_TRUE(scene::InstantiatePrefabAsset(destination, prefab, roots));
    ASSERT_EQ(roots.size(), 1u);
    const auto* holder = destination.GetGameObject(roots.front());
    ASSERT_NE(holder, nullptr);
    EXPECT_EQ(holder->tag, asset::DecodeGuidRef(m_reference));
    EXPECT_FALSE(asset::AssetDatabase::IsGuidRef(holder->tag));
}

/// @brief Append preserves prefab metadata and unrelated objects.
TEST_F(PrefabIdentityTest, AppendPreservesPrefabMetadataAndUnrelatedObjects)
{
    scene::Scene source;
    auto& object = source.CreateGameObject("Instance");
    object.prefabAssetPath = m_reference;
    object.prefabSourceSnapshot = "source = 'Assets/Original.prefab'\n";
    const std::string snapshot = object.prefabSourceSnapshot;
    const std::string text = scene::SceneSerializer::SaveToText(source);
    scene::Scene destination;
    auto& unrelated = destination.CreateGameObject("Unrelated");
    const auto unrelatedId = unrelated.GetID();
    std::vector<scene::EntityID> roots;

    ASSERT_TRUE(scene::SceneSerializer::AppendObjects(destination, text, nullptr, roots));
    ASSERT_EQ(roots.size(), 1u);
    const auto* loaded = destination.GetGameObject(roots.front());
    ASSERT_NE(loaded, nullptr);
    EXPECT_EQ(loaded->prefabAssetPath, m_reference);
    EXPECT_EQ(loaded->prefabSourceSnapshot, snapshot);
    EXPECT_EQ(destination.GetGameObject(unrelatedId), &unrelated);
}

/// @brief Legacy assets path is promoted to registered GUID.
TEST_F(PrefabIdentityTest, LegacyAssetsPathIsPromotedToRegisteredGuid)
{
    const auto canonical = scene::CanonicalPrefabAssetRef("Assets/Original.prefab");
    EXPECT_EQ(scene::PrefabAssetKey(canonical), scene::PrefabAssetKey(m_reference));

    scene::Scene source;
    source.CreateGameObject("Legacy").prefabAssetPath = "Assets/Original.prefab";
    const auto text = scene::SceneSerializer::SaveToText(source);
    auto restored = scene::SceneSerializer::LoadDataFromText(text, m_temp.File("test.scene").generic_string());
    ASSERT_NE(restored, nullptr);
    const auto* object = restored->Find("Legacy");
    ASSERT_NE(object, nullptr);
    EXPECT_TRUE(asset::AssetDatabase::IsGuidRef(object->prefabAssetPath));
    EXPECT_EQ(scene::PrefabAssetKey(object->prefabAssetPath), scene::PrefabAssetKey(m_reference));
}

/// @brief Old GUID hint still resolves after move and scene reload.
TEST_F(PrefabIdentityTest, OldGuidHintStillResolvesAfterMoveAndSceneReload)
{
    scene::Scene source;
    source.CreateGameObject("Instance").prefabAssetPath = m_reference;
    const auto text = scene::SceneSerializer::SaveToText(source);
    const auto movedPath = MoveAsset();
    const auto updatedReference = scene::CanonicalPrefabAssetRef(movedPath);
    EXPECT_EQ(scene::PrefabAssetKey(m_reference), scene::PrefabAssetKey(updatedReference));
    EXPECT_EQ(scene::ResolvePrefabAssetPath(m_reference), movedPath);

    auto restored = scene::SceneSerializer::LoadDataFromText(text, m_temp.File("test.scene").generic_string());
    ASSERT_NE(restored, nullptr);
    const auto* object = restored->Find("Instance");
    ASSERT_NE(object, nullptr);
    EXPECT_EQ(scene::ResolvePrefabAssetPath(object->prefabAssetPath), movedPath);
}

/// @brief Missing GUID keeps identity and never uses existing hint.
TEST_F(PrefabIdentityTest, MissingGuidKeepsIdentityAndNeverUsesExistingHint)
{
    const std::string missing = "guid:ffffffffffffffffffffffffffffffff|Assets/Original.prefab";
    EXPECT_TRUE(scene::ResolvePrefabAssetPath(missing).empty());
    scene::Scene source;
    source.CreateGameObject("Missing").prefabAssetPath = missing;
    const auto text = scene::SceneSerializer::SaveToText(source);
    auto restored = scene::SceneSerializer::LoadDataFromText(text, m_temp.File("test.scene").generic_string());
    ASSERT_NE(restored, nullptr);
    const auto* object = restored->Find("Missing");
    ASSERT_NE(object, nullptr);
    EXPECT_EQ(object->prefabAssetPath, missing);
    EXPECT_TRUE(scene::ResolvePrefabAssetPath(object->prefabAssetPath).empty());
}

/// @brief Pool reuses same bucket across GUID hint changes.
TEST_F(PrefabIdentityTest, PoolReusesSameBucketAcrossGuidHintChanges)
{
    scene::Scene source;
    auto& object = source.CreateGameObject("Pooled");
    object.prefabAssetPath = m_reference;
    auto& child = source.CreateGameObject("Child");
    child.SetParent(&object);
    child.transform.position = { 1.0f, 0.0f, 0.0f };
    ASSERT_TRUE(scene::PrefabPool::Despawn(source, object));
    const auto updatedReference = scene::CanonicalPrefabAssetRef(MoveAsset());

    EXPECT_EQ(scene::PrefabPool::AvailableCount(source, updatedReference), 1u);
    auto* spawned = scene::PrefabPool::Spawn(source, updatedReference,
                                             { 5.0f, 0.0f, 0.0f }, math::Quaternion::Identity());
    ASSERT_EQ(spawned, &object);
    EXPECT_VEC3_NEAR(spawned->transform.worldPosition, (math::Vector3{ 5.0f, 0.0f, 0.0f }), 1e-5f);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{ 6.0f, 0.0f, 0.0f }), 1e-5f);
    EXPECT_EQ(scene::PrefabPool::AvailableCount(source, m_reference), 0u);
}


/// @brief Destroyed scene address and entity ID cannot revive an old pool entry.
TEST_F(PrefabIdentityTest, DestroyedSceneAddressAndEntityIdCannotReviveAnOldPoolEntry)
{
    std::optional<scene::Scene> storage(std::in_place);
    const auto* address = &*storage;
    auto& old = storage->CreateGameObject("Pooled");
    const auto oldId = old.GetID();
    old.prefabAssetPath = m_reference;
    ASSERT_TRUE(scene::PrefabPool::Despawn(*storage, old));
    ASSERT_EQ(scene::PrefabPool::AvailableCount(*storage, m_reference), 1u);
    storage.reset();
    storage.emplace();
    ASSERT_EQ(&*storage, address);
    auto& unrelated = storage->CreateGameObject("Unrelated");
    ASSERT_EQ(unrelated.GetID(), oldId);
    unrelated.SetActive(false);
    EXPECT_EQ(scene::PrefabPool::AvailableCount(*storage, m_reference), 0u);
    EXPECT_EQ(scene::PrefabPool::Spawn(*storage, m_reference, {}, math::Quaternion::Identity()), nullptr);
    EXPECT_FALSE(unrelated.activeSelf());
    EXPECT_EQ(unrelated.name, "Unrelated");
}

/// @brief Clear and move do not carry pool entries into another scene lifetime.
TEST_F(PrefabIdentityTest, ClearAndMoveDoNotCarryPoolEntriesIntoAnotherSceneLifetime)
{
    scene::Scene source, destination;
    auto& pooled = source.CreateGameObject("Pooled");
    pooled.prefabAssetPath = m_reference;
    ASSERT_TRUE(scene::PrefabPool::Despawn(source, pooled));
    destination = std::move(source);
    EXPECT_EQ(scene::PrefabPool::AvailableCount(destination, m_reference), 0u);
    EXPECT_EQ(scene::PrefabPool::AvailableCount(source, m_reference), 0u);
    auto* moved = destination.Find("Pooled");
    ASSERT_NE(moved, nullptr);
    ASSERT_TRUE(scene::PrefabPool::Despawn(destination, *moved));
    destination.Clear();
    EXPECT_EQ(scene::PrefabPool::AvailableCount(destination, m_reference), 0u);
}

/// @brief Rejects returning an object owned by another scene.
TEST_F(PrefabIdentityTest, RejectsReturningAnObjectOwnedByAnotherScene)
{
    scene::Scene source, other;
    auto& pooled = source.CreateGameObject("Pooled");
    pooled.prefabAssetPath = m_reference;
    EXPECT_FALSE(scene::PrefabPool::Despawn(other, pooled));
    EXPECT_TRUE(pooled.activeSelf());
    EXPECT_EQ(scene::PrefabPool::AvailableCount(source, m_reference), 0u);
    EXPECT_EQ(scene::PrefabPool::AvailableCount(other, m_reference), 0u);
}

} /// @note namespace fbzz::tests
