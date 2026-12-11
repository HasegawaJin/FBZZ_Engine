/// @file    SelectionPasses.hpp
/// @brief   選択マスクと輪郭を描くパスを宣言する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Rendering/Passes/RenderPassWith.hpp>
#include <Engine/Rendering/Passes/SceneViewState.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Graphics/Frame/Passes/Context/RenderEnvironmentState.hpp>
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Frame/Passes/Context/RenderPassResourceAccess.hpp>
#include <Graphics/Frame/Passes/Context/RenderViewState.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/PassResources.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <algorithm>
#include <span>
#include <unordered_set>

namespace fbzz::renderer { struct RenderSettings; }

namespace fbzz::renderer { struct RenderPassOutputs; }
namespace fbzz::scene {

struct RenderViewInputs;
class GameObject;

/// @brief 選択オブジェクトのシルエットを選択マスクへ描くパス。
/// @note 本体は res.Target(...) から引くので PassResources を受け取る。
/// @note scene::RenderPassWith で書いたパス。選択の輪郭を描かないビューでは IsEnabled が false を返し、走らない。
class SelectionMaskPass final : public RenderPassWith<SelectionMaskPass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。
    struct Plan {
        const renderer::RenderSelectionState& selection; ///< 選択の輪郭を描くビューか (selectionOutlineEnabled)。
        const renderer::RenderWaterState& water; ///< 水の媒質アトラスを読む見込みか (waterMediumPlanned)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const renderer::ViewCore& core; ///< 描画の記録・資源・カメラ・描画を許すレイヤー・シーン入力。
        const SceneViewState& view; ///< Scene と UI の設定 (選択された GameObject の走査と、UI の矩形の追記)。
        const renderer::RenderViewLayout& layout; ///< 出力の解像度 (UI の矩形を選択マスクへ書く大きさ)。
        const renderer::RenderViewResources& resources; ///< このビューの資源 (水の媒質の表)。
        const renderer::RenderEnvironmentState& environment; ///< IBL・ライトプローブ・面撮影の b8。
        const renderer::RenderPassResourceAccess& access; ///< パス資源への経路。
        const renderer::RenderScreenSpaceState& screenSpace; ///< 画面空間 AO・接触影の出力と、GBuffer の深度が書き終わっているか (前方描画の束縛が読む)。
        const renderer::RenderWaterState& water; ///< 水の媒質を使うか (選択された水面の切り取りに使う)。
        const renderer::SSRSettings& ssr; ///< 水面のカメラ定数へ渡す SSR の有効フラグ。
        const renderer::SelectionSettings& selection; ///< 選択された物体の一覧。
        const renderer::RenderSelectionState& selectionState; ///< 選択の輪郭を描くビューか (selectionOutlineEnabled)。
    };

    std::string_view Name() const override { return "SelectionMask"; }
    FBZZ_ENGINE_API bool IsEnabled(const Plan& plan) const;
    FBZZ_ENGINE_API void Setup(renderer::PassBuilder& builder, const Plan& plan) const;
    FBZZ_ENGINE_API void Run(renderer::PassResources& resources, const Inputs& in, renderer::RenderPassOutputs& out);
};

/// @note 描画パスは選択リストの不変スナップショットを読み、大量選択時の所属判定を描画間で共有する。
class RenderSelectionLookup {
public:
    explicit RenderSelectionLookup(std::span<const renderer::RenderSelectionID> selected) : m_selected(selected)
    {
        if (selected.size() <= 8) {
            return;
        }
        m_keys.reserve(selected.size());
        for (const auto& id : selected) {
            m_keys.insert(Key(id.index, id.generation));
        }
    }

    [[nodiscard]] bool Contains(EntityID id) const
    {
        if (!id.IsValid()) {
            return false;
        }
        if (!m_keys.empty()) {
            return m_keys.contains(Key(id.index, id.generation));
        }
        return std::any_of(m_selected.begin(), m_selected.end(), [&](const auto& selected) {
            return selected.index == id.index && selected.generation == id.generation;
        });
    }

private:
    static uint64_t Key(uint32_t index, uint32_t generation) { return (uint64_t(generation) << 32) | index; }
    std::span<const renderer::RenderSelectionID> m_selected;
    std::unordered_set<uint64_t> m_keys;
};

/// @note PassResources を先頭で受ける理由: RT は «申告した名前» からしか引けない。ctx の資源を直接触れる限り、申告と束縛は別々に書き換えられてしまう。
FBZZ_ENGINE_API void ExecuteSelectionOutlinePass(renderer::PassResources& res, const RenderViewInputs& ctx);

} // namespace fbzz::scene
