/// @file    SelectionTests.cpp
/// @brief   選択の書き込み口 (Selection.hpp) が他チャンネルの選択をどう扱うかの契約。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Scene/Scene.hpp>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::tests {

class SelectionTest : public testkit::EditorFixture {
protected:
    using GraphSelection = editor::EditorContext::AnimationGraphSelection;

    /// @brief シーン上の Animator を指す Animation Graph の選択を作る。
    GraphSelection MakeEntityGraphSelection(scene::EntityID id) const
    {
        GraphSelection selection;
        selection.type = GraphSelection::Type::State;
        selection.entityId = id;
        selection.stateIndex = 0;
        selection.layerName = "Layer";
        return selection;
    }

    /// @brief .animcontroller ドキュメントを指す Animation Graph の選択を作る。
    GraphSelection MakeAssetGraphSelection() const
    {
        GraphSelection selection;
        selection.type = GraphSelection::Type::State;
        selection.assetPath = "C:/Project/Assets/a.animcontroller";
        selection.stateIndex = 1;
        return selection;
    }
};

/// @brief アセットを選ぶと GameObject の選択とシーン側の Animation Graph 選択が落ちる。
TEST_F(SelectionTest, SelectAssetDropsEntityAndEntityBoundGraphSelection)
{
    auto& target = AttachScene();
    const scene::EntityID id = target.CreateGameObject("A").GetID();
    auto& ctx = Context();
    editor::SelectEntity(ctx, id, editor::SelectionReveal::Skip);
    editor::SelectAnimationGraphNode(ctx, MakeEntityGraphSelection(id));

    editor::SelectAsset(ctx, "C:/Project/Assets/a.mat");

    EXPECT_EQ(ctx.selectedAssetPath, "C:/Project/Assets/a.mat");
    EXPECT_TRUE(ctx.selectedEntities.empty());
    EXPECT_EQ(ctx.animationGraphSelection.type, GraphSelection::Type::None);
}

/// @brief アセットを選んでも、開いているコントローラードキュメントの選択は残る。
TEST_F(SelectionTest, SelectAssetKeepsControllerDocumentGraphSelection)
{
    auto& ctx = Context();
    editor::SelectAnimationGraphNode(ctx, MakeAssetGraphSelection());

    editor::SelectAsset(ctx, "C:/Project/Assets/a.mat");

    EXPECT_EQ(ctx.animationGraphSelection.type, GraphSelection::Type::State);
    EXPECT_EQ(ctx.animationGraphSelection.assetPath, "C:/Project/Assets/a.animcontroller");
}

/// @brief 空パスのアセット選択は解除であり、GameObject の選択を落とさない。
TEST_F(SelectionTest, SelectEmptyAssetOnlyClearsAssetChannel)
{
    auto& target = AttachScene();
    const scene::EntityID id = target.CreateGameObject("A").GetID();
    auto& ctx = Context();
    editor::SelectEntity(ctx, id, editor::SelectionReveal::Skip);
    ctx.selectedAssetPath = "C:/Project/Assets/a.mat";

    editor::SelectAsset(ctx, std::string{});

    EXPECT_TRUE(ctx.selectedAssetPath.empty());
    ASSERT_EQ(ctx.selectedEntities.size(), 1u);
    EXPECT_EQ(ctx.selectedEntities.front(), id);
}

/// @brief GameObject を選ぶとアセット選択と Animation Graph 選択を奪う。
TEST_F(SelectionTest, SelectEntityClaimsAssetAndGraphChannels)
{
    auto& target = AttachScene();
    const scene::EntityID id = target.CreateGameObject("A").GetID();
    auto& ctx = Context();
    ctx.selectedAssetPath = "C:/Project/Assets/a.mat";
    editor::SelectAnimationGraphNode(ctx, MakeAssetGraphSelection());

    editor::SelectEntity(ctx, id, editor::SelectionReveal::Skip);

    EXPECT_TRUE(ctx.selectedAssetPath.empty());
    EXPECT_EQ(ctx.animationGraphSelection.type, GraphSelection::Type::None);
    ASSERT_EQ(ctx.selectedEntities.size(), 1u);
    EXPECT_EQ(ctx.selectedEntities.front(), id);
}

