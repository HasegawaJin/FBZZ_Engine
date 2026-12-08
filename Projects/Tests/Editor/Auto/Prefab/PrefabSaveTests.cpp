/// @file    PrefabSaveTests.cpp
/// @brief   選択範囲を .prefab として切り出す処理。
/// @author  Hasegawa Jin
/// @date    2026-09-10
/// @note 切り出しは «どこまでを含めるか» と «アセット側の id を安定させるか» の 2 点で事故る。
/// @note 含める範囲を間違えると子だけのプレハブができ、id が毎回変わると既存インスタンスの
/// @note prefabSourceId が行き先を失って override の対応が切れる。
/// @note 保存内容と、GPU 無しでの生成・伝播・差し替えを検証する。
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>

#include <Editor/Prefab/PrefabSerializer.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Serialization/SceneSerializer.hpp>
#include <Engine/Scene/Serialization/SceneDocumentMigration.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Camera/CameraRigComponents.hpp>
#include <Engine/Scene/Components/Physics/ConstraintComponents.hpp>
#include <Engine/Scene/Components/Physics/ClothComponent.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Scene/Components/Animation/MotionWarpComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXBeamComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXLineComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Components/Water/WaterExclusionComponent.hpp>
#include <Engine/Scene/Water/WaterInteraction.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Core/Util/FileIO.hpp>

#include <toml++/toml.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace fbzz::tests {
namespace {

using editor::PrefabSerializer;

std::string ReadFile(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/// @note 書き出した .prefab の gameobjects 配列から、名前の一覧を取り出す。
std::vector<std::string> ObjectNames(const std::string& text)
{
    std::vector<std::string> names;
    const auto parsed = toml::parse(text);
    if (!parsed) {
        return names;
    }
    const toml::array* objects = parsed.table()["gameobjects"].as_array();
    if (!objects) {
        return names;
    }
    for (const auto& item : *objects) {
        if (const toml::table* object = item.as_table())
            names.push_back((*object)["name"].value_or(std::string{}));
    }
    return names;
}

bool ContainsName(const std::vector<std::string>& names, const std::string& name)
{
    return std::any_of(names.begin(), names.end(), [&](const std::string& candidate) {
        return candidate == name;
    });
}

} /// @note namespace

/// @note SaveSelection は SceneIO::Serialize でシーンを直列化する。その一時ファイルの
/// @note 置き場所が要るため EditorFixture に載せる (無いと空文字が返り、保存が失敗する)。
class PrefabSaveTest : public testkit::EditorFixture {
protected:
    void TearDown() override
    {
        asset::AssetDatabase::Shutdown();
        testkit::EditorFixture::TearDown();
    }

    std::filesystem::path PrefabPath(const std::string& name = "Test.prefab") const
    {
        return File(name);
    }
    std::string PrefabPathUtf8(const std::string& name = "Test.prefab") const
    {
        return PrefabPath(name).generic_string();
    }

