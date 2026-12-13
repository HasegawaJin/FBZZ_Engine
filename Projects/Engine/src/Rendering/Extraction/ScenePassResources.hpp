/// @file    ScenePassResources.hpp
/// @brief   シーンの描画中に追加した常駐配置と屈折用の退避先を、シーンの寿命に合わせて返す。
/// @author  Hasegawa Jin
/// @date    2026-12-13
#pragma once
#include "SceneScopedGpuOwner.hpp"
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <cstdint>
#include <unordered_map>

namespace fbzz::scene {

/// @brief 同じビューを複数のシーンが使っても、当該世代が作った作業用の描画先だけを追跡する。
struct ScenePassResources {
    using Target = renderer::ResourceHandle<renderer::RenderTargetTag>;
    uint64_t generation = 0; ///< 常駐配置とプレビューの入力に使ったシーン世代。
    std::unordered_map<uint32_t, Target> refractionTargets; ///< ビュー番号ごとの退避先。実体はビューが所有する。

    /// @brief シーンの解放通知または資源管理器のリセットで、この世代だけを片付ける。
    /// @param[in,out] resources 描画に使った資源管理器。
    void ReleaseGpu(renderer::ResourceManager& resources)
    {
        renderer::ReleaseInstanceSceneResources(resources, generation);
        auto* views = resources.Lifetime().TryGetOwnedSystem<renderer::RenderResources>();
        if (!views) {
            return;
        }
        for (const auto& [key, target] : refractionTargets) {
            // ビューを閉じた後や、リサイズで別の描画先へ切り替わった後には触れない。
            const auto* view = views->FindView(key);
            if (view && view->particleSceneColorRT.Handle() == target) {
                views->View(key).particleSceneColorRT.Release(resources);
            }
        }
    }
};

/// @brief 描画したシーンの世代を解放通知と結び付ける。ビュー本体と描画履歴はシーン切替後も維持する。
class ScenePassResourceOwner final : public SceneScopedGpuOwner<ScenePassResources> {
public:
    /// @brief 配置物の世代を登録し、ビューの描画中に作った屈折用の退避先を記録する。
    /// @param[in] generation 描画したシーンの世代。
    /// @param[in] key 資源管理器内のビュー番号。
    /// @param[in] before 描画前の退避先のハンドル。
    /// @param[in] after 描画後の退避先のハンドル。
    void RecordView(uint64_t generation, uint32_t key, ScenePassResources::Target before, ScenePassResources::Target after)
    {
        auto& entry = Acquire(generation);
        entry.generation = generation;
        if (after.IsValid() && before != after) {
            entry.refractionTargets[key] = after;
        }
    }
};

} // namespace fbzz::scene
