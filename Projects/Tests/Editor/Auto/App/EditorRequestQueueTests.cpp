/// @file    EditorRequestQueueTests.cpp
/// @brief   EditorRequestQueue の積み・取り出し・取り下げ・順序と、アセット Inspector の状態がインスタンスごとに独立することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Editor/EditorRequestQueue.hpp>
#include <Editor/Panels/Inspector/AssetInspectorState.hpp>
#include <Editor/Panels/Inspector/InspectorPanel.hpp>

namespace fbzz::tests {

/// @brief 何も積んでいないキューでは、どの型も取り出せない。
TEST(EditorRequestQueueTest, EmptyQueueHasNothing)
{
    editor::EditorRequestQueue queue;
    EXPECT_EQ(queue.Size(), 0u);
    EXPECT_FALSE(queue.Has<editor::request::RefreshAssetBrowser>());
    EXPECT_FALSE(queue.Take<editor::request::RefreshAssetBrowser>().has_value());
    EXPECT_EQ(queue.Peek<editor::request::RevealAsset>(), nullptr);
}

/// @brief Post した要求は同じ型の Take で 1 回だけ取り出せる。
TEST(EditorRequestQueueTest, TakeReturnsPostedRequestOnce)
{
    editor::EditorRequestQueue queue;
    queue.Post(editor::request::OpenPrefabEdit{ "Assets/A.prefab" });
    const auto first = queue.Take<editor::request::OpenPrefabEdit>();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->path, "Assets/A.prefab");
    EXPECT_FALSE(queue.Take<editor::request::OpenPrefabEdit>().has_value());
    EXPECT_EQ(queue.Size(), 0u);
}

/// @brief Take は他の型の要求を残す。
TEST(EditorRequestQueueTest, TakeLeavesOtherRequests)
{
    editor::EditorRequestQueue queue;
    queue.Post(editor::request::SaveEditorSettings{});
    queue.Post(editor::request::FocusOnSelected{});
    EXPECT_TRUE(queue.Take<editor::request::SaveEditorSettings>().has_value());
    EXPECT_TRUE(queue.Has<editor::request::FocusOnSelected>());
    EXPECT_EQ(queue.Size(), 1u);
}

/// @brief 同じ型を 2 回 Post すると 1 件にまとまり、内容は後の値になる (以前のフラグ・文字列と同じ意味)。
TEST(EditorRequestQueueTest, PostingSameTypeKeepsLatestOnly)
{
    editor::EditorRequestQueue queue;
    queue.Post(editor::request::RevealAsset{ "first", false });
    queue.Post(editor::request::RevealAsset{ "second", true });
    EXPECT_EQ(queue.Size(), 1u);
    const auto taken = queue.Take<editor::request::RevealAsset>();
    ASSERT_TRUE(taken.has_value());
    EXPECT_EQ(taken->path, "second");
    EXPECT_TRUE(taken->select);
}

/// @brief 異なる型は最初に Post された順に並び、同じ型の再 Post でも位置は変わらない。
TEST(EditorRequestQueueTest, DifferentTypesKeepFirstPostOrder)
{
    editor::EditorRequestQueue queue;
    queue.Post(editor::request::OpenBuildOutput{});
    queue.Post(editor::request::RefreshAssetBrowser{});
    queue.Post(editor::request::OpenBuildOutput{});
    ASSERT_EQ(queue.Size(), 2u);
    const std::size_t openBuildOutput =
        editor::request::Request{ editor::request::OpenBuildOutput{} }.index();
    const std::size_t refreshAssetBrowser =
        editor::request::Request{ editor::request::RefreshAssetBrowser{} }.index();
    EXPECT_EQ(queue.KindAt(0), openBuildOutput);
    EXPECT_EQ(queue.KindAt(1), refreshAssetBrowser);
}

/// @brief Cancel は積まれていた要求だけを取り下げ、結果で有無を返す。
TEST(EditorRequestQueueTest, CancelRemovesOnlyRequestedType)
{
    editor::EditorRequestQueue queue;
    queue.Post(editor::request::TeleportCamera{});
    queue.Post(editor::request::SwitchCameraProjection{});
    EXPECT_TRUE(queue.Cancel<editor::request::TeleportCamera>());
    EXPECT_FALSE(queue.Cancel<editor::request::TeleportCamera>());
    EXPECT_TRUE(queue.Has<editor::request::SwitchCameraProjection>());
}

/// @brief Peek は取り出さずに内容を見せ、Clear はすべて捨てる。
TEST(EditorRequestQueueTest, PeekKeepsRequestAndClearDropsAll)
{
    editor::EditorRequestQueue queue;
    queue.Post(editor::request::OpenImportModal{ "Assets/a.fbx" });
    const auto* peeked = queue.Peek<editor::request::OpenImportModal>();
    ASSERT_NE(peeked, nullptr);
    EXPECT_EQ(peeked->path, "Assets/a.fbx");
    EXPECT_EQ(queue.Size(), 1u);
    queue.Clear();
    EXPECT_EQ(queue.Size(), 0u);
}

/// @brief アセット Inspector の状態は、インスタンスが別なら値が共有されない (以前の関数内 static では共有されていた)。
TEST(AssetInspectorStateTest, InstancesDoNotShareState)
{
    editor::AssetInspectorState first;
    editor::AssetInspectorState second;
    first.texture.sliceColumns = 8;
    first.audio.path = "a.wav";
    first.mask.changedOnly = true;
    EXPECT_EQ(second.texture.sliceColumns, 1);
    EXPECT_TRUE(second.audio.path.empty());
    EXPECT_FALSE(second.mask.changedOnly);
    EXPECT_EQ(second.vectorField.resolution, 32);
}

/// @brief InspectorPanel は状態を持ち主として生成・破棄できる (前方宣言した状態の破棄がリンクできる)。
TEST(AssetInspectorStateTest, InspectorPanelsAreIndependentObjects)
{
    editor::InspectorPanel first;
    editor::InspectorPanel second;
    EXPECT_STREQ(first.GetWindowName(), second.GetWindowName());
}

} // namespace fbzz::tests