    std::string SavedText(const std::string& name = "Test.prefab") const
    {
        return ReadFile(PrefabPath(name));
    }
};

/// @brief Refuses an empty selection.
TEST_F(PrefabSaveTest, RefusesAnEmptySelection)
{
    scene::Scene scene;

    EXPECT_FALSE(PrefabSerializer::SaveSelection(scene, {}, PrefabPathUtf8()));
    EXPECT_FALSE(std::filesystem::exists(PrefabPath()));
}

/// @brief Refuses a selection of unknown entities.
TEST_F(PrefabSaveTest, RefusesASelectionOfUnknownEntities)
{
    scene::Scene scene;
    const std::vector<scene::EntityID> bogus{ scene::EntityID::INVALID };

    EXPECT_FALSE(PrefabSerializer::SaveSelection(scene, bogus, PrefabPathUtf8()));
}

/// @brief Rejects external point bindings before replacing an existing prefab.
TEST_F(PrefabSaveTest, RejectsExternalPointBindingsBeforeReplacingAnExistingPrefab)
{
    scene::Scene scene;
    auto& owner = scene.CreateGameObject("Owner");
    auto& target = scene.CreateGameObject("External");
    target.AddComponent<scene::TargetPointComponent>();
    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
    const std::string original = SavedText();
    scene::ObjectReference reference;
    reference.guid = target.instanceId;

    auto& water = owner.AddComponent<scene::WaterComponent>();
    water.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    water.pointBindings.push_back({31, reference, 6.0f, 1.0f, 0.0f});
    EXPECT_FALSE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
    EXPECT_EQ(SavedText(), original);
    owner.RemoveComponent<scene::WaterComponent>();

    auto& spline = owner.AddComponent<scene::SplineComponent>();
    spline.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    spline.pointBindings.push_back({79, reference});
    EXPECT_FALSE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
    EXPECT_EQ(SavedText(), original);
    owner.RemoveComponent<scene::SplineComponent>();

    auto& cloth = owner.AddComponent<scene::ClothComponent>();
    scene::ClothAttachment attachment;
    attachment.bindingId = 43;
    attachment.targetReference = reference;
    cloth.attachments.push_back(attachment);
    EXPECT_FALSE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
    EXPECT_EQ(SavedText(), original);
}

/// @brief Rejects missing null and unsaved point targets without changing their GUID.
TEST_F(PrefabSaveTest, RejectsMissingNullAndUnsavedPointTargetsWithoutChangingTheirGuid)
{
    scene::Scene scene;
    auto& owner = scene.CreateGameObject("Owner");
    auto& target = scene.CreateGameObject("Point");
    target.SetParent(owner);
    target.AddComponent<scene::TargetPointComponent>();
    auto& spline = owner.AddComponent<scene::SplineComponent>();
    spline.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    scene::SplineControlPointBinding row;
    row.id = 5;
    row.target.guid = "missing-point-guid";
    row.target.id = target.GetID();
    row.target.sceneGeneration = scene.GetRenderSceneGeneration();
    spline.pointBindings.push_back(row);

    EXPECT_FALSE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
    EXPECT_FALSE(std::filesystem::exists(PrefabPath()));
    EXPECT_EQ(spline.pointBindings.front().target.guid, "missing-point-guid");
    spline.pointBindings.front().target.guid.clear();
    EXPECT_FALSE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
    EXPECT_FALSE(std::filesystem::exists(PrefabPath()));
    spline.pointBindings.front().target.guid = target.instanceId;
    target.SetRuntimeGenerated(true);
    EXPECT_FALSE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
    EXPECT_FALSE(std::filesystem::exists(PrefabPath()));
    EXPECT_EQ(spline.pointBindings.front().target.guid, target.instanceId);
}

/// @brief Saves shared point closure and remaps each prefab instance internally.
TEST_F(PrefabSaveTest, SavesSharedPointClosureAndRemapsEachPrefabInstanceInternally)
{
    scene::Scene source;
    auto& waterOwner = source.CreateGameObject("Water");
    auto& splineOwner = source.CreateGameObject("Spline");
    auto& point = source.CreateGameObject("Point");
    point.AddComponent<scene::TargetPointComponent>();
    scene::ObjectReference reference;
    reference.guid = point.instanceId;
    auto& water = waterOwner.AddComponent<scene::WaterComponent>();
    water.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    water.pointBindings.push_back({17, reference, 5.0f, 2.0f, 3.0f});
    auto& spline = splineOwner.AddComponent<scene::SplineComponent>();
    spline.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    spline.pointBindings.push_back({61, reference});
    ASSERT_TRUE(PrefabSerializer::SaveSelection(source,
        {waterOwner.GetID(), splineOwner.GetID(), point.GetID()}, PrefabPathUtf8()));

    scene::Scene destination;
    std::vector<scene::EntityID> firstRoots, secondRoots;
    ASSERT_TRUE(PrefabSerializer::Instantiate(destination, PrefabPathUtf8(), firstRoots));
    ASSERT_TRUE(PrefabSerializer::Instantiate(destination, PrefabPathUtf8(), secondRoots));
    ASSERT_EQ(firstRoots.size(), 3u);
    ASSERT_EQ(secondRoots.size(), 3u);
    const auto findRoot = [&destination](const auto& roots, const std::string& sourceGuid) -> scene::GameObject* {
        for (const auto id : roots) if (auto* object = destination.GetGameObject(id); object && object->prefabSourceId == sourceGuid) return object;
        return nullptr;
    };
    auto* firstPoint = findRoot(firstRoots, point.instanceId);
    auto* secondPoint = findRoot(secondRoots, point.instanceId);
    ASSERT_NE(firstPoint, nullptr);
    ASSERT_NE(secondPoint, nullptr);
    EXPECT_NE(firstPoint->instanceId, secondPoint->instanceId);
    EXPECT_NE(firstPoint->name, secondPoint->name);
    for (const auto* roots : {&firstRoots, &secondRoots}) {
        auto* instancePoint = findRoot(*roots, point.instanceId);
        auto* instanceWater = findRoot(*roots, waterOwner.instanceId);
        auto* instanceSpline = findRoot(*roots, splineOwner.instanceId);
        ASSERT_NE(instancePoint, nullptr);
        ASSERT_NE(instanceWater, nullptr);
        ASSERT_NE(instanceSpline, nullptr);
        auto* waterComponent = instanceWater->GetComponent<scene::WaterComponent>();
        auto* splineComponent = instanceSpline->GetComponent<scene::SplineComponent>();
        ASSERT_NE(waterComponent, nullptr);
        ASSERT_NE(splineComponent, nullptr);
        ASSERT_EQ(waterComponent->pointBindings.size(), 1u);
        ASSERT_EQ(splineComponent->pointBindings.size(), 1u);
        EXPECT_EQ(waterComponent->pointBindings.front().target.guid, instancePoint->instanceId);
        EXPECT_EQ(splineComponent->pointBindings.front().target.guid, instancePoint->instanceId);
        EXPECT_EQ(waterComponent->pointBindings.front().id, 17u);
        EXPECT_FLOAT_EQ(waterComponent->pointBindings.front().flowSpeed, 3.0f);
        EXPECT_EQ(splineComponent->pointBindings.front().id, 61u);
    }
}

/// @brief Water interaction settings survive prefab instantiation without runtime state.
TEST_F(PrefabSaveTest, WaterInteractionSettingsSurvivePrefabInstantiationWithoutRuntimeState)
{
    scene::Scene source;
    auto& sourceObject = source.CreateGameObject("Water");
    auto& sourceWater = sourceObject.AddComponent<scene::WaterComponent>();
    sourceWater.interactionSettings.enabled = false;
    sourceWater.interactionSettings.motionInterval = 0.75f;
    sourceWater.interactionSettings.sedimentScattering = {0.2f, 0.12f, 0.06f};
    sourceWater.interactionRuntime.sceneGeneration = 19;
    sourceWater.interactionRuntime.owner = sourceObject.GetID();
    sourceWater.interactionRuntime.pending.emplace_back();
    sourceWater.interactionRuntime.active.emplace_back();
    sourceWater.interactionRuntime.snapshot = std::make_shared<scene::WaterInteractionFrame>();
    auto& sourceExclusionObject = source.CreateGameObject("Water Exclusion");
    auto& sourceExclusion = sourceExclusionObject.AddComponent<scene::WaterExclusionComponent>();
    sourceExclusion.excludeAll = false;
    sourceExclusion.waters.emplace_back(sourceObject.GetID());

    ASSERT_TRUE(PrefabSerializer::SaveSelection(source, {sourceObject.GetID(), sourceExclusionObject.GetID()},
        PrefabPathUtf8("WaterInteraction.prefab")));

    scene::Scene destination;
    std::vector<scene::EntityID> roots;
    ASSERT_TRUE(PrefabSerializer::Instantiate(destination,
        PrefabPathUtf8("WaterInteraction.prefab"), roots));
    ASSERT_EQ(roots.size(), 2u);
    const auto findRoot = [&destination, &source](scene::EntityID sourceId) -> scene::GameObject* {
        const scene::GameObject* sourceObject = source.GetGameObject(sourceId);
        if (!sourceObject) {
            return nullptr;
        }
        for (scene::EntityID id : destination.GetEntities<scene::WaterComponent>()) {
            auto* object = destination.GetGameObject(id);
            if (object && object->prefabSourceId == sourceObject->instanceId) {
                return object;
            }
        }
        for (scene::EntityID id : destination.GetEntities<scene::WaterExclusionComponent>()) {
            auto* object = destination.GetGameObject(id);
            if (object && object->prefabSourceId == sourceObject->instanceId) {
                return object;
            }
        }
        return nullptr;
    };
    auto* instance = findRoot(sourceObject.GetID());
    auto* instanceExclusionObject = findRoot(sourceExclusionObject.GetID());
    ASSERT_NE(instance, nullptr);
    ASSERT_NE(instanceExclusionObject, nullptr);
    const auto* water = instance->GetComponent<scene::WaterComponent>();
    ASSERT_NE(water, nullptr);
    EXPECT_FALSE(water->interactionSettings.enabled);
    EXPECT_FLOAT_EQ(water->interactionSettings.motionInterval, 0.75f);
    EXPECT_FLOAT_EQ(water->interactionSettings.sedimentScattering.x, 0.2f);
    EXPECT_TRUE(water->interactionRuntime.pending.empty());
    EXPECT_TRUE(water->interactionRuntime.active.empty());
    EXPECT_EQ(water->interactionRuntime.snapshot, nullptr);
    EXPECT_EQ(water->interactionRuntime.sceneGeneration, 0u);
    const auto* exclusion = instanceExclusionObject->GetComponent<scene::WaterExclusionComponent>();
    ASSERT_NE(exclusion, nullptr);
    ASSERT_EQ(exclusion->waters.size(), 1u);
    EXPECT_EQ(exclusion->waters.front().guid, instance->instanceId);
    EXPECT_NE(exclusion->waters.front().guid, sourceObject.instanceId);
}

/// @brief Saves line and patrol point references in each prefab instance.
TEST_F(PrefabSaveTest, SavesLineAndPatrolPointReferencesInEachPrefabInstance)
{
    scene::Scene source;
    auto& lineOwner = source.CreateGameObject("Line");
    auto& patrolOwner = source.CreateGameObject("Patrol");
    auto& point = source.CreateGameObject("SharedMarker");
    point.AddComponent<scene::TargetPointComponent>();

    scene::ObjectReference pointReference;
    pointReference.guid = point.instanceId;
    auto& line = lineOwner.AddComponent<scene::VFXLineComponent>();
    line.toEntity.guid = point.instanceId;
    auto& patrol = patrolOwner.AddComponent<scene::NavMeshPatrolComponent>();
    patrol.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    patrol.waypointBindings.push_back({83, pointReference, 1.25f, 4.5f});

    ASSERT_TRUE(PrefabSerializer::SaveSelection(source,
        {lineOwner.GetID(), patrolOwner.GetID(), point.GetID()}, PrefabPathUtf8()));

    scene::Scene destination;
    std::vector<scene::EntityID> firstRoots, secondRoots;
    ASSERT_TRUE(PrefabSerializer::Instantiate(destination, PrefabPathUtf8(), firstRoots));
    ASSERT_TRUE(PrefabSerializer::Instantiate(destination, PrefabPathUtf8(), secondRoots));

    const auto findSource = [&destination](const std::vector<scene::EntityID>& roots,
                                           const std::string& sourceGuid) -> scene::GameObject* {
        for (const scene::EntityID id : roots) {
            scene::GameObject* object = destination.GetGameObject(id);
            if (object && object->prefabSourceId == sourceGuid) {
                return object;
            }
        }
        return nullptr;
    };
    for (const auto* roots : {&firstRoots, &secondRoots}) {
        auto* instanceLineOwner = findSource(*roots, lineOwner.instanceId);
        auto* instancePatrolOwner = findSource(*roots, patrolOwner.instanceId);
        auto* instancePoint = findSource(*roots, point.instanceId);
        ASSERT_NE(instanceLineOwner, nullptr);
        ASSERT_NE(instancePatrolOwner, nullptr);
        ASSERT_NE(instancePoint, nullptr);
        const auto* instanceLine = instanceLineOwner->GetComponent<scene::VFXLineComponent>();
        const auto* instancePatrol = instancePatrolOwner->GetComponent<scene::NavMeshPatrolComponent>();
        ASSERT_NE(instanceLine, nullptr);
        ASSERT_NE(instancePatrol, nullptr);
        ASSERT_EQ(instancePatrol->waypointBindings.size(), 1u);
        EXPECT_EQ(instanceLine->toEntity.guid, instancePoint->instanceId);
        EXPECT_EQ(instancePatrol->waypointBindings.front().target.guid, instancePoint->instanceId);
        EXPECT_EQ(instancePatrol->waypointBindings.front().id, 83u);
        EXPECT_FLOAT_EQ(instancePatrol->waypointBindings.front().waitTime, 1.25f);
        EXPECT_FLOAT_EQ(instancePatrol->waypointBindings.front().speed, 4.5f);
    }
    EXPECT_NE(findSource(firstRoots, point.instanceId)->instanceId,
              findSource(secondRoots, point.instanceId)->instanceId);
}

/// @brief Rejects external typed navigation and motion warp markers before replacing prefab.
TEST_F(PrefabSaveTest, RejectsExternalTypedNavigationAndMotionWarpMarkersBeforeReplacingPrefab)
{
    scene::Scene scene;
    auto& owner = scene.CreateGameObject("Owner");
    auto& external = scene.CreateGameObject("ExternalMarker");
    external.AddComponent<scene::TargetPointComponent>();
    scene::ObjectReference reference;
    reference.guid = external.instanceId;
    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
    const std::string original = SavedText();
    const auto expectRejected = [this, &scene, &owner, &original]() {
        EXPECT_FALSE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
        EXPECT_EQ(SavedText(), original);
    };

    auto& patrol = owner.AddComponent<scene::NavMeshPatrolComponent>();
    patrol.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    patrol.waypointBindings.push_back({12, reference, 0.0f, 0.0f});
    expectRejected();
    owner.RemoveComponent<scene::NavMeshPatrolComponent>();

    auto& link = owner.AddComponent<scene::NavMeshOffMeshLinkComponent>();
    link.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    link.startTarget = reference;
    link.endTarget = reference;
    expectRejected();
    owner.RemoveComponent<scene::NavMeshOffMeshLinkComponent>();

    auto& lod = owner.AddComponent<scene::LODGroupComponent>();
    lod.centerSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    lod.centerTarget = reference;
    expectRejected();
    owner.RemoveComponent<scene::LODGroupComponent>();

    auto& motionWarp = owner.AddComponent<scene::MotionWarpComponent>();
    motionWarp.targetReference = reference;
    expectRejected();
}

/// @brief Marker backed legacy and IK references require their target in the saved closure.
TEST_F(PrefabSaveTest, MarkerBackedLegacyAndIKReferencesRequireTheirTargetInTheSavedClosure)
{
    scene::Scene scene;
    auto& owner = scene.CreateGameObject("Owner");
    auto& externalMarker = scene.CreateGameObject("ExternalMarker");
    externalMarker.AddComponent<scene::TargetPointComponent>();
    auto& externalObject = scene.CreateGameObject("ExternalObject");
    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
    const std::string original = SavedText();
    const auto expectRejected = [this, &scene, &owner, &original]() {
        EXPECT_FALSE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
        EXPECT_EQ(SavedText(), original);
    };

    auto& cameraFollow = owner.AddComponent<scene::CameraFollowComponent>();
    cameraFollow.target.guid = externalMarker.instanceId;
    expectRejected();
    owner.RemoveComponent<scene::CameraFollowComponent>();

    auto& socket = owner.AddComponent<scene::SocketAttachmentComponent>();
    socket.target.guid = externalMarker.instanceId;
    expectRejected();
    owner.RemoveComponent<scene::SocketAttachmentComponent>();

    auto& constraint = owner.AddComponent<scene::TransformConstraintComponent>();
    constraint.target.guid = externalMarker.instanceId;
    expectRejected();
    owner.RemoveComponent<scene::TransformConstraintComponent>();

    auto& beam = owner.AddComponent<scene::VFXBeamComponent>();
    beam.fromEntity.guid = externalMarker.instanceId;
    expectRejected();
    owner.RemoveComponent<scene::VFXBeamComponent>();

    auto& line = owner.AddComponent<scene::VFXLineComponent>();
    line.toEntity.guid = externalMarker.instanceId;
    expectRejected();
    owner.RemoveComponent<scene::VFXLineComponent>();

    auto& agent = owner.AddComponent<scene::NavMeshAgentComponent>();
    agent.target.guid = externalMarker.instanceId;
    expectRejected();
    owner.RemoveComponent<scene::NavMeshAgentComponent>();

    auto& ik = owner.AddComponent<scene::IKSolverComponent>();
    scene::IKChain markerChain;
    markerChain.targetReference.guid = externalMarker.instanceId;
    ik.chains.push_back(markerChain);
    expectRejected();
    ik.chains.clear();

    owner.AddComponent<scene::CameraFollowComponent>().target.guid = externalObject.instanceId;
    owner.AddComponent<scene::SocketAttachmentComponent>().target.guid = externalObject.instanceId;
    owner.AddComponent<scene::TransformConstraintComponent>().target.guid = externalObject.instanceId;
    owner.AddComponent<scene::VFXBeamComponent>().fromEntity.guid = externalObject.instanceId;
    owner.AddComponent<scene::VFXLineComponent>().toEntity.guid = externalObject.instanceId;
    owner.AddComponent<scene::NavMeshAgentComponent>().target.guid = externalObject.instanceId;
    scene::IKChain ordinaryChain;
    ordinaryChain.targetReference.guid = externalObject.instanceId;
    ik.chains.push_back(ordinaryChain);
    EXPECT_TRUE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
}

/// @brief Keeps legacy cloth entity references and inactive inline rows saveable.
TEST_F(PrefabSaveTest, KeepsLegacyClothEntityReferencesAndInactiveInlineRowsSaveable)
{
    scene::Scene scene;
    auto& owner = scene.CreateGameObject("Owner");
    auto& external = scene.CreateGameObject("External");
    auto& cloth = owner.AddComponent<scene::ClothComponent>();
    scene::ClothAttachment attachment;
    attachment.target = external.GetID();
    cloth.attachments.push_back(attachment);
    auto& spline = owner.AddComponent<scene::SplineComponent>();
    scene::SplineControlPointBinding row;
    row.id = 1;
    row.target.guid = "inactive-missing-point";
    spline.pointBindings.push_back(row);

    EXPECT_TRUE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
    EXPECT_TRUE(std::filesystem::exists(PrefabPath()));
}

/// @brief Saves an explicit cloth target without requiring a marker.
TEST_F(PrefabSaveTest, SavesAnExplicitClothTargetWithoutRequiringAMarker)
{
    scene::Scene scene;
    auto& owner = scene.CreateGameObject("Cloth");
    auto& bone = scene.CreateGameObject("Bone");
    bone.SetParent(owner);
    auto& cloth = owner.AddComponent<scene::ClothComponent>();
    scene::ClothAttachment row;
    row.bindingId = 4;
    row.targetReference.guid = bone.instanceId;
    cloth.attachments.push_back(row);

    EXPECT_TRUE(PrefabSerializer::SaveSelection(scene, {owner.GetID()}, PrefabPathUtf8()));
    EXPECT_TRUE(std::filesystem::exists(PrefabPath()));
}

/// @brief Writes a file for a single object.
TEST_F(PrefabSaveTest, WritesAFileForASingleObject)
{
    scene::Scene scene;
    scene::GameObject& player = scene.CreateGameObject("Player");

    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, { player.GetID() }, PrefabPathUtf8()));

    ASSERT_TRUE(std::filesystem::exists(PrefabPath()));
    EXPECT_TRUE(ContainsName(ObjectNames(SavedText()), "Player"));
}

