/// @file    ParticleMeshShapeSyncTests.cpp
/// @brief   MeshSurface の点群が、CPU 更新の同期段で設定の変更に合わせて作り直されることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/VFX/ParticleSimulationRuntime.hpp>
#include <Physics/World/World.hpp>

namespace fbzz::tests {

class ParticleMeshShapeSyncTest : public testkit::EngineFixture {
protected:
    scene::ParticleEmitter& Create(scene::ParticleEmitterShape shape)
    {
        scene::GameObject& object = m_scene.CreateGameObject("Emitter");
        scene::ParticleEmitter& emitter = object.AddComponent<scene::ParticleEmitter>();
        emitter.settings.simulationMode = scene::ParticleSimulationMode::Cpu;
        emitter.settings.receiveFlowFields = false;
        emitter.settings.emitRate = 0.0f;
        emitter.settings.maxParticles = 8;
        emitter.settings.shape = shape;
        return emitter;
    }
    void Step(uint64_t frame)
    {
        scene::UpdateParticleCpuSimulation(m_scene, m_world, 1.0f / 60.0f, 0.0f, frame);
    }
    scene::Scene m_scene; ///< テスト用のシーン。
    physics::World m_world; ///< 衝突を解決しない空の物理世界。
};

/// @brief MeshSurface のとき、更新の同期段が meshShapeIndex の変更を取り込む。
TEST_F(ParticleMeshShapeSyncTest, MeshSurfacePointsAreRebuiltByTheUpdateStage)
{
    auto& emitter = Create(scene::ParticleEmitterShape::MeshSurface);
    emitter.settings.meshShapeIndex = 3;
    ASSERT_EQ(emitter.runtime.loadedMeshShapeIndex, -2);

    Step(Time::frameCount + 1);
    EXPECT_EQ(emitter.runtime.loadedMeshShapeIndex, 3);

    emitter.settings.meshShapeIndex = 5;
    Step(Time::frameCount + 2);
    EXPECT_EQ(emitter.runtime.loadedMeshShapeIndex, 5);
}

/// @brief MeshSurface でない発生形状では、点群の作り直し (モデルの読み込み) を行わない。
TEST_F(ParticleMeshShapeSyncTest, NonMeshShapesDoNotTouchTheMeshShapeCache)
{
    auto& emitter = Create(scene::ParticleEmitterShape::Point);
    emitter.settings.meshShapeIndex = 3;

    Step(Time::frameCount + 1);
    EXPECT_EQ(emitter.runtime.loadedMeshShapeIndex, -2);
}

} // namespace fbzz::tests
