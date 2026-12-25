/// @file    SceneOverlayCatalogTests.cpp
/// @brief   重ねる表示の一覧が、操作の登録簿・用途別の組み合わせと食い違わない契約。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Viewport/SceneOverlayCatalog.hpp>
#include <set>
#include <string>
#include <string_view>

namespace fbzz::tests {

class SceneOverlayCatalogTest : public testkit::EditorFixture {
protected:
    editor::OperatorRegistry m_registry; ///< 重ねる表示の操作を登録した登録簿。
    editor::UndoStack m_undo; ///< 操作の呼び出しに渡す履歴。

    void SetUp() override
    {
        EditorFixture::SetUp();
        editor::RegisterRenderOperators(m_registry);
        editor::ApplySceneOverlayPreset(Context(), "standard");
    }

    editor::OpResult Invoke(const char* id, const editor::OpArgs& args = {})
    {
        editor::OpContext context{Context(), m_undo};
        return m_registry.Invoke(id, context, args);
    }

    bool IsVisible(std::string_view key)
    {
        for (const auto& overlay : editor::SceneOverlays()) {
            if (key == overlay.key) {
                return overlay.value(Context());
            }
        }
        ADD_FAILURE() << "unknown overlay " << key;
        return false;
    }
};

/// @brief Every overlay has unique ids and stays next to its group.
TEST_F(SceneOverlayCatalogTest, EveryOverlayHasUniqueIdsAndStaysNextToItsGroup)
{
    std::set<std::string> keys;
    std::set<std::string> operators;
    auto group = editor::SceneOverlayGroup::GENERAL;
    for (const auto& overlay : editor::SceneOverlays()) {
        SCOPED_TRACE(overlay.key);
        EXPECT_TRUE(keys.insert(overlay.key).second);
        EXPECT_TRUE(operators.insert(overlay.operatorId).second);
        EXPECT_LE(group, overlay.group);
        EXPECT_TRUE(overlay.parentKey == nullptr || keys.contains(overlay.parentKey));
        EXPECT_TRUE(overlay.coveredByKey == nullptr || editor::FindSceneOverlay(overlay.coveredByKey) != nullptr);
        EXPECT_EQ(editor::FindSceneOverlay(overlay.key), &overlay);
        group = overlay.group;
    }
}

/// @brief Every overlay can be toggled through its operator and reads the same value.
TEST_F(SceneOverlayCatalogTest, EveryOverlayCanBeToggledThroughItsOperatorAndReadsTheSameValue)
{
    for (const auto& overlay : editor::SceneOverlays()) {
        SCOPED_TRACE(overlay.operatorId);
        const auto* op = m_registry.Find(overlay.operatorId);
        ASSERT_NE(op, nullptr);
        for (const bool enabled : {true, false}) {
            editor::OpArgs args;
            args.Set("enabled", enabled);
            ASSERT_TRUE(Invoke(overlay.operatorId, args).ok);
            EXPECT_EQ(overlay.value(Context()), enabled);
            EXPECT_EQ(op->checked(editor::OpContext{Context(), m_undo}, {}), enabled);
        }
    }
}

/// @brief Counts only the overlays that are not usually shown.
TEST_F(SceneOverlayCatalogTest, CountsOnlyTheOverlaysThatAreNotUsuallyShown)
{
    EXPECT_TRUE(IsVisible("grid"));
    EXPECT_EQ(editor::CountExtraSceneOverlays(Context()), 0);

    Context().showSkeleton = true;
    Context().showGrid = false;

    EXPECT_EQ(editor::CountExtraSceneOverlays(Context()), 1);
}

/// @brief A preset replaces leftovers and keeps the drawing preference of a hidden parent.
TEST_F(SceneOverlayCatalogTest, PresetReplacesLeftoversAndKeepsTheDrawingPreferenceOfAHiddenParent)
{
    Context().showSkeleton = true;
    Context().skeletonSelectedOnly = false;
    editor::OpArgs args;
    args.Set("preset", std::string("collision"));
    ASSERT_TRUE(Invoke("viewport.overlays.preset", args).ok);

    EXPECT_TRUE(IsVisible("colliders"));
    EXPECT_TRUE(IsVisible("grid"));
    EXPECT_FALSE(IsVisible("skeleton"));
    EXPECT_FALSE(IsVisible("navMesh"));
    EXPECT_FALSE(Context().skeletonSelectedOnly);
    EXPECT_TRUE(editor::IsSceneOverlayPresetActive(Context(), "collision"));
    EXPECT_FALSE(editor::IsSceneOverlayPresetActive(Context(), "standard"));

    ASSERT_TRUE(editor::ApplySceneOverlayPreset(Context(), "none"));
    EXPECT_FALSE(IsVisible("grid"));
    EXPECT_TRUE(editor::IsSceneOverlayPresetActive(Context(), "none"));
}

/// @brief Options of a parent are not counted as overlays, and hidden collider kinds are reported.
TEST_F(SceneOverlayCatalogTest, ReportsHiddenColliderKindsWithoutCountingOptions)
{
    auto& filter = Context().projectSettings.debugView.colliderFilter;
    filter = {};
    EXPECT_EQ(editor::CountHiddenColliderKinds(Context()), 0);

    filter.selectedOnly = true;
    filter.terrain = false;
    filter.sleepingBodies = false;

    EXPECT_EQ(editor::CountHiddenColliderKinds(Context()), 2);
    EXPECT_EQ(editor::CountExtraSceneOverlays(Context()), 0);
    filter = {};
}

/// @brief An unknown preset changes nothing.
TEST_F(SceneOverlayCatalogTest, UnknownPresetChangesNothing)
{
    Context().showRagdoll = true;

    EXPECT_FALSE(editor::ApplySceneOverlayPreset(Context(), "missing"));

    EXPECT_TRUE(IsVisible("ragdoll"));
    EXPECT_FALSE(editor::IsSceneOverlayPresetActive(Context(), "missing"));
}

} /// @note namespace fbzz::tests