/// @brief Records the prefab format header.
TEST_F(PrefabSaveTest, RecordsThePrefabFormatHeader)
{
    scene::Scene scene;
    scene::GameObject& player = scene.CreateGameObject("Player");
    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, { player.GetID() }, PrefabPathUtf8()));

    const auto parsed = toml::parse(SavedText());
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed.table()["prefab"]["format_version"].value_or(0), 1);
    EXPECT_EQ(parsed.table()["prefab"]["root_count"].value_or(0), 1);
}

/// @brief Includes descendants of the selected root.
TEST_F(PrefabSaveTest, IncludesDescendantsOfTheSelectedRoot)
{
    // 親だけ選んでも、子はプレハブの一部として付いてこなければならない。
    scene::Scene scene;
    scene::GameObject& parent = scene.CreateGameObject("Parent");
    scene::GameObject& child  = scene.CreateGameObject("Child");
    child.SetParent(parent);

    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, { parent.GetID() }, PrefabPathUtf8()));

    const auto names = ObjectNames(SavedText());
    EXPECT_TRUE(ContainsName(names, "Parent"));
    EXPECT_TRUE(ContainsName(names, "Child"));
}

/// @brief Excludes objects outside the selection.
TEST_F(PrefabSaveTest, ExcludesObjectsOutsideTheSelection)
{
    scene::Scene scene;
    scene::GameObject& player = scene.CreateGameObject("Player");
    scene.CreateGameObject("Unrelated");

    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, { player.GetID() }, PrefabPathUtf8()));

    EXPECT_FALSE(ContainsName(ObjectNames(SavedText()), "Unrelated"));
}

