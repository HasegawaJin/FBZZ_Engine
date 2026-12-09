/// @file    SkinningOutputDemand.hpp
/// @brief   GPU 出力需要の診断と、元入力を所有する遅延計算の view 寿命。
/// @author  Hasegawa Jin
/// @date    2026-10-13
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/Systems/Animation/SkinningDemandTypes.hpp>
#include <array>
#include <cstdint>
#include <memory>

#if defined(_WIN32) && defined(FBZZEngine_EXPORTS)
#define FBZZ_SKINNING_DEMAND_API __declspec(dllexport)
#elif defined(_WIN32)
#define FBZZ_SKINNING_DEMAND_API __declspec(dllimport)
#else
#define FBZZ_SKINNING_DEMAND_API
#endif

namespace fbzz::renderer {
class IRenderer;
struct RenderPassOutputs;
}
namespace fbzz::scene {
struct RenderViewInputs;
class GameObject;
struct SkinnedMeshRenderer;
namespace skinning_demand_detail {

struct GpuOutputDemandState;
/// @note OFF は state/observer/捕捉を作らない。未知 native consumer と再入は元の全 dispatch を使う。
/// @see Docs/design/gpu-skinning-demand.md
class GpuOutputDemandScope final {
public:
    /// @param[in] context 需要を観測するビューの文脈。
    /// @param[in,out] out 需要経路が確定したスキニングの統計の書き込み先。スコープより長く生きること。
    /// @param[in] device 準備済みスキニングの backend 照合に使う描画デバイス (文脈の窓口の実体と同じもの)。
    FBZZ_SKINNING_DEMAND_API GpuOutputDemandScope(RenderViewInputs& context, renderer::RenderPassOutputs& out, const renderer::IRenderer& device);
    FBZZ_SKINNING_DEMAND_API ~GpuOutputDemandScope();
    GpuOutputDemandScope(const GpuOutputDemandScope&) = delete;
    GpuOutputDemandScope& operator=(const GpuOutputDemandScope&) = delete;
private:
    std::unique_ptr<GpuOutputDemandState> m_state;
    GpuOutputDemandState* m_previous = nullptr;
};
/// @note 本体とネイティブテストは、同じ需要スコープの定義とスレッドローカル状態を使う。
class OutputDemandScope {
public:
    FBZZ_ENGINE_API explicit OutputDemandScope(const RenderViewInputs& context);
    FBZZ_ENGINE_API ~OutputDemandScope();
    OutputDemandScope(const OutputDemandScope&)=delete;
    OutputDemandScope& operator=(const OutputDemandScope&)=delete;
private:
    const RenderViewInputs* m_previous=nullptr;
};
[[nodiscard]] FBZZ_ENGINE_API bool IsOutputDemandScoped(const RenderViewInputs& context);
/// @note コンポーネントの値だけを読み、GPU 資源取得・コールバック・アセット読込・要求・公開を行わない。
[[nodiscard]] FBZZ_ENGINE_API SceneDemandSnapshot ObserveSceneDemand(const RenderViewInputs& context);
/// @note 既存の境界によるカラー描画の除外は暫定判定であり、処理の省略には使えない。
[[nodiscard]] FBZZ_ENGINE_API Observation ObserveRendererDemand(const RenderViewInputs& context,
    GameObject& object,const SkinnedMeshRenderer& skin,const SceneDemandSnapshot& scene);
}
}
#undef FBZZ_SKINNING_DEMAND_API
