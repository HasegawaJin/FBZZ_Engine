/// @file    SelectionPasses.hpp
/// @brief   選択マスクと輪郭を描くパスを宣言する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Rendering/Passes/IRenderPass.hpp>
#include <Engine/Reflection/References/Entity.hpp>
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

/// @note 選択オブジェクトのシルエット。
/// @note 本体は res.Target(...) から引くので PassResources を受け取る。
class SelectionMaskPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "SelectionMask"; }
    FBZZ_ENGINE_API void Setup(renderer::PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, const RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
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

/// @note PassResources を先頭で受ける理由: RT は «申告した名前» からしか引けない。ctx.handles を直接触れる限り、申告と束縛は別々に書き換えられてしまう。
FBZZ_ENGINE_API void ExecuteSelectionMaskPass(renderer::PassResources& res, const RenderViewInputs& ctx, renderer::RenderPassOutputs& out);
FBZZ_ENGINE_API void ExecuteSelectionOutlinePass(renderer::PassResources& res, const RenderViewInputs& ctx);

} // namespace fbzz::scene