/// @brief Counts only top level roots when a whole branch is selected.
TEST_F(PrefabSaveTest, CountsOnlyTopLevelRootsWhenAWholeBranchIsSelected)
{
    // 親と子を «両方» 選んでも、プレハブの根は親 1 つ。
    // 子まで根に数えると、開いたときに同じ枝が二重に生える。
    scene::Scene scene;
    scene::GameObject& parent = scene.CreateGameObject("Parent");
    scene::GameObject& child  = scene.CreateGameObject("Child");
    child.SetParent(parent);

    ASSERT_TRUE(PrefabSerializer::SaveSelection(
        scene, { parent.GetID(), child.GetID() }, PrefabPathUtf8()));

    const auto parsed = toml::parse(SavedText());
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed.table()["prefab"]["root_count"].value_or(0), 1);
}

/// @brief Counts several independent roots.
TEST_F(PrefabSaveTest, CountsSeveralIndependentRoots)
{
    scene::Scene scene;
    scene::GameObject& a = scene.CreateGameObject("A");
    scene::GameObject& b = scene.CreateGameObject("B");

    ASSERT_TRUE(PrefabSerializer::SaveSelection(
        scene, { a.GetID(), b.GetID() }, PrefabPathUtf8()));

    const auto parsed = toml::parse(SavedText());
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed.table()["prefab"]["root_count"].value_or(0), 2);
}

/// @brief Saving only a child makes that child the root.
TEST_F(PrefabSaveTest, SavingOnlyAChildMakesThatChildTheRoot)
{
    // 子だけを選んだら、その子が根のプレハブになる (親は含まれない)。
    scene::Scene scene;
    scene::GameObject& parent = scene.CreateGameObject("Parent");
    scene::GameObject& child  = scene.CreateGameObject("Child");
    child.SetParent(parent);

    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, { child.GetID() }, PrefabPathUtf8()));

    const auto names = ObjectNames(SavedText());
    EXPECT_TRUE(ContainsName(names, "Child"));
    EXPECT_FALSE(ContainsName(names, "Parent"));
}

/// @brief Keeps the asset ID of an already connected object.
TEST_F(PrefabSaveTest, KeepsTheAssetIdOfAnAlreadyConnectedObject)
{
    // Apply を繰り返してもアセット側の id が入れ替わらないこと。ここが動くと、
    // 他インスタンスの prefabSourceId が行き先を失い override の対応が切れる。
    scene::Scene scene;
    scene::GameObject& player = scene.CreateGameObject("Player");
    player.prefabSourceId = "stable-asset-id";

    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, { player.GetID() }, PrefabPathUtf8()));

    const auto parsed = toml::parse(SavedText());
    ASSERT_TRUE(parsed);
    const toml::array* objects = parsed.table()["gameobjects"].as_array();
    ASSERT_NE(objects, nullptr);
    ASSERT_FALSE(objects->empty());
    const toml::table* first = objects->front().as_table();
    ASSERT_NE(first, nullptr);
    EXPECT_EQ((*first)["instanceId"].value_or(std::string{}), "stable-asset-id");
}

