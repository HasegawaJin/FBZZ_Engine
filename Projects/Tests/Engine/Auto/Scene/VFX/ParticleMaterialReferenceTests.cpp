/// @file    ParticleMaterialReferenceTests.cpp
/// @brief   粒子の材質を引き直さずに使い回しても、参照先と中身の変更がすぐ反映されることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Registry/AssetSession.hpp>
#include <Engine/Core/Scheduler/SystemContext.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/VFX/ParticleSimulationSystem.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Physics/World/World.hpp>
#include <string>

namespace fbzz::tests {

/// @brief 材質の違いは、フリップブックの列数で見分ける。
class ParticleMaterialReferenceTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
        auto& object = m_scene.CreateGameObject("Particle");
        m_emitter = &object.AddComponent<scene::ParticleEmitter>();
        m_emitter->settings.simulationMode = scene::ParticleSimulationMode::Cpu;
        m_emitter->settings.receiveFlowFields = false;
        m_emitter->settings.emitRate = 0.0f;
    }

    /// @brief 列数を指定した粒子材質をファイルへ書く。
    /// @return 書いたファイルのパス。
    std::string Write(const char* name, int columns)
    {
        asset::MaterialAssetAuthoring material;
        material.renderPath = asset::RenderPath::Particle;
        material.particle.flipbook.spriteColumns = columns;
        const auto path = m_temp.File(name).generic_string();
        EXPECT_TRUE(asset::SaveMaterialAssetToFile(path, material));
        return path;
    }

    /// @brief 1 フレーム進め、粒子が取り込んだ材質の列数を返す。
    int ColumnsAfterUpdate()
    {
        SystemContext context{m_scene, m_world, nullptr, nullptr, 1.0f / 60.0f, 0, true, true};
        context.frameCount = ++m_frame;
        m_system.Update(context);
        return m_emitter->runtime.material.flipbook.spriteColumns;
    }

    testkit::TempDir m_temp{"particle-material-reference"}; ///< 材質の書き出し先。
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない描画器。
    renderer::ResourceManager m_resources{m_device}; ///< アセットが使う資源の管理。
    asset::AssetSession m_assets{m_resources, m_temp.Path().generic_string() + "/"}; ///< テストの間だけ有効なアセットの置き場。
    scene::Scene m_scene; ///< 粒子を置くシーン。
    physics::World m_world; ///< 粒子の衝突先。何も置かない。
    scene::ParticleSimulationSystem m_system; ///< 粒子を 1 フレームずつ進めるシステム。
    scene::ParticleEmitter* m_emitter = nullptr; ///< 調べるエミッター。m_scene が所有する。
    uint64_t m_frame = 0; ///< 進めたフレームの数。
};

/// @brief 設定の材質を差し替えると、次のフレームから新しい材質を使う。
TEST_F(ParticleMaterialReferenceTest, ChangedPathIsUsedFromTheNextFrame)
{
    m_emitter->settings.materialPath = Write("First.mat", 2);
    EXPECT_EQ(ColumnsAfterUpdate(), 2);
    EXPECT_EQ(ColumnsAfterUpdate(), 2);
    m_emitter->settings.materialPath = Write("Second.mat", 3);
    EXPECT_EQ(ColumnsAfterUpdate(), 3);
}

/// @brief 同じ材質の中身を書き換えて再インポートすると、次のフレームから新しい中身を使う。
TEST_F(ParticleMaterialReferenceTest, ReloadedContentsAreUsedFromTheNextFrame)
{
    const auto path = Write("Edited.mat", 2);
    m_emitter->settings.materialPath = path;
    ASSERT_EQ(ColumnsAfterUpdate(), 2);
    Write("Edited.mat", 5);
    ASSERT_GT(asset::AssetManager::ReloadPath(path), 0);
    EXPECT_EQ(ColumnsAfterUpdate(), 5);
}

/// @brief 使っている材質が解放されても、次のフレームで読み直す。
TEST_F(ParticleMaterialReferenceTest, UnloadedMaterialIsLoadedAgain)
{
    const auto path = Write("Released.mat", 2);
    m_emitter->settings.materialPath = path;
    ASSERT_EQ(ColumnsAfterUpdate(), 2);
    Write("Released.mat", 4);
    asset::AssetManager::Unload<asset::MaterialAsset>(path);
    EXPECT_EQ(ColumnsAfterUpdate(), 4);
}

/// @brief 読めなかった材質も、後から作って失敗の記録を消せば読み込む。
TEST_F(ParticleMaterialReferenceTest, MissingMaterialIsLoadedAfterItAppears)
{
    const int defaultColumns = asset::ParticleMaterialSettings{}.flipbook.spriteColumns;
    m_emitter->settings.materialPath = m_temp.File("Late.mat").generic_string();
    ASSERT_EQ(ColumnsAfterUpdate(), defaultColumns);
    ASSERT_EQ(ColumnsAfterUpdate(), defaultColumns);
    Write("Late.mat", 6);
    asset::AssetManager::FlushFailed();
    EXPECT_EQ(ColumnsAfterUpdate(), 6);
}

} // namespace fbzz::tests
