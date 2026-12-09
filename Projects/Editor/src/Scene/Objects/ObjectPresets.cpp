/// @file    ObjectPresets.cpp
/// @brief   Create プリセットの実体。Hierarchy・メインメニュー・Operator・AI が同じ表を使う。
/// @author  Hasegawa Jin
/// @date    2026-08-14
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Audio/AudioListenerComponent.hpp>
#include <Engine/Scene/Components/Audio/AudioSourceComponent.hpp>
#include <Engine/Scene/Components/Audio/AudioSpatialComponents.hpp>
#include <Engine/Scene/Components/AI/BehaviorTreeComponent.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Components/Camera/CameraRigComponents.hpp>
#include <Engine/Scene/Components/Physics/CharacterControllerComponent.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/ConstraintComponents.hpp>
#include <Engine/Scene/Components/Rendering/DecalComponent.hpp>
#include <Engine/Scene/Components/Environment/EnvironmentLightComponent.hpp>
#include <Engine/Scene/Components/Physics/JointComponent.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightProbeVolumeComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/VFX/MeshTrailComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshModifierComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSensorComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/Rendering/PostProcessVolumeComponent.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Components/Animation/SequencePlayerComponent.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Environment/SunMoonRenderer.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainGridComponent.hpp>
#include <Engine/Scene/Components/VFX/TrailComponent.hpp>
#include <Engine/Scene/Components/UI/UIButton.hpp>
#include <Engine/Scene/Components/UI/UICanvas.hpp>
#include <Engine/Scene/Components/UI/UICanvasGroup.hpp>
#include <Engine/Scene/Components/UI/UIControls.hpp>
#include <Engine/Scene/Components/UI/UIImage.hpp>
#include <Engine/Scene/Components/UI/UILayoutGroup.hpp>
#include <Engine/Scene/Components/UI/UIText.hpp>
#include <Engine/Scene/Components/VFX/VFXAudioEnvelope.hpp>
#include <Engine/Scene/Components/VFX/VFXBeamComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXElement.hpp>
#include <Engine/Scene/Components/VFX/VFXScreenEffect.hpp>
#include <Engine/Scene/Components/Physics/VolumeComponent.hpp>
#include <Engine/Scene/Components/Environment/VolumetricCloudComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Components/Environment/WeatherComponent.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Editor/Scene/Objects/ObjectPresets.hpp>

#include <Editor/EditorContext.hpp>
#include <Editor/Inspector/Authoring/ColliderFit.hpp>
#include <Editor/Inspector/Authoring/TerrainWaterDefaults.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Geometry/PrimitiveMesh.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/Components/VFX/VFXLineComponent.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/VFX/VFXLineGeometry.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Physics/Dynamics/RigidBody.hpp>

#include <iterator>
#include <memory>
#include <utility>