/// @brief Does not reuse the same asset ID twice.
TEST_F(PrefabSaveTest, DoesNotReuseTheSameAssetIdTwice)
{
    // インスタンス内で子を複製すると prefabSourceId が重複する。
    // 両方に同じ id を振ると、アセット側で 1 つに潰れて片方が消える。
    scene::Scene scene;
    scene::GameObject& first  = scene.CreateGameObject("First");
    scene::GameObject& second = scene.CreateGameObject("Second");
    first.prefabSourceId  = "shared-id";
    second.prefabSourceId = "shared-id";

    ASSERT_TRUE(PrefabSerializer::SaveSelection(
        scene, { first.GetID(), second.GetID() }, PrefabPathUtf8()));

    const auto parsed = toml::parse(SavedText());
    ASSERT_TRUE(parsed);
    const toml::array* objects = parsed.table()["gameobjects"].as_array();
    ASSERT_NE(objects, nullptr);
    ASSERT_EQ(objects->size(), 2u);

    const std::string idA = (*objects->front().as_table())["instanceId"].value_or(std::string{});
    const std::string idB = (*objects->back().as_table())["instanceId"].value_or(std::string{});
    EXPECT_FALSE(idA.empty());
    EXPECT_FALSE(idB.empty());
    EXPECT_NE(idA, idB);
}

/// @brief Produces the same file for the same scene.
TEST_F(PrefabSaveTest, ProducesTheSameFileForTheSameScene)
{
    // 保存し直すたびに中身が揺れると、触っていないプレハブが git の差分に出る。
    scene::Scene scene;
    scene::GameObject& parent = scene.CreateGameObject("Parent");
    scene::GameObject& child  = scene.CreateGameObject("Child");
    child.SetParent(parent);

    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, { parent.GetID() },
                                                PrefabPathUtf8("A.prefab")));
    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, { parent.GetID() },
                                                PrefabPathUtf8("B.prefab")));

    EXPECT_EQ(SavedText("A.prefab"), SavedText("B.prefab"));
}

/// @brief Keeps the transform of the saved object.
TEST_F(PrefabSaveTest, KeepsTheTransformOfTheSavedObject)
{
    scene::Scene scene;
    scene::GameObject& player = scene.CreateGameObject("Player");
    player.transform.position = { 1.5f, -2.5f, 3.25f };

    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, { player.GetID() }, PrefabPathUtf8()));

    // 値そのものはシーンの直列化と同じ経路なので、ここでは «落ちていない» ことだけ見る。
    const std::string text = SavedText();
    EXPECT_NE(text.find("1.5"), std::string::npos) << text;
}

/// @brief Apply updates untouched values and keeps individual overrides.
TEST_F(PrefabSaveTest, ApplyUpdatesUntouchedValuesAndKeepsIndividualOverrides)
{
    scene::Scene scene;
    auto& source = scene.CreateGameObject("Lamp");
    auto& light = source.AddComponent<scene::LightComponent>();
    light.intensity = 1.0f;
    light.range = 10.0f;
    std::vector<scene::EntityID> connected;
    ASSERT_TRUE(PrefabSerializer::SaveSelectionAndConnect(scene, {source.GetID()}, PrefabPathUtf8(), connected));
    std::vector<scene::EntityID> roots;
    ASSERT_TRUE(PrefabSerializer::Instantiate(scene, PrefabPathUtf8(), roots));
    const std::string untouchedGuid = scene.GetGameObject(roots.front())->instanceId;
    ASSERT_TRUE(PrefabSerializer::Instantiate(scene, PrefabPathUtf8(), roots));
    const std::string adjustedGuid = scene.GetGameObject(roots.front())->instanceId;
    scene.GetGameObject(roots.front())->GetComponent<scene::LightComponent>()->intensity = 4.0f;
    source.GetComponent<scene::LightComponent>()->intensity = 2.0f;
    source.GetComponent<scene::LightComponent>()->range = 20.0f;

    EXPECT_EQ(PrefabSerializer::ApplyAndPropagate(scene, source.GetID(), ProjectRoot().generic_string()), 2);

    const auto* untouched = scene.FindByGuid(untouchedGuid)->GetComponent<scene::LightComponent>();
    const auto* adjusted = scene.FindByGuid(adjustedGuid)->GetComponent<scene::LightComponent>();
    EXPECT_FLOAT_EQ(untouched->intensity, 2.0f);
    EXPECT_FLOAT_EQ(adjusted->intensity, 4.0f);
    EXPECT_FLOAT_EQ(untouched->range, 20.0f);
    EXPECT_FLOAT_EQ(adjusted->range, 20.0f);
}

/// @brief Disk propagation uses the saved baseline after scene reload.
TEST_F(PrefabSaveTest, DiskPropagationUsesTheSavedBaselineAfterSceneReload)
{
    scene::Scene scene;
    auto& root = scene.CreateGameObject("Lamp");
    root.AddComponent<scene::LightComponent>().intensity = 1.0f;
    std::vector<scene::EntityID> connected;
    ASSERT_TRUE(PrefabSerializer::SaveSelectionAndConnect(scene, {root.GetID()}, PrefabPathUtf8(), connected));
    auto restored = scene::SceneSerializer::LoadDataFromText(scene::SceneSerializer::SaveToText(scene), "test.scene");
    ASSERT_NE(restored, nullptr);
    root.GetComponent<scene::LightComponent>()->intensity = 2.0f;
    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, {root.GetID()}, PrefabPathUtf8()));

    EXPECT_EQ(PrefabSerializer::PropagateToInstances(*restored, PrefabPathUtf8(), {}, ProjectRoot().generic_string()), 1);
    EXPECT_FLOAT_EQ(restored->GetRootGameObjects().front()->GetComponent<scene::LightComponent>()->intensity, 2.0f);
}

/// @brief Revert missing file leaves hierarchy and references unchanged.
TEST_F(PrefabSaveTest, RevertMissingFileLeavesHierarchyAndReferencesUnchanged)
{
    scene::Scene scene;
    auto& root = scene.CreateGameObject("Root");
    auto& child = scene.CreateGameObject("Child");
    child.SetParent(root);
    auto& follower = scene.CreateGameObject("Follower");
    follower.AddComponent<scene::SocketAttachmentComponent>().target.id = root.GetID();
    std::vector<scene::EntityID> connected;
    ASSERT_TRUE(PrefabSerializer::SaveSelectionAndConnect(scene, {root.GetID()}, PrefabPathUtf8(), connected));
    const auto rootId = root.GetID();
    const auto childId = child.GetID();
    const auto* rootPointer = &root;
    std::error_code error;
    ASSERT_TRUE(std::filesystem::remove(PrefabPath(), error));
    ASSERT_FALSE(error);
    std::vector<scene::EntityID> replaced;

    EXPECT_FALSE(PrefabSerializer::Revert(scene, rootId, replaced, ProjectRoot().generic_string()));

    EXPECT_EQ(scene.GetGameObject(rootId), rootPointer);
    EXPECT_NE(scene.GetGameObject(childId), nullptr);
    EXPECT_EQ(follower.GetComponent<scene::SocketAttachmentComponent>()->target.Resolve(scene), rootPointer);
    EXPECT_EQ(scene.GameObjectCount(), 3u);
    EXPECT_TRUE(replaced.empty());
}