/// @brief 無効な EntityID の選択は解除であり、アセット選択を奪わない。
TEST_F(SelectionTest, SelectInvalidEntityKeepsAssetSelection)
{
    auto& ctx = Context();
    ctx.selectedAssetPath = "C:/Project/Assets/a.mat";

    editor::SelectEntity(ctx, scene::EntityID{}, editor::SelectionReveal::Skip);
    editor::SelectEntities(ctx, {}, editor::SelectionReveal::Skip);

    EXPECT_EQ(ctx.selectedAssetPath, "C:/Project/Assets/a.mat");
}

/// @brief Play の開始・終了後の復元はアセット選択を奪わず、シーン側の Graph 選択だけ落とす。
TEST_F(SelectionTest, RestoreEntitySelectionKeepsAssetChannel)
{
    auto& target = AttachScene();
    const scene::EntityID a = target.CreateGameObject("A").GetID();
    const scene::EntityID b = target.CreateGameObject("B").GetID();
    auto& ctx = Context();
    ctx.selectedAssetPath = "C:/Project/Assets/a.mat";
    editor::SelectAnimationGraphNode(ctx, MakeEntityGraphSelection(a));

    editor::RestoreEntitySelection(ctx, {a, b});

    EXPECT_EQ(ctx.selectedAssetPath, "C:/Project/Assets/a.mat");
    EXPECT_EQ(ctx.animationGraphSelection.type, GraphSelection::Type::None);
    ASSERT_EQ(ctx.selectedEntities.size(), 2u);
    EXPECT_EQ(ctx.PrimarySelected(), a);
}

/// @brief Animation Graph の選択の公開・解除・レイヤー改名は他チャンネルに触れない。
TEST_F(SelectionTest, AnimationGraphSelectionDoesNotTouchOtherChannels)
{
    auto& target = AttachScene();
    const scene::EntityID id = target.CreateGameObject("A").GetID();
    auto& ctx = Context();
    editor::SelectEntity(ctx, id, editor::SelectionReveal::Skip);

    editor::SelectAnimationGraphNode(ctx, MakeEntityGraphSelection(id));
    editor::RenameAnimationGraphSelectionLayer(ctx, "Other", "X");
    EXPECT_EQ(ctx.animationGraphSelection.layerName, "Layer");
    editor::RenameAnimationGraphSelectionLayer(ctx, "Layer", "Renamed");
    EXPECT_EQ(ctx.animationGraphSelection.layerName, "Renamed");
    EXPECT_EQ(ctx.selectedEntities.size(), 1u);

    editor::ClearAnimationGraphSelection(ctx);
    EXPECT_EQ(ctx.animationGraphSelection.type, GraphSelection::Type::None);
    EXPECT_TRUE(ctx.animationGraphSelection.layerName.empty());
    EXPECT_EQ(ctx.selectedEntities.size(), 1u);
}

/// @brief Inspector の表示対象はアセット選択が GameObject 選択より優先される。
TEST_F(SelectionTest, InspectorResolvesAssetAfterSelectAsset)
{
    auto& target = AttachScene();
    const scene::EntityID id = target.CreateGameObject("A").GetID();
    auto& ctx = Context();
    editor::SelectEntity(ctx, id, editor::SelectionReveal::Skip);
    EXPECT_EQ(ctx.ResolveInspectorSelection().type, editor::EditorContext::InspectorSelection::Type::Entity);

    editor::SelectAsset(ctx, "C:/Project/Assets/a.mat");

    EXPECT_EQ(ctx.ResolveInspectorSelection().type, editor::EditorContext::InspectorSelection::Type::Asset);
}

} // namespace fbzz::tests