namespace fbzz::editor {

namespace {

/// @name プリミティブ

enum class PrimitiveKind { Cube, Sphere, Plane, Quad, Cylinder, Cone, Torus, Capsule };

renderer::Mesh* PrimitiveMeshFor(PrimitiveKind kind, renderer::ResourceManager* resources)
{
    if (resources == nullptr) {
        return nullptr;
    }
    switch (kind) {
    case PrimitiveKind::Cube:
        return renderer::PrimitiveMesh::Cube(*resources);
    case PrimitiveKind::Sphere:
        return renderer::PrimitiveMesh::Sphere(*resources);
    case PrimitiveKind::Plane:
        return renderer::PrimitiveMesh::Plane(*resources);
    case PrimitiveKind::Quad:
        return renderer::PrimitiveMesh::Quad(*resources);
    case PrimitiveKind::Cylinder:
        return renderer::PrimitiveMesh::Cylinder(*resources);
    case PrimitiveKind::Cone:
        return renderer::PrimitiveMesh::Cone(*resources);
    case PrimitiveKind::Torus:
        return renderer::PrimitiveMesh::Torus(*resources);
    case PrimitiveKind::Capsule:
        return renderer::PrimitiveMesh::Capsule(*resources);
    }
    return nullptr;
}

const char* PrimitiveMeshPath(PrimitiveKind kind)
{
    switch (kind) {
    case PrimitiveKind::Cube:
        return "primitive:cube";
    case PrimitiveKind::Sphere:
        return "primitive:sphere";
    case PrimitiveKind::Plane:
        return "primitive:plane";
    case PrimitiveKind::Quad:
        return "primitive:quad";
    case PrimitiveKind::Cylinder:
        return "primitive:cylinder";
    case PrimitiveKind::Cone:
        return "primitive:cone";
    case PrimitiveKind::Torus:
        return "primitive:torus";
    case PrimitiveKind::Capsule:
        return "primitive:capsule";
    }
    return "";
}

/// @brief 付いているメッシュの bounds から寸法を決めたコライダーを付ける。
/// @note 固定寸法だとプリミティブの実寸 (Capsule 等) とずれる。
void AttachFittedCollider(scene::GameObject& go, PrimitiveKind kind)
{
    switch (kind) {
    case PrimitiveKind::Sphere:
        go.AddComponent<scene::SphereColliderComponent>(colliderfit::MakeFittedSphereCollider(go));
        break;
    case PrimitiveKind::Capsule:
        go.AddComponent<scene::CapsuleColliderComponent>(colliderfit::MakeFittedCapsuleCollider(go));
        break;
    case PrimitiveKind::Cylinder:
        go.AddComponent<scene::CylinderColliderComponent>(colliderfit::MakeFittedCylinderCollider(go));
        break;
    default:
        go.AddComponent<scene::BoxColliderComponent>(colliderfit::MakeFittedBoxCollider(go));
        break;
    }
}

/// @brief MeshRenderer + Lit マテリアル (+ 任意でフィットしたコライダー) を持つ GameObject。
scene::GameObject* NewPrimitive(EditorContext& ctx, const char* name, PrimitiveKind kind,
                                bool withCollider = true)
{
    auto* created = ctx.activeScene->TryCreateGameObject(name);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;

    scene::MeshRenderer mr;
    mr.meshPath = PrimitiveMeshPath(kind);
    mr.mesh     = PrimitiveMeshFor(kind, ctx.resources);
    mr.meshPathDirty = mr.mesh == nullptr;
    go.AddComponent<scene::MeshRenderer>(mr);

    scene::MaterialComponent mc;
    mc.SetMaterialPath("Assets/Materials/Surface/Lit.mat");
    go.AddComponent<scene::MaterialComponent>(std::move(mc));

    if (withCollider) {
        AttachFittedCollider(go, kind);
    }
    return &go;
}

/// @brief 質量 1 の剛体。
/// @note 既定構築の RigidBodyComponent は rigidBody が null で、物理にも保存にも乗らない (PhysicsSystem と SceneSerializer は null を飛ばす)。Add Component と同じ中身にする。
scene::RigidBodyComponent MakePresetRigidBody()
{
    scene::RigidBodyComponent body;
    body.rigidBody = std::make_unique<physics::RigidBody>();
    body.rigidBody->SetMass(1.0f);
    return body;
}

/// @brief 子を作って parentId の下へ入れる。
/// @return 容量不足なら nullptr。
scene::GameObject* NewPresetChild(EditorContext& ctx, scene::EntityID parentId, const char* name)
{
    auto* created = ctx.activeScene->TryCreateGameObject(name);
    if (!created) {
        return nullptr;
    }
    auto& child = *created;
    if (auto* parent = ctx.activeScene->GetGameObject(parentId)) {
        child.SetParent(parent);
    }
    return &child;
}

/// @name 生成関数

scene::GameObject* MakeEmpty(EditorContext& ctx)
{
    return ctx.activeScene->TryCreateGameObject("GameObject");
}

scene::GameObject* MakeTargetPoint(EditorContext& ctx)
{
    auto* point = ctx.activeScene->TryCreateGameObject("Target Point");
    if (point) {
        point->AddComponent<scene::TargetPointComponent>();
    }
    return point;
}

scene::GameObject* MakeCube(EditorContext& ctx)
{
    return NewPrimitive(ctx, "Cube", PrimitiveKind::Cube);
}
scene::GameObject* MakeSphere(EditorContext& ctx)
{
    return NewPrimitive(ctx, "Sphere", PrimitiveKind::Sphere);
}
scene::GameObject* MakePlane(EditorContext& ctx)
{
    return NewPrimitive(ctx, "Plane", PrimitiveKind::Plane);
}
scene::GameObject* MakeCylinder(EditorContext& ctx)
{
    return NewPrimitive(ctx, "Cylinder", PrimitiveKind::Cylinder);
}
scene::GameObject* MakeCone(EditorContext& ctx)
{
    return NewPrimitive(ctx, "Cone", PrimitiveKind::Cone);
}
scene::GameObject* MakeTorus(EditorContext& ctx)
{
    return NewPrimitive(ctx, "Torus", PrimitiveKind::Torus);
}
scene::GameObject* MakeCapsule(EditorContext& ctx)
{
    return NewPrimitive(ctx, "Capsule", PrimitiveKind::Capsule);
}

scene::GameObject* MakeQuad(EditorContext& ctx)
{
    // withCollider=
    auto* created = NewPrimitive(ctx, "Quad", PrimitiveKind::Quad, false);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    AttachFittedCollider(go, PrimitiveKind::Quad);
    return &go;
}

scene::GameObject* MakeLight(EditorContext& ctx, const char* name, scene::LightComponent::Type type)
{
    using Type = scene::LightComponent::Type;
    auto* created = ctx.activeScene->TryCreateGameObject(name);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::LightComponent light;
    light.type = type;
    switch (type) {
    case Type::Point:
        light.intensity = 4.0f;
        light.range     = 8.0f;
        break;
    case Type::Spot:
        light.intensity = 5.0f;
        light.range     = 12.0f;
        break;
    case Type::Area:
        // Area の intensity は輝度で、Point の感覚の数値ではほぼ見えない (LightComponent.hpp)。
        light.intensity  = 150.0f;
        light.range      = 12.0f;
        light.areaWidth  = 2.0f;
        light.areaHeight = 1.0f;
        break;
    case Type::Sphere:
        light.intensity    = 4.0f;
        light.range        = 8.0f;
        light.sourceRadius = 0.25f;
        break;
    case Type::Tube:
        light.intensity    = 4.0f;
        light.range        = 8.0f;
        light.sourceRadius = 0.05f;
        light.sourceLength = 1.0f;
        break;
    case Type::Directional:
        break;
    }
    go.AddComponent<scene::LightComponent>(light);
    return &go;
}

scene::GameObject* MakeDirectionalLight(EditorContext& ctx)
{
    return MakeLight(ctx, "Directional Light", scene::LightComponent::Type::Directional);
}
scene::GameObject* MakePointLight(EditorContext& ctx)
{
    return MakeLight(ctx, "Point Light", scene::LightComponent::Type::Point);
}
scene::GameObject* MakeSpotLight(EditorContext& ctx)
{
    return MakeLight(ctx, "Spot Light", scene::LightComponent::Type::Spot);
}
scene::GameObject* MakeAreaLight(EditorContext& ctx)
{
    return MakeLight(ctx, "Area Light", scene::LightComponent::Type::Area);
}
scene::GameObject* MakeSphereLight(EditorContext& ctx)
{
    return MakeLight(ctx, "Sphere Light", scene::LightComponent::Type::Sphere);
}
scene::GameObject* MakeTubeLight(EditorContext& ctx)
{
    return MakeLight(ctx, "Tube Light", scene::LightComponent::Type::Tube);
}

/// @brief Camera (AudioListener 付き) のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note AudioListener も付ける。Listener が無いシーンでは 3D 音の減衰が黙って効かない。
scene::GameObject* MakeCamera(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Camera");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.transform.position = { 0.0f, 2.0f, -5.0f };
    go.AddComponent<scene::CameraComponent>();
    go.AddComponent<scene::AudioListenerComponent>();
    return &go;
}

/// @brief Virtual Camera のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note VirtualCamera は同じ GameObject の CameraComponent を main に切り替える (GameplayComponentSystems)。
scene::GameObject* MakeVirtualCamera(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Virtual Camera");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::CameraComponent>();
    go.AddComponent<scene::VirtualCameraComponent>();
    return &go;
}

scene::GameObject* MakeFollowCamera(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Follow Camera");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::CameraComponent>();
    go.AddComponent<scene::VirtualCameraComponent>();
    go.AddComponent<scene::CameraFollowComponent>();
    return &go;
}

/// @name Rendering

scene::GameObject* MakeSprite(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Sprite");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::SpriteRendererComponent>();
    return &go;
}

/// @brief Line Renderer のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note points が空だと何も描かれず、置いた直後に壊れて見えるので 2 点入れる。
scene::GameObject* MakeLineRenderer(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Line");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::LineRendererComponent line;
    line.points = { math::Vector3{ 0.0f, 0.0f, 0.0f }, math::Vector3{ 0.0f, 0.0f, 3.0f } };
    go.AddComponent<scene::LineRendererComponent>(std::move(line));
    return &go;
}

scene::GameObject* MakeBillboard(EditorContext& ctx)
{
    // withCollider=
    auto* created = NewPrimitive(ctx, "Billboard", PrimitiveKind::Quad, false);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::BillboardComponent>();
    return &go;
}

scene::GameObject* MakeProjector(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Projector");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::ProjectorComponent>();
    return &go;
}

scene::GameObject* MakeLODGroup(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("LOD Group");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::LODGroupComponent>();
    return &go;
}

scene::GameObject* MakeSortingGroup(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Sorting Group");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::SortingGroupComponent>();
    return &go;
}

/// @name Environment

scene::GameObject* MakeSky(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Sky");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::SkyRenderer>();
    return &go;
}

scene::GameObject* MakeSunMoon(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Sun & Moon");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::SunMoonRenderer>();
    return &go;
}

scene::GameObject* MakeEnvironmentLight(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Environment Light");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::EnvironmentLightComponent>();
    return &go;
}

scene::GameObject* MakeVolumetricCloud(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Volumetric Cloud");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::VolumetricCloudComponent>();
    return &go;
}

/// @brief Post Process Volume のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note 未割り当てのボリュームは何も適用しないので、同梱の既定プロファイルを最初から挿す。 パスが無いプロジェクトでは解決に失敗し、Inspector が警告を出す。
scene::GameObject* MakePostProcessVolume(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Post Process Volume");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    auto& ppv = go.AddComponent<scene::PostProcessVolumeComponent>();
    ppv.profile.ref.path = "Assets/PostProcess/DefaultPostProcess.fzdata";
    return &go;
}

scene::GameObject* MakeReflectionProbe(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Reflection Probe");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::ReflectionProbeComponent>();
    return &go;
}

scene::GameObject* MakeLightProbeVolume(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Light Probe Volume");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::LightProbeVolumeComponent>();
    return &go;
}

/// @brief 環境流を有効にする。**GameObject は作らない。**
/// @return 常に nullptr。生成コマンド (ObjectCreation.cpp) はこれを «シーン設定だけを変えた» と読み、 Undo で SceneEnvironment を元の値へ戻す。
/// @note 環境流はシーン設定 (SceneEnvironment) で、置き場所を持たない。GameObject にすると «どれが環境風か» が並び順で決まる沈黙のバグが戻る (flow-field.md §6)。
scene::GameObject* MakeAmbientWind(EditorContext& ctx)
{
    if (ctx.activeScene == nullptr) {
        return nullptr;
    }
    scene::SceneEnvironment& environment = ctx.activeScene->Environment();
    environment.enabled = true;
    // 置いた瞬間に何も起きないと «壊れている» と映るので、そよ風ぶんの速さを入れる。
    if (environment.speed <= 0.0f) {
        environment.speed = 5.0f;
    }
    if (ctx.markSceneDirty) {
        ctx.markSceneDirty();
    }
    return nullptr;
}

/// @brief 天候ルート + 子の雨エミッター。
/// @note 雨量の正本は WeatherComponent.rainIntensity で、子のエミッターは WeatherSystem が毎フレーム駆動する。 既定の rainIntensity 0 では置いても何も起きないので、降っている状態で置く。
scene::GameObject* MakeWeather(EditorContext& ctx)
{
    if (!ctx.activeScene->CanCreateGameObjects(2)) {
        FBZZ_LOG_WARN("Object preset: insufficient entity capacity");
        return nullptr;
    }
    auto* created = ctx.activeScene->TryCreateGameObject("Weather");
    if (!created) {
        return nullptr;
    }
    auto& weatherGo = *created;
    scene::WeatherComponent weather;
    weather.rainIntensity = 0.5f;
    weatherGo.AddComponent<scene::WeatherComponent>(weather);
    const scene::EntityID weatherId = weatherGo.GetID();

    auto* child = NewPresetChild(ctx, weatherId, "Rain");
    if (!child) {
        ctx.activeScene->DestroyGameObject(weatherId);
        return nullptr;
    }
    auto& rainGo = *child;

    scene::ParticleEmitter rain;
    auto& s = rain.settings;
    s.shape          = scene::ParticleEmitterShape::Box;
    s.boxExtents     = { 20.0f, 0.5f, 20.0f };
    s.emitPosition   = { 0.0f, 12.0f, 0.0f };
    s.emitVelocity   = { 0.0f, -14.0f, 0.0f };
    s.velocitySpread = 0.6f;
    s.SetGravityAcceleration({ 0.0f, -9.0f, 0.0f });
    s.lifetime       = 1.6f;
    s.lifetimeRandom = 0.2f;
    s.emitRate       = 0.0f;
    s.maxParticles   = 8000;
    s.sizeStart      = 0.05f;
    s.sizeEnd        = 0.05f;
    // RainDrop.hlsl は StretchedBillboard でないと縦棒を描けない。
    s.renderMode             = scene::ParticleRenderMode::StretchedBillboard;
    s.stretchedLengthScale   = 0.6f;
    s.stretchedVelocityScale = 0.06f;
    // Local だと親を動かした瞬間に降っている粒ごと平行移動する。
    s.simulationSpace = scene::ParticleSimulationSpace::World;
    s.colorStart   = { 1.0f, 1.0f, 1.0f, 1.0f };
    s.colorEnd     = { 1.0f, 1.0f, 1.0f, 1.0f };
    s.materialPath = "Assets/Materials/Particles/Rain_Alpha.mat";
    s.loop         = true;
    rainGo.AddComponent<scene::ParticleEmitter>(std::move(rain));

    return ctx.activeScene->GetGameObject(weatherId);
}

/// @brief 空・太陽・大気・IBL をまとめた屋外シーンの環境ルート。
scene::GameObject* MakeSkySystem(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Sky System");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::SkyRenderer>();
    go.AddComponent<scene::SunMoonRenderer>();
    go.AddComponent<scene::EnvironmentLightComponent>();
    return &go;
}

/// @name Terrain / Water

scene::GameObject* MakeTerrain(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Terrain");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::TerrainComponent terrain;
    terrain.InitFlat(0.0f);
    for (int layer = 0; layer < terrain.LayerCount(); ++layer) {
        terrain.layerMaterials[static_cast<size_t>(layer)] = DefaultTerrainLayerMaterialPath(layer);
    }
    terrain.heightDirty   = true;
    terrain.colliderDirty = true;
    go.AddComponent<scene::TerrainComponent>(std::move(terrain));
    go.AddComponent<scene::TerrainColliderComponent>();
    return &go;
}

scene::GameObject* MakeTerrainGrid(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Terrain Grid");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::TerrainGridComponent>();
    return &go;
}

scene::GameObject* MakeWater(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Water");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::WaterComponent water{};
    water.resolutionX  = 96;
    water.resolutionZ  = 96;
    water.extentX      = 80.0f;
    water.extentZ      = 80.0f;
    water.chunkCount   = 4;
    water.materialPath = DefaultWaterMaterialPath();
    water.waveAuthoring.preset = scene::WaterSeaPreset::GENTLE;
    water.meshDirty    = true;
    water.foamDirty    = true;
    water.texDirty     = true;
    go.AddComponent<scene::WaterComponent>(std::move(water));
    return &go;
}

/// @name Navigation / AI

/// @brief NavMesh Surface のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note needsBake は立てない。AddComponent 直後の自動ベイクでエディタが固まるのを防ぐ既定 (false) に従う。
scene::GameObject* MakeNavMeshSurface(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("NavMesh Surface");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::NavMeshSurfaceComponent>();
    return &go;
}

scene::GameObject* MakeNavMeshAgent(EditorContext& ctx)
{
    // withCollider=
    auto* created = NewPrimitive(ctx, "NavMesh Agent", PrimitiveKind::Capsule, false);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::NavMeshAgentComponent>();
    return &go;
}

scene::GameObject* MakeNavMeshModifier(EditorContext& ctx)
{
    // withCollider=
    auto* created = NewPrimitive(ctx, "NavMesh Modifier", PrimitiveKind::Cube, true);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::NavMeshModifierComponent>();
    return &go;
}

scene::GameObject* MakeOffMeshLink(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Off-Mesh Link");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::NavMeshOffMeshLinkComponent>();
    return &go;
}

/// @brief AI Agent (複数のコンポーネントを 1 セットにしたもの) のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note 4 つを 1 セットで置く。Sensor だけ忘れると BT の条件が永久に偽になり、最も追いにくい。
scene::GameObject* MakeAIAgent(EditorContext& ctx)
{
    // withCollider=
    auto* created = NewPrimitive(ctx, "AI Agent", PrimitiveKind::Capsule, false);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::NavMeshAgentComponent>();
    go.AddComponent<scene::NavMeshSensorComponent>();
    go.AddComponent<scene::NavMeshPatrolComponent>();
    go.AddComponent<scene::BehaviorTreeComponent>();
    return &go;
}

/// @name Effects

scene::GameObject* MakeParticleEmitter(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Particle Emitter");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::ParticleEmitter>();
    return &go;
}

scene::GameObject* MakeFlowField(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Flow Field");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::FlowField>();
    return &go;
}

scene::GameObject* MakeTrail(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Trail");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::TrailComponent>();
    return &go;
}

scene::GameObject* MakeMeshTrail(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Mesh Trail");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::MeshTrailComponent>();
    return &go;
}

/// @name VFX (.vfx プレハブ) の部品

/// @brief 立ち上がり 0.1 → ピーク → 減衰。閃光・画面フラッシュの重み。
renderer::ParticleCurve MakeFlashWeightCurve()
{
    renderer::ParticleCurve curve;
    curve.keys[0] = { 0.0f, 0.0f };
    curve.keys[1] = { 0.1f, 1.0f };
    curve.keys[2] = { 1.0f, 0.0f };
    for (std::size_t i = 3; i < renderer::kMaxParticleCurveKeys; ++i) {
        curve.keys[i] = curve.keys[2];
    }
    curve.keyCount = 3;
    return curve;
}

/// @brief 頭でっかちに減衰する。カメラ揺れの重み (旧 falloffPower = 2 相当)。
renderer::ParticleCurve MakeDecayWeightCurve()
{
    renderer::ParticleCurve curve;
    curve.keys[0] = { 0.0f, 1.0f };
    curve.keys[1] = { 0.25f, 0.56f };
    curve.keys[2] = { 0.5f, 0.25f };
    curve.keys[3] = { 0.75f, 0.06f };
    curve.keys[4] = { 1.0f, 0.0f };
    for (std::size_t i = 5; i < renderer::kMaxParticleCurveKeys; ++i) {
        curve.keys[i] = curve.keys[4];
    }
    curve.keyCount = 5;
    return curve;
}

scene::GameObject* MakeVFXRoot(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("VFX");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::VFXComponent>();
    return &go;
}

/// @brief 層のまとまり。Transform だけを持ち、時間には関与しない。
scene::GameObject* MakeVFXGroup(EditorContext& ctx)
{
    return ctx.activeScene->TryCreateGameObject("Layer");
}

/// @brief VFX の Particle のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note 常設の fx.particle と違い、1 発鳴らして自分で畳む前提 (loop なし・有限の duration)。
scene::GameObject* MakeVFXParticle(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Particle");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::ParticleEmitter emitter;
    emitter.settings.loop     = false;
    emitter.settings.duration = 1.0f;
    emitter.settings.lifetime = 0.8f;
    go.AddComponent<scene::ParticleEmitter>(std::move(emitter));
    return &go;
}

/// @brief VFX の Light Flash のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note 影は切る。点光源の影は 6 面描くので、一瞬光らせるだけで目に見えて重くなる。
scene::GameObject* MakeVFXLightFlash(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Light Flash");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::LightComponent light;
    light.type        = scene::LightComponent::Type::Point;
    light.intensity   = 20.0f;
    light.range       = 8.0f;
    light.castShadows = false;
    go.AddComponent<scene::LightComponent>(light);
    scene::VFXElement element;
    element.duration = 0.4f;
    go.AddComponent<scene::VFXElement>(std::move(element));
    go.AddComponent<scene::VFXLightEnvelope>();
    return &go;
}

scene::GameObject* MakeVFXMeshShell(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Shell");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::MeshRenderer renderer;
    renderer.meshPath = "primitive:sphere";
    go.AddComponent<scene::MeshRenderer>(std::move(renderer));
    scene::MaterialComponent material;
    material.SetMaterialPath(scene::kVFXMeshFallbackMaterial);
    go.AddComponent<scene::MaterialComponent>(std::move(material));
    scene::VFXElement element;
    element.duration = 0.5f;
    go.AddComponent<scene::VFXElement>(std::move(element));
    go.AddComponent<scene::VFXTransformEnvelope>();
    go.AddComponent<scene::VFXMaterialEnvelope>();
    return &go;
}

scene::GameObject* MakeVFXFlowField(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Blast Push");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::FlowFieldSettings push;
    push.fieldType = scene::FlowFieldType::Source;
    // 流速 [m/s]。爆風の «押しのける» は 4 m/s あれば十分に見える。
    push.strength  = 4.0f;
    push.radius    = 4.5f;
    scene::FlowField field;
    field.forces = { push };
    go.AddComponent<scene::FlowField>(std::move(field));
    scene::VFXElement element;
    element.duration = 0.25f;
    go.AddComponent<scene::VFXElement>(std::move(element));
    return &go;
}

/// @brief VFX の Screen Effect のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note 明るさだけでは «押し出された» にならないので radialBlur を少し足す。
scene::GameObject* MakeVFXScreenEffect(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Screen Flash");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::VFXScreenEffect effect;
    effect.flashIntensity = 0.35f;
    effect.bloomBoost     = 0.4f;
    effect.radialBlur     = 0.05f;
    go.AddComponent<scene::VFXScreenEffect>(std::move(effect));
    scene::VFXElement element;
    element.duration    = 0.3f;
    element.weightCurve = MakeFlashWeightCurve();
    go.AddComponent<scene::VFXElement>(std::move(element));
    return &go;
}

/// @brief VFX の Camera Shake のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note 揺れだけでは «揺れた» で終わるので、発生源から押しのける kick を少し入れる。
scene::GameObject* MakeVFXCameraShake(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Camera Shake");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::VFXCameraShake shake;
    shake.kick = 0.06f;
    go.AddComponent<scene::VFXCameraShake>(std::move(shake));
    scene::VFXElement element;
    element.duration    = 0.35f;
    element.weightCurve = MakeDecayWeightCurve();
    go.AddComponent<scene::VFXElement>(std::move(element));
    return &go;
}

scene::GameObject* MakeVFXTimeScale(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Hit Stop");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::VFXTimeScale>();
    scene::VFXElement element;
    element.duration = 0.12f;
    go.AddComponent<scene::VFXElement>(std::move(element));
    return &go;
}

/// @brief 生存窓に沿って音量を動かす音。音量カーブの基準は AudioSource.volume。
scene::GameObject* MakeVFXAudio(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Audio");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::AudioSourceComponent audio;
    audio.playOnAwake = true;
    go.AddComponent<scene::AudioSourceComponent>(std::move(audio));
    scene::VFXElement element;
    element.duration = 1.0f;
    go.AddComponent<scene::VFXElement>(std::move(element));
    go.AddComponent<scene::VFXAudioEnvelope>();
    return &go;
}

/// @brief VFX の Beam のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note 見た目は Trail が持ち、経路だけ VFXBeam が毎フレーム書く。 先細ると «飛んだ跡» に見えるので幅は一定、流れる向きで引かれる方向を出す。
scene::GameObject* MakeVFXBeam(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Beam");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::TrailComponent trail;
    trail.beamMode      = true;
    trail.widthStart    = 0.12f;
    trail.widthEnd      = 0.12f;
    trail.uvMode        = scene::TrailUVMode::Tile;
    trail.uvTiling      = 4.0f;
    trail.uvScrollSpeed = -2.0f;
    go.AddComponent<scene::TrailComponent>(std::move(trail));

    scene::VFXBeamComponent beam;
    beam.segments = 12;
    beam.jitter   = 0.08f;
    go.AddComponent<scene::VFXBeamComponent>(std::move(beam));
    return &go;
}

scene::GameObject* MakeVFXLine(EditorContext& ctx, scene::VFXLinePreset preset, const char* name)
{
    auto* created = ctx.activeScene->TryCreateGameObject(name);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::VFXLineComponent line;
    scene::ApplyVFXLinePreset(line, preset);
    go.AddComponent<scene::VFXLineComponent>(std::move(line));
    return &go;
}

scene::GameObject* MakeVFXLightning(EditorContext& ctx)
{
    return MakeVFXLine(ctx, scene::VFXLinePreset::Lightning, "Lightning");
}
scene::GameObject* MakeVFXElectricArc(EditorContext& ctx)
{
    return MakeVFXLine(ctx, scene::VFXLinePreset::ElectricArc, "Electric Arc");
}
scene::GameObject* MakeVFXLaser(EditorContext& ctx)
{
    return MakeVFXLine(ctx, scene::VFXLinePreset::Laser, "Laser");
}
scene::GameObject* MakeVFXEnergyBeam(EditorContext& ctx)
{
    return MakeVFXLine(ctx, scene::VFXLinePreset::EnergyBeam, "Energy Beam");
}
scene::GameObject* MakeVFXTether(EditorContext& ctx)
{
    return MakeVFXLine(ctx, scene::VFXLinePreset::Tether, "Tether");
}

scene::GameObject* MakeVFXDecal(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Ground Mark");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::DecalComponent decal;
    decal.lifetime = 4.0f;
    decal.fadeTime = 1.0f;
    go.AddComponent<scene::DecalComponent>(std::move(decal));
    go.AddComponent<scene::VFXDecalEnvelope>();
    go.transform.scale = { 2.0f, 3.0f, 2.0f };
    return &go;
}

/// @brief Decal を 1 つ作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @param[in] name GameObject の名前。
/// @param[in] sizeXZ 投影面の一辺 [m]。
/// @param[in] depth 投影の深さ [m]。
/// @return 作った GameObject。作成に失敗したら nullptr。
scene::GameObject* MakeDecal(EditorContext& ctx, const char* name, float sizeXZ, float depth)
{
    auto* created = ctx.activeScene->TryCreateGameObject(name);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.transform.scale = { sizeXZ, depth, sizeXZ };
    go.AddComponent<scene::DecalComponent>();
    return &go;
}

scene::GameObject* MakeDecalMedium(EditorContext& ctx)
{
    return MakeDecal(ctx, "Decal", 2.0f, 0.5f);
}
scene::GameObject* MakeDecalSmall(EditorContext& ctx)
{
    return MakeDecal(ctx, "Decal (Small)", 1.0f, 0.3f);
}
scene::GameObject* MakeDecalLarge(EditorContext& ctx)
{
    return MakeDecal(ctx, "Decal (Large)", 5.0f, 1.0f);
}

/// @name Physics

/// @brief 物理で動く Rigid Body 付きの立方体のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note y=3 はルートに置いたときだけ効く (子に置くと親の原点へ置き直される)。
scene::GameObject* MakeRigidBodyCube(EditorContext& ctx)
{
    auto* created = NewPrimitive(ctx, "Rigid Body", PrimitiveKind::Cube);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.transform.position = { 0.0f, 3.0f, 0.0f };
    go.AddComponent<scene::RigidBodyComponent>(MakePresetRigidBody());
    return &go;
}

scene::GameObject* MakeCharacterController(EditorContext& ctx)
{
    auto* created = NewPrimitive(ctx, "Character", PrimitiveKind::Capsule);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::CharacterControllerComponent>();
    return &go;
}

scene::GameObject* MakeTriggerVolume(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Trigger");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::BoxColliderComponent box;
    box.isTrigger = true;
    go.AddComponent<scene::BoxColliderComponent>(std::move(box));
    return &go;
}

scene::GameObject* MakeSphereTrigger(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Sphere Trigger");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::SphereColliderComponent sphere;
    sphere.isTrigger = true;
    go.AddComponent<scene::SphereColliderComponent>(std::move(sphere));
    return &go;
}

scene::GameObject* MakeCapsuleTrigger(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Capsule Trigger");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::CapsuleColliderComponent capsule;
    capsule.isTrigger = true;
    go.AddComponent<scene::CapsuleColliderComponent>(std::move(capsule));
    return &go;
}

/// @brief Mesh Collider 付きのオブジェクトのプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note meshPath は空のままにする。ColliderSync は同じ GameObject の MeshRenderer を先に見る。
scene::GameObject* MakeMeshColliderObject(EditorContext& ctx)
{
    // withCollider=
    auto* created = NewPrimitive(ctx, "Mesh Collider", PrimitiveKind::Torus, false);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::MeshColliderComponent>();
    return &go;
}

scene::GameObject* MakeConvexHullObject(EditorContext& ctx)
{
    // withCollider=
    auto* created = NewPrimitive(ctx, "Convex Hull Collider", PrimitiveKind::Cone, false);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::ConvexHullColliderComponent>();
    return &go;
}

/// @brief Rope Joint のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note 相手は connectToParent で祖先の剛体を探す。ルートに置いただけでは繋がらない。
scene::GameObject* MakeRopeJoint(EditorContext& ctx)
{
    auto* created = NewPrimitive(ctx, "Joint", PrimitiveKind::Cube);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.transform.scale = { 0.5f, 0.5f, 0.5f };
    go.AddComponent<scene::RigidBodyComponent>(MakePresetRigidBody());
    scene::JointComponent joint;
    joint.type            = scene::JointType::Rope;
    joint.connectToParent = true;
    joint.autoDistance    = true;
    go.AddComponent<scene::JointComponent>(std::move(joint));
    return &go;
}

scene::GameObject* MakeForceVolume(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Force Volume");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::VolumeComponent>();
    return &go;
}

/// @name Audio

scene::GameObject* MakeAudioSource(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Audio Source");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::AudioSourceComponent>();
    return &go;
}

scene::GameObject* MakeSpatialAudioSource(EditorContext& ctx)
{
    auto* go = MakeAudioSource(ctx);
    if (!go) {
        return nullptr;
    }
    go->name = "Spatial Audio Source";
    go->GetComponent<scene::AudioSourceComponent>()->spatialBlend = 1.0f;
    return go;
}

scene::GameObject* MakeAmbientAudioSource(EditorContext& ctx)
{
    auto* go = MakeSpatialAudioSource(ctx);
    if (!go) {
        return nullptr;
    }
    go->name = "Ambient Audio";
    auto& source = *go->GetComponent<scene::AudioSourceComponent>();
    source.playOnAwake = true;
    source.loop = true;
    return go;
}

scene::GameObject* MakeMusicAudioSource(EditorContext& ctx)
{
    auto* go = MakeAudioSource(ctx);
    if (!go) {
        return nullptr;
    }
    go->name = "Background Music";
    auto& source = *go->GetComponent<scene::AudioSourceComponent>();
    source.playOnAwake = true;
    source.loop = true;
    source.streaming = true;
    source.busName = "BGM";
    return go;
}

scene::GameObject* MakeAudioListener(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Audio Listener");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::AudioListenerComponent>();
    return &go;
}

scene::GameObject* MakeAudioReverbZone(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Audio Reverb Zone");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::AudioReverbZoneComponent>();
    return &go;
}

/// @name Animation

scene::GameObject* MakeSequencePlayer(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Sequence Player");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::SequencePlayerComponent>();
    return &go;
}

scene::GameObject* MakeSocketAttachment(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Socket Attachment");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::SocketAttachmentComponent>();
    return &go;
}

scene::GameObject* MakeTransformConstraint(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Transform Constraint");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::TransformConstraintComponent>();
    return &go;
}

/// @name Spline

/// @brief Spline のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note 点が無いと Scene View に編集の起点が出ないので、直線 3 点を入れる。
scene::GameObject* MakeSpline(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Spline");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::SplineComponent spline;
    spline.points = {
        math::Vector3{ 0.0f, 0.0f, 0.0f },
        math::Vector3{ 5.0f, 0.0f, 0.0f },
        math::Vector3{ 10.0f, 0.0f, 0.0f },
    };
    go.AddComponent<scene::SplineComponent>(std::move(spline));
    return &go;
}

scene::GameObject* MakeSplineFollower(EditorContext& ctx)
{
    // withCollider=
    auto* created = NewPrimitive(ctx, "Spline Follower", PrimitiveKind::Cube, false);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::SplineFollowerComponent>();
    return &go;
}

/// @name UI

/// @brief UI Canvas のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note UIViewport の編集対象 Canvas をこれに確定させる。
scene::GameObject* MakeUICanvas(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Canvas");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::UICanvas>();
    ctx.activeUICanvas = go.GetID();
    return &go;
}

/// @brief UI の Image 付きオブジェクトを 1 つ作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @param[in] name GameObject の名前。
/// @param[in] color Image の色 (RGBA)。
/// @param[in] w 幅 (Canvas 単位)。UI 要素の大きさは transform.scale.xy が正本 (UIRect.hpp)。
/// @param[in] h 高さ (Canvas 単位)。
/// @return 作った GameObject。作成に失敗したら nullptr。
scene::GameObject* MakeUIImageObject(EditorContext& ctx, const char* name,
                                     const math::Vector4& color, float w, float h)
{
    auto* created = ctx.activeScene->TryCreateGameObject(name);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.transform.scale = { w, h, 1.0f };
    scene::UIImage img;
    img.color = color;
    go.AddComponent<scene::UIImage>(img);
    return &go;
}

scene::UIText MakeUILabelText(const char* text, float fontSize, const math::Vector4& color)
{
    scene::UIText txt;
    txt.text     = text;
    txt.fontSize = fontSize;
    txt.color    = color;
    return txt;
}

scene::GameObject* MakeUIImage(EditorContext& ctx)
{
    return MakeUIImageObject(ctx, "Image", { 1.0f, 1.0f, 1.0f, 1.0f }, 100.0f, 100.0f);
}

scene::GameObject* MakeUIPanel(EditorContext& ctx)
{
    return MakeUIImageObject(ctx, "Panel", { 0.20f, 0.20f, 0.20f, 0.80f }, 1920.0f, 1080.0f);
}

scene::GameObject* MakeUIText(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Text");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::UIText>(MakeUILabelText("Text", 42.0f, { 1.0f, 1.0f, 1.0f, 1.0f }));
    return &go;
}

scene::GameObject* MakeUIButton(EditorContext& ctx)
{
    if (!ctx.activeScene->CanCreateGameObjects(2)) {
        FBZZ_LOG_WARN("Object preset: insufficient entity capacity");
        return nullptr;
    }
    auto* button = MakeUIImageObject(ctx, "Button", { 0.90f, 0.90f, 0.90f, 1.0f }, 160.0f, 40.0f);
    if (!button) {
        return nullptr;
    }
    button->AddComponent<scene::UIButton>();
    const scene::EntityID buttonId = button->GetID();

    auto* child = NewPresetChild(ctx, buttonId, "Label");
    if (!child) {
        ctx.activeScene->DestroyGameObject(buttonId);
        return nullptr;
    }
    auto& label = *child;

    label.AddComponent<scene::UIText>(MakeUILabelText("Button", 24.0f, { 0.20f, 0.20f, 0.20f, 1.0f }));
    return ctx.activeScene->GetGameObject(buttonId);
}

/// @brief UI Slider のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note UISystem はドラッグ中に同じ GameObject の UIImage.fillAmount を値で書き換える。
scene::GameObject* MakeUISlider(EditorContext& ctx)
{
    auto* go = MakeUIImageObject(ctx, "Slider", { 0.35f, 0.65f, 1.0f, 1.0f }, 200.0f, 20.0f);
    if (!go) {
        return nullptr;
    }
    scene::UISlider slider;
    slider.value = 0.5f;
    go->AddComponent<scene::UISlider>(slider);
    if (auto* image = go->GetComponent<scene::UIImage>()) {
        image->fillAmount = slider.value;
    }
    return go;
}

scene::GameObject* MakeUIToggle(EditorContext& ctx)
{
    if (!ctx.activeScene->CanCreateGameObjects(2)) {
        FBZZ_LOG_WARN("Object preset: insufficient entity capacity");
        return nullptr;
    }
    auto* toggle = MakeUIImageObject(ctx, "Toggle", { 1.0f, 1.0f, 1.0f, 1.0f }, 24.0f, 24.0f);
    if (!toggle) {
        return nullptr;
    }
    toggle->AddComponent<scene::UIToggle>();
    const scene::EntityID toggleId = toggle->GetID();

    auto* child = NewPresetChild(ctx, toggleId, "Label");
    if (!child) {
        ctx.activeScene->DestroyGameObject(toggleId);
        return nullptr;
    }
    auto& label = *child;

    label.transform.position = { 32.0f, 0.0f, 0.0f };
    label.AddComponent<scene::UIText>(MakeUILabelText("Toggle", 20.0f, { 1.0f, 1.0f, 1.0f, 1.0f }));
    return ctx.activeScene->GetGameObject(toggleId);
}

/// @brief 背景 + スクロール + マスク。子の Content を縦に並べる。
scene::GameObject* MakeUIScrollView(EditorContext& ctx)
{
    if (!ctx.activeScene->CanCreateGameObjects(2)) {
        FBZZ_LOG_WARN("Object preset: insufficient entity capacity");
        return nullptr;
    }
    auto* view = MakeUIImageObject(ctx, "Scroll View", { 0.15f, 0.15f, 0.15f, 0.90f }, 300.0f, 300.0f);
    if (!view) {
        return nullptr;
    }
    scene::UIScrollView scroll;
    scroll.contentSize = { 300.0f, 600.0f };
    view->AddComponent<scene::UIScrollView>(scroll);
    view->AddComponent<scene::UIMask>();
    const scene::EntityID viewId = view->GetID();

    auto* child = NewPresetChild(ctx, viewId, "Content");
    if (!child) {
        ctx.activeScene->DestroyGameObject(viewId);
        return nullptr;
    }
    auto& content = *child;

    content.transform.scale = { 300.0f, 600.0f, 1.0f };
    scene::UILayoutGroup layout;
    layout.axis    = scene::UILayoutAxis::Vertical;
    layout.spacing = 8.0f;
    content.AddComponent<scene::UILayoutGroup>(layout);
    return ctx.activeScene->GetGameObject(viewId);
}

scene::GameObject* MakeUIMask(EditorContext& ctx)
{
    auto* go = MakeUIImageObject(ctx, "Mask", { 1.0f, 1.0f, 1.0f, 1.0f }, 200.0f, 200.0f);
    if (!go) {
        return nullptr;
    }
    go->AddComponent<scene::UIMask>();
    return go;
}

/// @brief UI Input Field のプリセットを作る。
/// @param[in,out] ctx 作成先のシーンを持つ Editor の共有コンテキスト。
/// @return 作った GameObject。作成に失敗したら nullptr。
/// @note UISystem は入力内容 (空なら placeholder) を同じ GameObject の UIText へ書く。
scene::GameObject* MakeUIInputField(EditorContext& ctx)
{
    auto* go = MakeUIImageObject(ctx, "Input Field", { 0.95f, 0.95f, 0.95f, 1.0f }, 240.0f, 40.0f);
    if (!go) {
        return nullptr;
    }
    scene::UIInputField field;
    field.placeholder = "Enter text...";
    go->AddComponent<scene::UIInputField>(field);
    go->AddComponent<scene::UIText>(MakeUILabelText("Enter text...", 24.0f, { 0.20f, 0.20f, 0.20f, 1.0f }));
    return go;
}

scene::GameObject* MakeUILayoutGroup(EditorContext& ctx, const char* name, scene::UILayoutAxis axis)
{
    auto* created = ctx.activeScene->TryCreateGameObject(name);
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    scene::UILayoutGroup layout;
    layout.axis    = axis;
    layout.spacing = 8.0f;
    if (axis == scene::UILayoutAxis::Grid) {
        go.transform.scale  = { 320.0f, 320.0f, 1.0f };
        layout.spacingCross = 8.0f;
        layout.cellSize     = { 100.0f, 100.0f };
    }
    go.AddComponent<scene::UILayoutGroup>(layout);
    return &go;
}

scene::GameObject* MakeUIHorizontalLayout(EditorContext& ctx)
{
    return MakeUILayoutGroup(ctx, "Horizontal Layout Group", scene::UILayoutAxis::Horizontal);
}

scene::GameObject* MakeUIVerticalLayout(EditorContext& ctx)
{
    return MakeUILayoutGroup(ctx, "Vertical Layout Group", scene::UILayoutAxis::Vertical);
}

scene::GameObject* MakeUIGridLayout(EditorContext& ctx)
{
    return MakeUILayoutGroup(ctx, "Grid Layout Group", scene::UILayoutAxis::Grid);
}

scene::GameObject* MakeUICanvasGroup(EditorContext& ctx)
{
    auto* created = ctx.activeScene->TryCreateGameObject("Canvas Group");
    if (!created) {
        return nullptr;
    }
    auto& go = *created;
    go.AddComponent<scene::UICanvasGroup>();
    return &go;
}

/// @name 登録表

using PresetPlace = PresetPlacement;

/// @brief 並び順がそのままメニューの並びになる。
/// @note vfx.* は vfx.root の子として組む部品 (Docs/design/vfx-prefab.md)。
/// @note Ragdoll と Procedural Mesh は載せない。前者は骨格を持つモデルへ足すもので単体では働かず、 後者は保存されない内部コンポーネント (FBZZ_INTERNAL_COMPONENT) で保存や Play で消える。
constexpr ObjectPreset kPresets[] = {
    { "empty", "", "Empty GameObject", "Empty GameObject with no components", &MakeEmpty },
    { "3d.cube",     "", "Cube",     "MeshRenderer(cube) + Lit material + Box Collider", &MakeCube },
    { "3d.sphere",   "", "Sphere",   "MeshRenderer(sphere) + Lit material + Sphere Collider", &MakeSphere },
    { "3d.plane",    "", "Plane",    "MeshRenderer(plane) + Lit material + Box Collider", &MakePlane },
    { "camera", "", "Camera", "CameraComponent + AudioListener. Becomes the Game View render source", &MakeCamera },
    { "target_point", "", "Target Point", "Shared placement point for Spline, Water, Cloth and more", &MakeTargetPoint },

    { "3d.quad",     "3D Object", "Quad",     "MeshRenderer(quad) + Lit material + Box Collider. A fixed-orientation board (Billboard is a separate entry under Rendering)", &MakeQuad },
    { "3d.cylinder", "3D Object", "Cylinder", "MeshRenderer(cylinder) + Lit material + Cylinder Collider", &MakeCylinder },
    { "3d.cone",     "3D Object", "Cone",     "MeshRenderer(cone) + Lit material + Box Collider", &MakeCone },
    { "3d.torus",    "3D Object", "Torus",    "MeshRenderer(torus) + Lit material + Box Collider", &MakeTorus },
    { "3d.capsule",  "3D Object", "Capsule",  "MeshRenderer(capsule) + Lit material + Capsule Collider", &MakeCapsule },

    { "rendering.sprite",       "Rendering", "Sprite",        "SpriteRenderer. Set spritePath to show a 2D image", &MakeSprite },
    { "rendering.line",         "Rendering", "Line",          "LineRenderer. Created with a start point and an end point", &MakeLineRenderer },
    { "rendering.billboard",    "Rendering", "Billboard",     "Quad mesh + Billboard. A board that always faces the camera", &MakeBillboard },
    { "rendering.projector",    "Rendering", "Projector",     "Projector. Projects a texture onto surfaces", &MakeProjector },
    { "rendering.lodGroup",     "Rendering", "LOD Group",     "LODGroup. A parent that switches its children by distance", &MakeLODGroup },
    { "rendering.sortingGroup", "Rendering", "Sorting Group", "SortingGroup. A parent that decides the draw order of its child Sprites together", &MakeSortingGroup },

    { "light.directional", "Light", "Directional Light", "Sunlight. Only the direction matters; the position has no effect", &MakeDirectionalLight },
    { "light.point",       "Light", "Point Light",       "Point light (intensity 4 / range 8)", &MakePointLight },
    { "light.spot",        "Light", "Spot Light",        "Spot light (intensity 5 / range 12)", &MakeSpotLight },
    { "light.area",        "Light", "Area Light",        "Rectangular area light, 2 m x 1 m. intensity is luminance (150). The face points along +Z", &MakeAreaLight },
    { "light.sphere",      "Light", "Sphere Light",      "Sphere light with a 0.25 m radius (intensity 4 / range 8)", &MakeSphereLight },
    { "light.tube",        "Light", "Tube Light",        "Capsule light 1 m long (intensity 4 / range 8)", &MakeTubeLight },


    { "camera.virtual", "Camera Rig", "Virtual Camera", "Camera + VirtualCamera. The one with the highest priority becomes main", &MakeVirtualCamera },
    { "camera.follow",  "Camera Rig", "Follow Camera",  "Camera + VirtualCamera + CameraFollow. Set the target in the Inspector", &MakeFollowCamera },

    { "env.skySystem",        "Environment", "Sky System",             "Environment root for outdoor scenes combining Sky + Sun/Moon + ambient light (IBL)", &MakeSkySystem },
    { "env.sky",              "Environment", "Sky",                    "SkyRenderer alone", &MakeSky },
    { "env.sunMoon",          "Environment", "Sun & Moon",             "SunMoonRenderer. Draws the sun and moon", &MakeSunMoon },
    { "env.environmentLight", "Environment", "Environment Light",      "Ambient light (IBL). Indirect light from the sky", &MakeEnvironmentLight },
    { "env.volumetricCloud",  "Environment", "Volumetric Cloud",       "Volumetric clouds", &MakeVolumetricCloud },
    { "env.postProcess",      "Environment", "Post Process Volume",    "Look settings (assign a Post Process Profile to use it)", &MakePostProcessVolume },
    { "env.reflectionProbe",  "Environment", "Reflection Probe",       "Reflection probe. Bakes the surroundings into a cubemap", &MakeReflectionProbe },
    { "env.lightProbeVolume", "Environment", "Light Probe Volume",     "Bakes the indirect light inside a box into spherical harmonics and replaces the diffuse ambient light", &MakeLightProbeVolume },
    { "env.ambientWind",      "Environment", "Ambient Wind",           "Enables the scene settings' ambient flow (creates no GameObject). Clouds, water and particles ride the same flow", &MakeAmbientWind, PresetPlace::World, 0 },
    { "env.weather",          "Environment", "Weather",                "Weather. Rainfall and wet road surfaces (has a rain emitter as a child)", &MakeWeather, PresetPlace::World, 2 },

    { "terrain.terrain", "Terrain", "Terrain",      "Flat terrain (65x65) + Terrain Collider + default layer material", &MakeTerrain },
    { "terrain.grid",    "Terrain", "Terrain Grid", "Parent that tiles Terrain cells to build a large terrain", &MakeTerrainGrid },
    { "terrain.water",   "Terrain", "Water",        "Water surface (80 m x 80 m / 96x96 subdivisions)", &MakeWater },

    { "nav.surface",     "Navigation", "NavMesh Surface",  "NavMesh bake bounds and settings. Run the bake explicitly from View > AI & Navigation > Navigation", &MakeNavMeshSurface },
    { "nav.agent",       "Navigation", "NavMesh Agent",    "Capsule mesh + NavMeshAgent. An entity that moves along paths", &MakeNavMeshAgent },
    { "nav.modifier",    "Navigation", "NavMesh Modifier", "Cube + Collider + NavMeshModifier. Overrides walkability and area cost", &MakeNavMeshModifier },
    { "nav.offMeshLink", "Navigation", "Off-Mesh Link",    "Jump link connecting two distant points", &MakeOffMeshLink },
    { "nav.aiAgent",     "Navigation", "AI Agent",         "Agent + Sensor + Patrol + BehaviorTree. The full skeleton of one enemy", &MakeAIAgent },

    { "fx.particle",   "Effects", "Particle Emitter", "ParticleEmitter alone", &MakeParticleEmitter },
    { "fx.flowField",  "Effects", "Flow Field",       "Medium flow [m/s]. Particles, clouds and water read the same field", &MakeFlowField },
    { "fx.trail",      "Effects", "Trail",            "Draws the movement trail as a ribbon", &MakeTrail },
    { "fx.meshTrail",  "Effects", "Mesh Trail",       "Leaves afterimages of a mesh", &MakeMeshTrail },

    { "vfx.root",         "VFX", "VFX Root",          "VFXComponent. Save this as a .vfx. Its children become layers", &MakeVFXRoot },
    { "vfx.group",        "VFX", "Layer",             "Empty GameObject. A group of layers. Does not take part in timing", &MakeVFXGroup },
    { "vfx.particle",     "VFX", "Particle",          "A one-shot ParticleEmitter (no loop, duration 1 s)", &MakeVFXParticle },
    { "vfx.lightFlash",   "VFX", "Light Flash",       "Point light + lifetime window + brightness curve. Casts no shadows", &MakeVFXLightFlash },
    { "vfx.meshShell",    "VFX", "Mesh Shell",        "Sphere shell + expansion curve + color fade. Used for shockwaves and slashes", &MakeVFXMeshShell },
    { "vfx.flowField",    "VFX", "Flow Field",        "Blast wave. Pushes surrounding particles away", &MakeVFXFlowField },
    { "vfx.decal",        "VFX", "Ground Mark",       "Mark on the floor. Comes with an opacity curve", &MakeVFXDecal },
    { "vfx.audio",        "VFX", "Audio",             "AudioSource + lifetime window (1 s) + volume curve. Set clipPath to use it", &MakeVFXAudio },
    { "vfx.beam",         "VFX", "Beam (2 点を結ぶ)", "Trail + VFXBeam. Connects two entities. Used for pull lines and arcs", &MakeVFXBeam },
    { "vfx.lightning",    "VFX", "Lightning (雷)",    "VFX Line. Lightning whose main stroke and branches are redrawn a dozen or so times per second", &MakeVFXLightning },
    { "vfx.electricArc",  "VFX", "Electric Arc",      "VFX Line. Fine discharge running between electrodes", &MakeVFXElectricArc },
    { "vfx.laser",        "VFX", "Laser",             "VFX Line. A straight beam (core and glow)", &MakeVFXLaser },
    { "vfx.energyBeam",   "VFX", "Energy Beam",       "VFX Line. A thick beam with undulation and flowing bright spots", &MakeVFXEnergyBeam },
    { "vfx.tether",       "VFX", "Tether",            "VFX Line. A pull line that sags and sways", &MakeVFXTether },
    { "vfx.screenEffect", "VFX", "Screen Flash",      "Screen flash + added bloom", &MakeVFXScreenEffect },
    { "vfx.cameraShake",  "VFX", "Camera Shake",      "Camera shake. Front-loaded, then decays", &MakeVFXCameraShake },
    { "vfx.timeScale",    "VFX", "Hit Stop",          "A momentary time slowdown", &MakeVFXTimeScale },

    { "decal.medium", "Decal", "Decal (2m x 2m)", "Decal projection volume", &MakeDecalMedium },
    { "decal.small",  "Decal", "Decal (1m x 1m)", "Small decal projection volume", &MakeDecalSmall },
    { "decal.large",  "Decal", "Decal (5m x 5m)", "Large decal projection volume", &MakeDecalLarge },

    { "physics.rigidBody",           "Physics", "Rigid Body",           "Cube + Box Collider + RigidBody (mass 1). Placed at the root, it drops from 3 m above the look-at point", &MakeRigidBodyCube },
    { "physics.characterController", "Physics", "Character Controller", "Capsule + Collider + CharacterController", &MakeCharacterController },
    { "physics.trigger",             "Physics", "Trigger",              "Box Collider with isTrigger. Used for intrusion detection", &MakeTriggerVolume },
    { "physics.triggerSphere",       "Physics", "Sphere Trigger",       "Sphere Collider with isTrigger", &MakeSphereTrigger },
    { "physics.triggerCapsule",      "Physics", "Capsule Trigger",      "Capsule Collider with isTrigger", &MakeCapsuleTrigger },
    { "physics.meshCollider",        "Physics", "Mesh Collider",        "Torus mesh + Mesh Collider. Concave collision that follows the rendered mesh exactly", &MakeMeshColliderObject },
    { "physics.convexHull",          "Physics", "Convex Hull Collider", "Cone mesh + Convex Hull Collider. Convex-hull collision wrapping the rendered mesh", &MakeConvexHullObject },
    { "physics.joint",               "Physics", "Joint (Rope)",         "Small Cube + RigidBody + Joint(Rope). Placed under a parent with a rigid body, it hangs from it", &MakeRopeJoint },
    { "physics.forceVolume",         "Physics", "Force Volume",         "Force field volume for gravity, magnetism and the like", &MakeForceVolume },

    { "audio.source",     "Audio", "Audio Source",      "AudioSource. Set clipPath to play it", &MakeAudioSource },
    { "audio.spatialSource", "Audio", "Spatial Audio Source", "3D AudioSource (spatialBlend 1). Set clipPath to play it", &MakeSpatialAudioSource },
    { "audio.ambient", "Audio", "Ambient Audio", "3D AudioSource + Loop + Play On Awake. Set clipPath to play ambient sound", &MakeAmbientAudioSource },
    { "audio.music", "Audio", "Background Music", "2D AudioSource + Loop + Play On Awake + Streaming + BGM bus. Set clipPath to play music", &MakeMusicAudioSource },
    { "audio.listener",   "Audio", "Audio Listener",    "AudioListener. Reference point for 3D sound distance attenuation", &MakeAudioListener },
    { "audio.reverbZone", "Audio", "Audio Reverb Zone", "Reverb zone (inner 2 m / outer 10 m)", &MakeAudioReverbZone },

    { "animation.sequencePlayer",      "Animation", "Sequence Player",      "SequencePlayer. Set sequencePath to a .sequence to play it", &MakeSequencePlayer },
    { "animation.socketAttachment",    "Animation", "Socket Attachment",    "SocketAttachment. Follows a bone or child socket (searches ancestors when target is omitted)", &MakeSocketAttachment },
    { "animation.transformConstraint", "Animation", "Transform Constraint", "TransformConstraint. Constrains to the position, rotation and scale of target", &MakeTransformConstraint },

    { "spline.spline",   "Spline", "Spline",          "Straight spline with 3 points. Edit the control points in the Inspector", &MakeSpline },
    { "spline.follower", "Spline", "Spline Follower", "Cube + SplineFollower. Reference a Spline to make it travel along it", &MakeSplineFollower },

    { "ui.canvas",           "UI", "Canvas",                  "UI root. Once created it becomes the Canvas being edited", &MakeUICanvas, PresetPlace::Screen },
    { "ui.image",            "UI", "Image",                   "White 100x100 UIImage", &MakeUIImage, PresetPlace::UIElement },
    { "ui.text",             "UI", "Text",                    "White 42 px UIText", &MakeUIText, PresetPlace::UIElement },
    { "ui.button",           "UI", "Button",                  "Standard setup of background Image + Button + child Label", &MakeUIButton, PresetPlace::UIElement, 2 },
    { "ui.toggle",           "UI", "Toggle",                  "24x24 Image + Toggle + child Label. The look of isOn is added by script", &MakeUIToggle, PresetPlace::UIElement, 2 },
    { "ui.slider",           "UI", "Slider",                  "200x20 Image + Slider. The Image's fillAmount changes with the value", &MakeUISlider, PresetPlace::UIElement },
    { "ui.inputField",       "UI", "Input Field",             "Background Image + InputField + Text. The input is written to the same Text", &MakeUIInputField, PresetPlace::UIElement },
    { "ui.scrollView",       "UI", "Scroll View",             "Background Image + ScrollView + Mask + vertically stacked child Content", &MakeUIScrollView, PresetPlace::UIElement, 2 },
    { "ui.mask",             "UI", "Mask",                    "200x200 Image + Mask. Clips children to a rectangle", &MakeUIMask, PresetPlace::UIElement },
    { "ui.panel",            "UI", "Panel",                   "Semi-transparent background panel covering the screen", &MakeUIPanel, PresetPlace::UIElement },
    { "ui.layoutHorizontal", "UI", "Horizontal Layout Group", "Lays out children horizontally (spacing 8)", &MakeUIHorizontalLayout, PresetPlace::UIElement },
    { "ui.layoutVertical",   "UI", "Vertical Layout Group",   "Lays out children vertically (spacing 8)", &MakeUIVerticalLayout, PresetPlace::UIElement },
    { "ui.layoutGrid",       "UI", "Grid Layout Group",       "Lays out children in 100x100 cells that wrap (spacing 8)", &MakeUIGridLayout, PresetPlace::UIElement },
    { "ui.canvasGroup",      "UI", "Canvas Group",            "CanvasGroup. Fades or disables all UI beneath it together", &MakeUICanvasGroup, PresetPlace::UIElement },
};

} // namespace

std::span<const ObjectPreset> ObjectPresetCatalog()
{
    return std::span<const ObjectPreset>(kPresets, std::size(kPresets));
}

const ObjectPreset* FindObjectPreset(std::string_view id)
{
    for (const ObjectPreset& preset : kPresets) {
        if (preset.id == id) {
            return &preset;
        }
    }
    return nullptr;
}

} // namespace fbzz::editor