/// @brief Revert rejects cyclic hierarchy before touching existing objects.
TEST_F(PrefabSaveTest, RevertRejectsCyclicHierarchyBeforeTouchingExistingObjects)
{
    scene::Scene scene;
    auto& root = scene.CreateGameObject("Existing");
    const auto id = root.GetID();
    root.prefabAssetPath = PrefabPathUtf8();
    ASSERT_TRUE(util::file_io::WriteText(PrefabPathUtf8(),
        "[[gameobjects]]\ninstanceId='a'\nparentInstanceId='b'\nparent='B'\nname='A'\n"
        "[[gameobjects]]\ninstanceId='b'\nparentInstanceId='a'\nparent='A'\nname='B'\n"));
    std::vector<scene::EntityID> replaced;

    EXPECT_FALSE(PrefabSerializer::Revert(scene, id, replaced, ProjectRoot().generic_string()));
    EXPECT_EQ(scene.GetGameObject(id), &root);
    EXPECT_EQ(scene.GameObjectCount(), 1u);
}

/// @brief Revert moves external reference to the replacement entity.
TEST_F(PrefabSaveTest, RevertMovesExternalReferenceToTheReplacementEntity)
{
    scene::Scene source;
    auto& assetRoot = source.CreateGameObject("Character");
    auto& assetChild = source.CreateGameObject("Socket");
    assetChild.SetParent(assetRoot);
    assetChild.transform.position = {2.0f, 0.0f, 0.0f};
    ASSERT_TRUE(PrefabSerializer::SaveSelection(source, {assetRoot.GetID()}, PrefabPathUtf8()));
    scene::Scene scene;
    auto& unrelated = scene.CreateGameObject("Unrelated");
    scene.CreateGameObject("Other");
    std::vector<scene::EntityID> roots;
    ASSERT_TRUE(PrefabSerializer::Instantiate(scene, PrefabPathUtf8(), roots));
    const auto oldId = roots.front();
    unrelated.transform.position = {20.0f, 0.0f, 0.0f};
    scene.GetGameObject(oldId)->SetParent(unrelated);
    scene.GetGameObject(oldId)->transform.position = {10.0f, 0.0f, 0.0f};
    const std::string oldGuid = scene.GetGameObject(oldId)->instanceId;
    auto& follower = scene.CreateGameObject("Follower");
    follower.AddComponent<scene::SocketAttachmentComponent>().target.id = oldId;
    unrelated.AddComponent<scene::SocketAttachmentComponent>().target.id = follower.GetID();
    std::vector<scene::EntityID> replaced;

    ASSERT_TRUE(PrefabSerializer::Revert(scene, oldId, replaced, ProjectRoot().generic_string()));

    EXPECT_FALSE(scene.IsValid(oldId));
    EXPECT_EQ(scene.FindByGuid(oldGuid), scene.GetGameObject(replaced.front()));
    EXPECT_EQ(follower.GetComponent<scene::SocketAttachmentComponent>()->target.Resolve(scene), scene.GetGameObject(replaced.front()));
    EXPECT_EQ(unrelated.GetComponent<scene::SocketAttachmentComponent>()->target.Resolve(scene), &follower);
    const auto* replacement = scene.GetGameObject(replaced.front());
    EXPECT_FLOAT_EQ(replacement->transform.worldPosition.x, 30.0f);
    ASSERT_EQ(replacement->GetChildCount(), 1);
    EXPECT_FLOAT_EQ(replacement->GetChild(0)->transform.worldPosition.x, 32.0f);
}

/// @brief Renaming a prefab keeps its GUID source connection.
TEST_F(PrefabSaveTest, RenamingAPrefabKeepsItsGuidSourceConnection)
{
    const auto oldPath = File("Assets/Lamp.prefab");
    const auto newPath = File("Assets/Renamed.prefab");
    asset::AssetDatabase::Init(File("Assets").generic_string());
    scene::Scene scene;
    auto& root = scene.CreateGameObject("Lamp");
    std::vector<scene::EntityID> connected;
    ASSERT_TRUE(PrefabSerializer::SaveSelectionAndConnect(scene, {root.GetID()}, oldPath.generic_string(), connected));
    EXPECT_TRUE(asset::AssetDatabase::IsGuidRef(root.prefabAssetPath));
    const std::string key = scene::PrefabAssetKey(root.prefabAssetPath);
    ASSERT_TRUE(util::file_io::Rename(oldPath, newPath));
    ASSERT_TRUE(util::file_io::Rename(oldPath.generic_string() + ".meta", newPath.generic_string() + ".meta"));
    asset::AssetDatabase::OnAssetMoved(oldPath.generic_string(), newPath.generic_string());
    std::vector<scene::EntityID> replaced;

    ASSERT_TRUE(PrefabSerializer::Revert(scene, root.GetID(), replaced, ProjectRoot().generic_string()));
    EXPECT_EQ(scene::PrefabAssetKey(scene.GetGameObject(replaced.front())->prefabAssetPath), key);
    EXPECT_EQ(PrefabSerializer::CountInstances(scene, newPath.generic_string()), 1);
}

/// @brief Applying a connected prefab saves internal references with asset IDs.
TEST_F(PrefabSaveTest, ApplyingAConnectedPrefabSavesInternalReferencesWithAssetIds)
{
    scene::Scene scene;
    auto& root = scene.CreateGameObject("Root");
    auto& child = scene.CreateGameObject("Child");
    child.SetParent(root);
    child.AddComponent<scene::SocketAttachmentComponent>().target.id = root.GetID();
    root.prefabSourceId = "root-asset-id";
    child.prefabSourceId = "child-asset-id";
    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, {root.GetID()}, PrefabPathUtf8()));

    const auto parsed = toml::parse(SavedText());
    ASSERT_TRUE(parsed);
    const auto* objects = parsed.table()["gameobjects"].as_array();
    ASSERT_NE(objects, nullptr);
    ASSERT_EQ(objects->size(), 2u);
    const auto* childTable = objects->back().as_table();
    ASSERT_NE(childTable, nullptr);
    EXPECT_EQ((*childTable)["SocketAttachmentComponent"]["target"].value_or(std::string{}), "root-asset-id");
}

