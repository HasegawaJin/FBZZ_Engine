/// @file    SceneManager.cpp
/// @brief   Scene 遷移と System 更新順の管理。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note 登録済み Scene をアクティブ化し、フレーム境界で LoadScene を適用する。
/// @note RenderSystem は BeginFrame / EndFrame の都合でゲームループ側から呼ぶ。
#include "Engine/Scene/SceneManager.hpp"
#include "Engine/Core/Platform/Cursor.hpp"
#include "Engine/Core/Timing/Time.hpp"
#include "Engine/Scene/Prefab/PrefabPool.hpp"
#include "Engine/Scene/Serialization/SceneSerializer.hpp"
#include <Engine/Scene/World/WorldPartition.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>
#include "Engine/Scene/Fields/FlowFieldSystem.hpp"
#include "Engine/Scene/Systems/Transform/TransformSystem.hpp"
#include "Engine/Scene/Systems/Navigation/NavMeshBakeSystem.hpp"
#include "Engine/Scene/Systems/Navigation/NavMeshSensorSystem.hpp"
#include "Engine/Scene/Systems/Navigation/NavMeshPatrolSystem.hpp"
#include "Engine/Scene/Systems/AI/BehaviorTreeSystem.hpp"
#include "Engine/Scene/Systems/Navigation/NavigationSystem.hpp"
#include "Engine/Scene/Systems/Physics/PhysicsSystem.hpp"
#include "Engine/Scene/Systems/Physics/ClothSystem.hpp"
#include "Engine/Scene/Systems/Scripting/ScriptSystem.hpp"
#include "Engine/Scene/Systems/Animation/AnimatorSystem.hpp"
#include "Engine/Scene/Systems/Animation/IKSystem.hpp"
#include "Engine/Scene/Systems/Physics/RagdollSystem.hpp"
#include "Engine/Scene/Systems/Animation/SpringBoneSystem.hpp"
#include "Engine/Scene/Systems/Gameplay/LifetimeSystem.hpp"
#include "Engine/Scene/Systems/Audio/AudioSystem.hpp"
#include "Engine/Scene/Systems/Geometry/LODSystem.hpp"
#include "Engine/Scene/Systems/UI/UIAnimatorSystem.hpp"
#include "Engine/Scene/Systems/UI/UIAudioSystem.hpp"
#include "Engine/Scene/Systems/VFX/ParticleSimulationSystem.hpp"
#include "Engine/Scene/Systems/Environment/WeatherSystem.hpp"
#include "Engine/Scene/Systems/Water/WaterSystem.hpp"
#include <Engine/Scene/Systems/Water/WaterInteractionSystem.hpp>
#include "Engine/Scene/Systems/Animation/SequenceSystem.hpp"
#include "Engine/Scene/Systems/VFX/VFXSystem.hpp"
#include "Engine/Scene/Systems/VFX/VFXBeamSystem.hpp"
#include "Engine/Scene/Systems/VFX/VFXLineSystem.hpp"
#include "Engine/Scene/Systems/Lighting/LightFlickerSystem.hpp"
#include "Engine/Scene/Systems/Gameplay/GameplayComponentSystems.hpp"
#include "Engine/Scene/Systems/Geometry/RuntimeMeshSystem.hpp"
#include "Graphics/Renderer/Resources/ResourceManager.hpp"
#include "Engine/Asset/AssetDatabase.hpp"
#include "Engine/Scene/Serialization/SceneAssetReferences.hpp"
#include <Core/Util/FileSystem.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <fstream>
#include <iterator>
#include <string>
#include <cassert>

