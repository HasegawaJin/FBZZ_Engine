/// @file    SceneRenderResources.hpp
/// @brief   GPU 実行状態の共通リセットと Scene 所有キャッシュの終了境界。
/// @author  Hasegawa Jin
/// @date    2026-09-02
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Reflection/References/Entity.hpp>
namespace fbzz::scene {
class Scene;
struct DoubleBufferedMesh;
struct ParticleEmitter;
struct TerrainComponent;
struct WaterComponent;
/// @brief Scene が持つ GPU 資源をすべて解放する。
/// @param[in,out] scene 対象の Scene。
FBZZ_ENGINE_API void ReleaseSceneOwnedGpuResources(Scene& scene);
/// @brief 個体が持つ GPU 資源を解放する。
/// @param[in,out] scene 対象の Scene。
/// @param[in] id 対象の個体。
FBZZ_ENGINE_API void ReleaseEntityOwnedGpuResources(Scene& scene, EntityID id);
/// @note 再生成するシミュレーション資源だけを返し、描画定数と借用プールは維持する。
FBZZ_ENGINE_API void ReleaseParticleSimulationGpuResources(ParticleEmitter& component);
/// @brief 地形コンポーネントの GPU 資源を解放する。
/// @param[in,out] scene 対象の Scene。
/// @param[in] id 対象の個体。
/// @param[in,out] component 対象のコンポーネント。
FBZZ_ENGINE_API void ReleaseComponentGpuResources(Scene& scene, EntityID id, TerrainComponent& component);
/// @brief 水コンポーネントの GPU 資源を解放する。
/// @param[in,out] scene 対象の Scene。
/// @param[in] id 対象の個体。
/// @param[in,out] component 対象のコンポーネント。
FBZZ_ENGINE_API void ReleaseComponentGpuResources(Scene& scene, EntityID id, WaterComponent& component);
/// @note 個体専用メッシュを捨てる前に、同じ個体の MeshRenderer が持つ非所有参照を切る。
FBZZ_ENGINE_API void UnlinkRuntimeMesh(Scene& scene, EntityID id, const DoubleBufferedMesh& mesh);
/// @brief コンポーネントの GPU 資源を解放する。ResetGpuRuntime、runtime、runtimeMesh の順に使えるものを呼ぶ。
/// @param[in,out] component 対象のコンポーネント。
template<class T>
void ReleaseComponentGpuResources(T& component)
{
    if constexpr (requires { component.ResetGpuRuntime(); }) {
        component.ResetGpuRuntime();
    } else if constexpr (requires { component.runtime.ResetGpuRuntime(); }) {
        component.runtime.ResetGpuRuntime();
    } else if constexpr (requires { component.runtimeMesh.Reset(); }) {
        component.runtimeMesh.Reset();
    }
}
/// @brief 個体専用メッシュとの参照を切ってから、コンポーネントの GPU 資源を解放する。
/// @param[in,out] scene 対象の Scene。
/// @param[in] id 対象の個体。
/// @param[in,out] component 対象のコンポーネント。
template<class T>
void ReleaseComponentGpuResources(Scene& scene, EntityID id, T& component)
{
    if constexpr (requires { component.runtimeMesh; }) {
        UnlinkRuntimeMesh(scene, id, component.runtimeMesh);
    }
    ReleaseComponentGpuResources(component);
}
} // namespace fbzz::scene