/// @brief Automatic propagation keeps locally added children.
TEST_F(PrefabSaveTest, AutomaticPropagationKeepsLocallyAddedChildren)
{
    scene::Scene source;
    auto& sourceRoot = source.CreateGameObject("Root");
    sourceRoot.AddComponent<scene::LightComponent>().intensity = 1.0f;
    ASSERT_TRUE(PrefabSerializer::SaveSelection(source, {sourceRoot.GetID()}, PrefabPathUtf8()));
    scene::Scene scene;
    std::vector<scene::EntityID> roots;
    ASSERT_TRUE(PrefabSerializer::Instantiate(scene, PrefabPathUtf8(), roots));
    auto* root = scene.GetGameObject(roots.front());
    const auto rootId = root->GetID();
    auto& added = scene.CreateGameObject("LocalChild");
    added.SetParent(*root);
    const auto addedId = added.GetID();
    sourceRoot.GetComponent<scene::LightComponent>()->intensity = 2.0f;
    ASSERT_TRUE(PrefabSerializer::SaveSelection(source, {sourceRoot.GetID()}, PrefabPathUtf8()));

    EXPECT_EQ(PrefabSerializer::PropagateToInstances(scene, PrefabPathUtf8(), {}, ProjectRoot().generic_string()), 0);

    EXPECT_EQ(scene.GetGameObject(rootId), root);
    EXPECT_EQ(scene.GetGameObject(addedId)->GetParent(), root);
    EXPECT_FLOAT_EQ(root->GetComponent<scene::LightComponent>()->intensity, 1.0f);
    std::vector<scene::EntityID> explicitRevert;
    ASSERT_TRUE(PrefabSerializer::Revert(scene, rootId, explicitRevert, ProjectRoot().generic_string()));
    EXPECT_FALSE(scene.IsValid(addedId));
    EXPECT_EQ(scene.GetGameObject(explicitRevert.front())->GetChildCount(), 0);
}

/// @brief Automatic propagation keeps locally deleted children.
TEST_F(PrefabSaveTest, AutomaticPropagationKeepsLocallyDeletedChildren)
{
    scene::Scene source;
    auto& sourceRoot = source.CreateGameObject("Root");
    sourceRoot.AddComponent<scene::LightComponent>().intensity = 1.0f;
    source.CreateGameObject("Child").SetParent(sourceRoot);
    ASSERT_TRUE(PrefabSerializer::SaveSelection(source, {sourceRoot.GetID()}, PrefabPathUtf8()));
    scene::Scene scene;
    std::vector<scene::EntityID> roots;
    ASSERT_TRUE(PrefabSerializer::Instantiate(scene, PrefabPathUtf8(), roots));
    auto* root = scene.GetGameObject(roots.front());
    const auto rootId = root->GetID();
    ASSERT_EQ(root->GetChildCount(), 1);
    scene.DestroyGameObject(root->GetChild(0)->GetID());
    sourceRoot.GetComponent<scene::LightComponent>()->intensity = 2.0f;
    ASSERT_TRUE(PrefabSerializer::SaveSelection(source, {sourceRoot.GetID()}, PrefabPathUtf8()));

    EXPECT_EQ(PrefabSerializer::PropagateToInstances(scene, PrefabPathUtf8(), {}, ProjectRoot().generic_string()), 0);

    EXPECT_EQ(scene.GetGameObject(rootId), root);
    EXPECT_EQ(root->GetChildCount(), 0);
    EXPECT_EQ(scene.GameObjectCount(), 1u);
    EXPECT_FLOAT_EQ(root->GetComponent<scene::LightComponent>()->intensity, 1.0f);
}

/// @brief Automatic propagation keeps locally reparented children.
TEST_F(PrefabSaveTest, AutomaticPropagationKeepsLocallyReparentedChildren)
{
    scene::Scene source;
    auto& sourceRoot = source.CreateGameObject("Root");
    auto& branchA = source.CreateGameObject("BranchA");
    branchA.SetParent(sourceRoot);
    source.CreateGameObject("BranchB").SetParent(sourceRoot);
    source.CreateGameObject("Leaf").SetParent(branchA);
    ASSERT_TRUE(PrefabSerializer::SaveSelection(source, {sourceRoot.GetID()}, PrefabPathUtf8()));
    scene::Scene scene;
    std::vector<scene::EntityID> roots;
    ASSERT_TRUE(PrefabSerializer::Instantiate(scene, PrefabPathUtf8(), roots));
    auto* root = scene.GetGameObject(roots.front());
    auto* parentA = root->GetChild(0);
    auto* parentB = root->GetChild(1);
    auto* leaf = parentA->GetChild(0);
    ASSERT_NE(leaf, nullptr);
    leaf->SetParent(*parentB);
    const auto rootId = root->GetID();
    const auto leafId = leaf->GetID();

    EXPECT_EQ(PrefabSerializer::PropagateToInstances(scene, PrefabPathUtf8(), {}, ProjectRoot().generic_string()), 0);

    EXPECT_EQ(scene.GetGameObject(rootId), root);
    EXPECT_EQ(scene.GetGameObject(leafId), leaf);
    EXPECT_EQ(leaf->GetParent(), parentB);
    EXPECT_EQ(parentA->GetChildCount(), 0);
}

/// @brief 旧形式の名前親は、移行後に安定した元 ID を受け取り階層を保つ。
TEST_F(PrefabSaveTest, MigratedNameParentsReceiveStableSourceIdsAndKeepTheirHierarchy)
{
    toml::parse_result parsed = toml::parse(
        "[[gameobjects]]\nname='Root'\nparent=''\n"
        "[[gameobjects]]\nname='Child'\nparent='Root'\n");
    ASSERT_TRUE(static_cast<bool>(parsed));
    toml::table& legacy = parsed.table();
    ASSERT_TRUE(scene::MigrateSceneDocument(legacy, scene::SceneDocumentKind::Prefab));
    std::ostringstream migrated;
    migrated << legacy;
    ASSERT_TRUE(util::file_io::WriteText(PrefabPathUtf8(), migrated.str()));
    scene::Scene scene;
    std::vector<scene::EntityID> roots;

    ASSERT_TRUE(PrefabSerializer::Instantiate(scene, PrefabPathUtf8(), roots));

    ASSERT_EQ(roots.size(), 1u);
    auto* root = scene.GetGameObject(roots.front());
    ASSERT_EQ(root->GetChildCount(), 1);
    const std::string rootGuid = root->instanceId;
    const std::string childGuid = root->GetChild(0)->instanceId;
    EXPECT_FALSE(root->prefabSourceId.empty());
    EXPECT_FALSE(root->GetChild(0)->prefabSourceId.empty());
    ASSERT_TRUE(PrefabSerializer::Revert(scene, root->GetID(), roots, ProjectRoot().generic_string()));
    EXPECT_EQ(scene.GetGameObject(roots.front()), scene.FindByGuid(rootGuid));
    EXPECT_EQ(scene.FindByGuid(childGuid)->GetParent(), scene.GetGameObject(roots.front()));
}

/// @brief 旧形式のプレハブ文書を MigrateSceneDocument (Prefab) に通した結果。
static toml::table MigratePrefabText(const char* legacyText)
{
    toml::parse_result parsed = toml::parse(legacyText);
    EXPECT_TRUE(static_cast<bool>(parsed));
    toml::table document = std::move(parsed).table();
    EXPECT_TRUE(scene::MigrateSceneDocument(document, scene::SceneDocumentKind::Prefab));
    return document;
}