namespace fbzz::scene {

SceneManager::SceneManager()
{
    BuildScheduler();
}

void SceneManager::BuildScheduler()
{
    // 同じ Phase の明示順は OrderingHints が決め、順序のない競合は下記の登録順で解く。
    m_scheduler.ConfigurePhase(Phase::Physics, { .fixedStep = true, .hz = 60, .maxCatchUp = 8.0f });

    // スクリプト前の更新。
    m_scheduler.AddSystem<TransformEditorPreview>();
    m_scheduler.AddSystem<NavMeshBakeSystem>();

    // スクリプトの更新。
    m_scheduler.AddSystem<ScriptSystem>();

    // 物理前の更新。
    m_scheduler.AddSystem<TransformPrePhysics>();
    // ワールド姿勢が確定した直後に流れを集め、物理が読む前に確定させる。
    m_scheduler.AddSystem<FlowFieldSystem>();

    // FixedUpdate が指定した力・姿勢を同じ固定刻みの PhysicsSystem が読み、ClothSystem がその結果を使う。
    m_scheduler.AddSystem<FixedScriptSystem>();
    m_scheduler.AddSystem<PhysicsSystem>();
    m_scheduler.AddSystem<ClothSystem>();

    // 物理後の更新。
    m_scheduler.AddSystem<TransformPostPhysics>();
    m_scheduler.AddSystem<WaterSystem>();

    // Sensor → BehaviorTree → Patrol → Navigation。巡回判断は BehaviorTree が同じフレームで設定した追跡先を読む。
    m_scheduler.AddSystem<NavMeshSensorSystem>();
    m_scheduler.AddSystem<BehaviorTreeSystem>();
    m_scheduler.AddSystem<NavMeshPatrolSystem>();
    m_scheduler.AddSystem<NavigationSystem>();

    m_scheduler.AddSystem<LateScriptSystem>();
    // 同じフレームで VFX と Audio が設定を読めるよう、Sequence を先に評価する。
    m_scheduler.AddSystem<SequenceSystem>();
    m_scheduler.AddSystem<VFXSystem>();
    m_scheduler.AddSystem<VFXBeamSystem>();
    m_scheduler.AddSystem<VFXLineSystem>();
    // 明滅は VFXLightEnvelope と同じ intensity を書くため、VFX の後に適用する。
    m_scheduler.AddSystem<LightFlickerSystem>();
    // UI の効果音は AudioSystem より前に積む (OrderingHints が実際の順を決める)。
    m_scheduler.AddSystem<UIAudioSystem>();
    m_scheduler.AddSystem<AudioSystem>();

    // 後始末。
    m_scheduler.AddSystem<LifetimeSystem>();
    m_scheduler.AddSystem<WaterInteractionSystem>();
    m_scheduler.AddSystem<FlushDestroyQueueSystem>();

    // 描画用 world を更新し、LOD と Animator がその姿勢を使う。IK は Animator の結果に適用する。
    m_scheduler.AddSystem<UIAnimatorSystem>();
    m_scheduler.AddSystem<TransformLateUpdate>();
    m_scheduler.AddSystem<LODSystem>();
    m_scheduler.AddSystem<AnimatorSystem>();
    m_scheduler.AddSystem<IKSystem>();
    // 揺れものは IK が確定した姿勢を静止姿勢として読むので、必ず IK より後。
    m_scheduler.AddSystem<SpringBoneSystem>();
    // ラグドールは «倒れる数秒» だけ骨を丸ごと持っていく。揺れものより後に置き、
    // 戻り際は揺れ込みの姿勢へブレンドする。
    m_scheduler.AddSystem<RagdollSystem>();
    // 骨姿勢を確定してから、骨を参照する Socket や追従 Camera、表示補助を評価する。
    m_scheduler.AddSystem<ConstraintSystem>();
    m_scheduler.AddSystem<SplineSystem>();
    m_scheduler.AddSystem<CameraRigSystem>();
    m_scheduler.AddSystem<BillboardSystem>();
    m_scheduler.AddSystem<PresentationSystem>();
    // Script が組んだメッシュを GPU へ載せる。Sprite / Line と同じ «CPU で作って
    // LateUpdate で焼く» 経路なので、PresentationSystem の隣に置く。
    m_scheduler.AddSystem<RuntimeMeshSystem>();
    m_scheduler.AddSystem<ClothRenderSystem>();
    // 雨量はパーティクルの発生量を決めるので、シミュレーションより先 (OrderingHints で明示)。
    m_scheduler.AddSystem<WeatherSystem>();
    m_scheduler.AddSystem<ParticleSimulationSystem>();

    const bool built = m_scheduler.Build();
    assert(built && "Built-in System ordering must be valid");
    static_cast<void>(built);
}

void SceneManager::Register(const std::string& name, SceneFactory factory)
{
    m_factories[name] = std::move(factory);
    m_scenePaths.erase(name);
}

void SceneManager::RegisterFromFile(const std::string& name, const std::string& path,
                                    renderer::ResourceManager& resources)
{
    SetResourceManager(&resources);
    Register(name, {});
    m_scenePaths[name] = path;
}

bool SceneManager::AcquireSceneLeases(const std::string& name, asset::AssetPriority priority)
{
    if (auto it = m_sceneLeases.find(name); it != m_sceneLeases.end()) {
        it->second.SetPriority(priority);
        return true;
    }
    const auto pathIt = m_scenePaths.find(name);
    if (pathIt == m_scenePaths.end()) {
        return false;
    }

    std::ifstream file(util::FileSystem::PathFromUtf8(pathIt->second), std::ios::binary);
    if (!file) {
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

    const auto references = CollectSceneAssetReferences(text, [](std::string_view guidRef) {
        return asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(std::string(guidRef)));
    });
    asset::AssetLeaseSet leases(asset::AssetStreamer::Engine());
    asset::AssetRequestOptions options;
    options.priority = priority;
    for (const SceneAssetReference& reference : references) {
        // 拒否 (経路未登録・予算超過) はその分が同期ロードになるだけなので、先読みは続ける。
        if (reference.kind == SceneAssetKind::Texture) {
            options.quality.reset();
        }
        else {
            options.quality = asset::AssetQuality{0};
        }
        (void)leases.Add(StreamTypeNameOf(reference.kind), reference.reference, options);
    }
    m_sceneLeases.emplace(name, std::move(leases));
    return true;
}

bool SceneManager::PrefetchScene(const std::string& name)
{
    return AcquireSceneLeases(name, asset::AssetPriority::Prefetch);
}

asset::AssetLeaseSet::Progress SceneManager::GetScenePrefetchProgress(const std::string& name) const
{
    const auto it = m_sceneLeases.find(name);
    return it != m_sceneLeases.end() ? it->second.GetProgress() : asset::AssetLeaseSet::Progress{};
}

void SceneManager::CancelScenePrefetch(const std::string& name)
{
    if (name == m_activeName) {
        return;
    }
    m_sceneLeases.erase(name);
}

bool SceneManager::LoadScene(const std::string& name)
{
    // 遷移先の名前はシーンやスクリプトが持つデータで、綴り間違いや「まだ作っていないシーン」
    // もありうる。assert だと UI ボタン 1 回でエディタが abort するため、要求を拒否して
    // false を返し、呼び出し側が演出を巻き戻せるようにする。
    if (!m_factories.count(name)) {
        FBZZ_LOG_ERROR("SceneManager: scene '%s' is not registered. "
                       "Check the name and that Assets/Scenes contains it.", name.c_str());
        return false;
    }
    m_pendingLoad = name;
    return true;
}

void SceneManager::SetScene(Scene* scene)
{
    if (m_externalScene && m_externalScene != scene) {
        ClearWaterInteractions(*m_externalScene);
    }
    m_externalScene = scene;
    if (scene) {
        scene->SetResourceManager(GetResourceManager());
    }
    // 外部 Scene を差し直した時点で、遷移で切り替えた名前は実行対象ではなくなる。
    if (scene) {
        m_activeName.clear();
    }
}

void SceneManager::SetResourceManager(renderer::ResourceManager* resources)
{
    m_resourceOwner = resources ? resources->GetInstanceId() : 0;
    if (m_externalScene) {
        m_externalScene->SetResourceManager(resources);
    }
    if (m_active) {
        m_active->SetResourceManager(resources);
    }
}

renderer::ResourceManager* SceneManager::GetResourceManager() const
{
    return renderer::ResourceManager::FindOwner(m_resourceOwner);
}

void SceneManager::ReleaseOwnedScene()
{
    // 外部 Scene と同一実体になることはないが、なった場合に所有していない側を消さない。
    if (m_active && m_active.get() != m_externalScene) {
        ClearWaterInteractions(*m_active);
        // プールの待機列は EntityID を保持するため、Scene を空にする前に捨てる。
        PrefabPool::Clear(*m_active);
        m_active->Clear();
        m_active.reset();
    }
    m_pendingLoad.clear();
    m_activeName.clear();
    // Play 停止: Play 中に読んだシーンの利用権だけを手放す。Editor の要求 (マテリアルの解決口など) は残る。
    m_sceneLeases.clear();
}

void SceneManager::ClearScenes()
{
    // 外部Sceneとowned Sceneは通常別実体だが、同じ実体を二重にClearしないよう比較する。
    Scene* const external = m_externalScene;
    if (external) {
        ClearWaterInteractions(*external);
        // プールの待機列は EntityID を保持するため、Scene を空にする前に捨てる。
        PrefabPool::Clear(*external);
        external->Clear();
    }
    if (m_active && m_active.get() != external) {
        ClearWaterInteractions(*m_active);
        PrefabPool::Clear(*m_active);
        m_active->Clear();
    }

    // owned Scene 自体も DLL ロード中に破棄し、仮想デストラクタの呼び残しを防ぐ。
    m_active.reset();
    m_externalScene = nullptr;
    m_pendingLoad.clear();
    m_activeName.clear();
    m_sceneLeases.clear();
}

void SceneManager::SetPhysicsHz(int hz)
{
    hz = hz < 1 ? 1 : hz;
    m_scheduler.ConfigurePhase(Phase::Physics, { .fixedStep = true, .hz = hz, .maxCatchUp = 8.0f });
}

void SceneManager::SetSimulating(bool simulating)
{
    m_simulating = simulating;
    if (!simulating) {
        m_scheduler.ResetAccumulator();
    }
}

void SceneManager::SetPlaying(bool playing)
{
    m_playing = playing;
}

void SceneManager::SetAudioManager(audio::AudioManager* audioManager)
{
    m_audioManager = audioManager;
}

void SceneManager::SetSingleStep(bool singleStep)
{
    m_scheduler.SetSingleStep(singleStep);
}

Scene* SceneManager::CurrentScene() const
{
    return m_externalScene ? m_externalScene : m_active.get();
}

SystemContext SceneManager::MakeSystemContext(Scene& scene, physics::World& world, float dt) const
{
    SystemContext context{ scene, world, GetResourceManager(), m_audioManager, dt, 0.0f, m_simulating, m_playing };
    context.frameCount        = Time::frameCount;
    context.time              = Time::time;
    context.deltaTime         = Time::deltaTime;
    context.unscaledDeltaTime = Time::unscaledDeltaTime;
    return context;
}

void SceneManager::Update(float dt, physics::World& world)
{
    FBZZ_PROFILE_SCOPE("SceneManager::Update");

    if (!m_pendingLoad.empty()) {
        FBZZ_PROFILE_SCOPE("SceneManager::LoadPendingScene");
        // ロードと検証を現在の Scene の破棄より先に行う。失敗後のフレームでも現在の Scene を使えるようにする。
        const auto factory = m_factories.find(m_pendingLoad);
        if (factory == m_factories.end()) {
            FBZZ_LOG_ERROR("SceneManager: pending scene '%s' is no longer registered.",
                           m_pendingLoad.c_str());
            m_pendingLoad.clear();
            return;
        }

        const auto registeredPath = m_scenePaths.find(m_pendingLoad);
        std::unique_ptr<Scene> nextScene = registeredPath != m_scenePaths.end()
            ? SceneSerializer::Load(registeredPath->second, GetResourceManager())
            : factory->second();
        if (!nextScene) {
            FBZZ_LOG_ERROR("SceneManager: failed to load scene '%s'. Staying in the current scene.",
                           m_pendingLoad.c_str());
            m_pendingLoad.clear();
            return;
        }

        nextScene->SetResourceManager(GetResourceManager());
        // ベイク検証と初回スクリプトが確定済みの world 姿勢を使えるようにする。シミュレーション中は Editor 用の事前同期が走らない。
        FlushWorldTransforms(*nextScene);
        if ((m_simulating || m_playing) && !ValidateStaticControlPointBakes(*nextScene)) {
            FBZZ_LOG_ERROR("SceneManager: stale control-point bake in '%s'. Staying in the current scene.", m_pendingLoad.c_str());
            m_pendingLoad.clear();
            return;
        }

        // 新しい OnStart より前に旧 Scene の終了処理を実行し、登録やカーソルの基底設定を片付ける。
        if (m_active) {
            ClearWaterInteractions(*m_active);
            m_active->Clear();
        }
        core::Cursor::ClearRequests();

        m_active = std::move(nextScene);
        // 前シーンの固定ステップの残時間を新しい盤面へ持ち込まない。
        m_scheduler.ResetAccumulator();
        // LoadScene は明示的な遷移要求なので、新しい owned Scene を外部 Scene より優先する。
        m_externalScene = nullptr;
        const std::string previousName = m_activeName;
        m_activeName    = m_pendingLoad;
        m_pendingLoad.clear();

        // 新しい Scene のリースを先に確保し、共有アセットの利用権を切らさずに旧リースを解放する。
        (void)AcquireSceneLeases(m_activeName, asset::AssetPriority::Visible);
        if (!previousName.empty() && previousName != m_activeName) {
            m_sceneLeases.erase(previousName);
        }
    }

    Scene* scene = CurrentScene();
    if (!scene) {
        return;
    }

    // セルの追加・削除を反映してから、今回の Scene 世代を検証して各 System に渡す。
    UpdateWorldPartitionRuntime(*scene, GetResourceManager(), m_playing || m_simulating);

    if (m_simulating || m_playing) {
        const auto sceneGeneration = scene->GetRenderSceneGeneration();
        if (m_staticBakeValidationScene != sceneGeneration) {
            FlushWorldTransforms(*scene);
            m_staticBakeValidationSucceeded = ValidateStaticControlPointBakes(*scene);
            m_staticBakeValidationScene = sceneGeneration;
        }
        if (!m_staticBakeValidationSucceeded) {
            return;
        }
    } else {
        // 編集を挟んだ後は Play 再開時に検証し直す。
        m_staticBakeValidationScene = 0;
        m_staticBakeValidationSucceeded = true;
    }

    scene->SetResourceManager(GetResourceManager());
    m_scheduler.Update(MakeSystemContext(*scene, world, dt));
}

void SceneManager::LateUpdate(float dt, physics::World& world)
{
    FBZZ_PROFILE_SCOPE("SceneManager::LateUpdate");

    Scene* scene = CurrentScene();
    if (!scene) {
        return;
    }

    // Update が拒否した世代の Scene は、描画用の System 更新にも渡さない。
    if ((m_simulating || m_playing) && m_staticBakeValidationScene == scene->GetRenderSceneGeneration()
        && !m_staticBakeValidationSucceeded) {
        return;
    }

    scene->SetResourceManager(GetResourceManager());
    m_scheduler.LateUpdate(MakeSystemContext(*scene, world, dt));
}

Scene* SceneManager::GetActive()
{
    // Editor の外部 Scene と Standalone の owned Scene を同じ取得 API で扱う。
    return CurrentScene();
}

}
