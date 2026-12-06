/// @file    EditableResolveTests.cpp
/// @brief   EditorContext::ResolveEditable が、編集してよい GameObject だけを返す契約。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/EditorContext.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

namespace fbzz::tests {

class EditableResolveTest : public testkit::EditorFixture {
protected:
    void SetUp() override
    {
        EditorFixture::SetUp();
        AttachScene();
    }
};

/// @brief 通常の GameObject はポインター版と EntityID 版のどちらでもそのまま返る。
TEST_F(EditableResolveTest, ReturnsPlainObjectForPointerAndId)
{
    auto& object = AttachedScene()->CreateGameObject("Plain");
    EXPECT_EQ(Context().ResolveEditable(&object), &object);
    EXPECT_EQ(Context().ResolveEditable(object.GetID()), &object);
}

/// @brief null と無効な ID は nullptr になる。
TEST_F(EditableResolveTest, RejectsNullAndInvalidId)
{
    scene::GameObject* none = nullptr;
    EXPECT_EQ(Context().ResolveEditable(none), nullptr);
    EXPECT_EQ(Context().ResolveEditable(scene::EntityID{}), nullptr);
}

/// @brief 実行時生成物は編集対象にならず、解除すると戻る。
TEST_F(EditableResolveTest, RejectsRuntimeGeneratedObject)
{
    auto& object = AttachedScene()->CreateGameObject("Generated");
    object.SetRuntimeGenerated(true);
    EXPECT_EQ(Context().ResolveEditable(&object), nullptr);
    EXPECT_EQ(Context().ResolveEditable(object.GetID()), nullptr);
    object.SetRuntimeGenerated(false);
    EXPECT_EQ(Context().ResolveEditable(&object), &object);
}

/// @brief ロック中の GameObject は編集対象にならず、ロック解除で戻る。
TEST_F(EditableResolveTest, RejectsLockedObject)
{
    auto& object = AttachedScene()->CreateGameObject("Locked");
    Context().ToggleLock(object.GetID());
    EXPECT_EQ(Context().ResolveEditable(&object), nullptr);
    EXPECT_EQ(Context().ResolveEditable(object.GetID()), nullptr);
    Context().ToggleLock(object.GetID());
    EXPECT_EQ(Context().ResolveEditable(&object), &object);
}

/// @brief アクティブなシーンが無いときは、有効な ID でも EntityID 版で nullptr になる。
TEST_F(EditableResolveTest, RejectsIdWithoutActiveScene)
{
    const auto id = AttachedScene()->CreateGameObject("Detached").GetID();
    DetachScene();
    EXPECT_EQ(Context().ResolveEditable(id), nullptr);
}

} // namespace fbzz::tests