/// @brief 移行で ID が揃った後でも、名前の親が循環するプレハブは Revert に失敗しシーンを変えない。
TEST_F(PrefabSaveTest, MigratedNameParentCycleIsRejectedAndDoesNotChangeTheScene)
{
    toml::table document = MigratePrefabText(
        "[[gameobjects]]\nname='Root'\n"
        "[[gameobjects]]\nname='A'\nparent='B'\n"
        "[[gameobjects]]\nname='B'\nparent='A'\n");
    const auto* objects = document["gameobjects"].as_array();
    ASSERT_NE(objects, nullptr);
    // 失敗の理由が «ID なし» ではなく循環であることを保証する: 全員が ID と親の ID を持っている。
    for (size_t i = 1; i < objects->size(); ++i) {
        const auto& object = *(*objects)[i].as_table();
        EXPECT_FALSE(object["instanceId"].value_or(std::string{}).empty());
        EXPECT_FALSE(object["parentInstanceId"].value_or(std::string{}).empty());
    }
    std::ostringstream migrated;
    migrated << document;
    ASSERT_TRUE(util::file_io::WriteText(PrefabPathUtf8("Cycle.prefab"), migrated.str()));
    scene::Scene scene;
    auto& existing = scene.CreateGameObject("Existing");
    existing.prefabAssetPath = PrefabPathUtf8("Cycle.prefab");
    const auto id = existing.GetID();
    std::vector<scene::EntityID> roots;

    EXPECT_FALSE(PrefabSerializer::Revert(scene, id, roots, ProjectRoot().generic_string()));
    EXPECT_EQ(scene.GetGameObject(id), &existing);
    EXPECT_EQ(scene.GameObjectCount(), 1u);
}

/// @brief 名前が重複する親は移行でも決められず (parentInstanceId を作らない)、読み込みも拒否してシーンを変えない。
TEST_F(PrefabSaveTest, AmbiguousNameParentIsNotInventedByMigrationAndIsRejected)
{
    toml::table document = MigratePrefabText(
        "[[gameobjects]]\nname='Parent'\n"
        "[[gameobjects]]\nname='Parent'\n"
        "[[gameobjects]]\nname='Child'\nparent='Parent'\n");
    const auto* objects = document["gameobjects"].as_array();
    ASSERT_NE(objects, nullptr);
    ASSERT_EQ(objects->size(), 3u);
    const auto& child = *(*objects)[2].as_table();
    EXPECT_FALSE(child["instanceId"].value_or(std::string{}).empty());
    EXPECT_TRUE(child["parentInstanceId"].value_or(std::string{}).empty());
    std::ostringstream migrated;
    migrated << document;
    ASSERT_TRUE(util::file_io::WriteText(PrefabPathUtf8("Ambiguous.prefab"), migrated.str()));
    scene::Scene scene;
    auto& existing = scene.CreateGameObject("Existing");
    existing.prefabAssetPath = PrefabPathUtf8("Ambiguous.prefab");
    const auto id = existing.GetID();
    std::vector<scene::EntityID> roots;

    EXPECT_FALSE(PrefabSerializer::Revert(scene, id, roots, ProjectRoot().generic_string()));
    EXPECT_EQ(scene.GetGameObject(id), &existing);
    EXPECT_EQ(scene.GameObjectCount(), 1u);
}

/// @brief Renderer only prefab keeps its external shared skeleton.
TEST_F(PrefabSaveTest, RendererOnlyPrefabKeepsItsExternalSharedSkeleton)
{
    scene::Scene scene;
    scene.CreateGameObject("Unrelated");
    auto& skeleton = scene.CreateGameObject("SharedArmature");
    auto& mesh = scene.CreateGameObject("Mesh");
    mesh.AddComponent<scene::SkinnedMeshRenderer>().skeletonRootEntity = skeleton.GetID();
    ASSERT_TRUE(PrefabSerializer::SaveSelection(scene, {mesh.GetID()}, PrefabPathUtf8()));
    std::vector<scene::EntityID> roots;

    ASSERT_TRUE(PrefabSerializer::Instantiate(scene, PrefabPathUtf8(), roots));

    auto* renderer = scene.GetGameObject(roots.front())->GetComponent<scene::SkinnedMeshRenderer>();
    ASSERT_NE(renderer, nullptr);
    EXPECT_EQ(renderer->skeletonRootEntity, skeleton.GetID());
    ASSERT_TRUE(PrefabSerializer::Revert(scene, roots.front(), roots, ProjectRoot().generic_string()));
    EXPECT_EQ(scene.GetGameObject(roots.front())->GetComponent<scene::SkinnedMeshRenderer>()->skeletonRootEntity,
              skeleton.GetID());
}

/// @brief Multiple roots connect to the exact saved source IDs and refuse single root replacement.
TEST_F(PrefabSaveTest, MultipleRootsConnectToTheExactSavedSourceIdsAndRefuseSingleRootReplacement)
{
    scene::Scene scene;
    auto& first = scene.CreateGameObject("First");
    auto& second = scene.CreateGameObject("Second");
    first.prefabSourceId = "shared-source";
    second.prefabSourceId = "shared-source";
    const auto firstId = first.GetID();
    const auto secondId = second.GetID();
    std::vector<scene::EntityID> connected;
    ASSERT_TRUE(PrefabSerializer::SaveSelectionAndConnect(
        scene, {secondId, firstId}, PrefabPathUtf8(), connected));
    const auto parsed = toml::parse(SavedText());
    ASSERT_TRUE(parsed);
    const auto* objects = parsed.table()["gameobjects"].as_array();
    ASSERT_NE(objects, nullptr);
    ASSERT_EQ(objects->size(), 2u);
    EXPECT_EQ((*objects->front().as_table())["instanceId"].value_or(std::string{}), first.prefabSourceId);
    EXPECT_EQ((*objects->back().as_table())["instanceId"].value_or(std::string{}), second.prefabSourceId);
    EXPECT_NE(first.prefabSourceId, second.prefabSourceId);
    std::vector<scene::EntityID> roots;

    EXPECT_FALSE(PrefabSerializer::Revert(scene, firstId, roots, ProjectRoot().generic_string()));

    EXPECT_EQ(scene.GetGameObject(firstId), &first);
    EXPECT_EQ(scene.GetGameObject(secondId), &second);
    EXPECT_EQ(scene.GameObjectCount(), 2u);
    EXPECT_TRUE(roots.empty());
    const std::string saved = SavedText();
    EXPECT_FALSE(PrefabSerializer::Apply(scene, firstId, ProjectRoot().generic_string()));
    EXPECT_EQ(SavedText(), saved);
}

/// @brief Empty save and missing GUID apply fail without changing the instance.
TEST_F(PrefabSaveTest, EmptySaveAndMissingGuidApplyFailWithoutChangingTheInstance)
{
    scene::Scene scene;
    auto& root = scene.CreateGameObject("Root");
    root.prefabAssetPath = "guid:00000000-0000-4000-8000-000000000000";
    const auto id = root.GetID();
    const std::string reference = root.prefabAssetPath;

    EXPECT_FALSE(PrefabSerializer::SaveSelection(scene, {id}, ""));
    EXPECT_FALSE(PrefabSerializer::Apply(scene, id, ProjectRoot().generic_string()));

    EXPECT_EQ(scene.GetGameObject(id), &root);
    EXPECT_EQ(root.prefabAssetPath, reference);
    EXPECT_EQ(scene.GameObjectCount(), 1u);
}

} /// @note namespace fbzz::tests
