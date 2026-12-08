/// @file    EditorProjectFileTests.cpp
/// @brief   AI の新規保存先と projectRoot 外の拒否を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Ai/Bus/EditorBusDispatcher.hpp>
#include <Editor/Ai/Bus/EditorBusProtocol.hpp>
#include <Engine/Scene/Serialization/SceneSerializer.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include "../../../../Editor/src/Op/Asset/ProjectFileResolve.hpp"
#include <filesystem>
#include <memory>
#include <string>

namespace fbzz::tests {

class EditorProjectFileTest : public testkit::EditorFixture {
protected:
    void SetUp() override
    {
        EditorFixture::SetUp();
        Context().projectRoot = ProjectRoot().generic_string();
        ASSERT_TRUE(util::dir_util::EnsureDirectory(File("Assets/Scenes")));
    }

    bool Resolve(const std::string& requested, std::filesystem::path& path, std::string& relative)
    {
        return editor::ResolveProjectFile(Context(), requested, path, relative);
    }

    void ExpectRejected(const std::string& requested)
    {
        std::filesystem::path path = "unchanged-output";
        std::string relative = "unchanged-relative";
        EXPECT_FALSE(Resolve(requested, path, relative));
        EXPECT_EQ(path, std::filesystem::path("unchanged-output"));
        EXPECT_EQ(relative, "unchanged-relative");
    }
};

/// @brief Resolves new relative and absolute files without creating them.
TEST_F(EditorProjectFileTest, ResolvesNewRelativeAndAbsoluteFilesWithoutCreatingThem)
{
    const std::string requested = "Assets/Scenes/New.scene";
    ASSERT_FALSE(std::filesystem::exists(File(requested)));
    std::filesystem::path path;
    std::string relative;
    ASSERT_TRUE(Resolve(requested, path, relative));
    EXPECT_EQ(path, File(requested));
    EXPECT_EQ(relative, requested);
    ASSERT_TRUE(Resolve(File(requested).generic_string(), path, relative));
    EXPECT_EQ(path, File(requested));
    EXPECT_EQ(relative, requested);
    EXPECT_FALSE(std::filesystem::exists(path));
}

/// @brief Resolves missing parent directories without creating them.
TEST_F(EditorProjectFileTest, ResolvesMissingParentDirectoriesWithoutCreatingThem)
{
    const std::string requested = "Assets/Scenes/NewFolder/Nested/New.scene";
    ASSERT_FALSE(std::filesystem::exists(File("Assets/Scenes/NewFolder")));
    std::filesystem::path path;
    std::string relative;
    ASSERT_TRUE(Resolve(requested, path, relative));
    EXPECT_EQ(path, File(requested));
    EXPECT_EQ(relative, requested);
    EXPECT_FALSE(std::filesystem::exists(path.parent_path()));
}

/// @brief Resolves existing output and normalizes internal dot dot.
TEST_F(EditorProjectFileTest, ResolvesExistingOutputAndNormalizesInternalDotDot)
{
    const std::string requested = "Assets/Scenes/Existing.scene";
    ASSERT_TRUE(util::file_io::WriteText(File(requested), "existing scene"));
    std::filesystem::path path;
    std::string relative;
    ASSERT_TRUE(Resolve(requested, path, relative));
    EXPECT_EQ(path, File(requested));
    ASSERT_TRUE(Resolve("Assets/Scenes/../Scenes/Existing.scene", path, relative));
    EXPECT_EQ(relative, requested);
    EXPECT_EQ(path, File(requested));
}

/// @brief Rejects parent traversal and absolute external files.
TEST_F(EditorProjectFileTest, RejectsParentTraversalAndAbsoluteExternalFiles)
{
    ExpectRejected("../Outside.scene");
    ExpectRejected("Assets/Scenes/../../../Outside.scene");
    ExpectRejected((ProjectRoot().parent_path() / "Outside.scene").generic_string());
    ExpectRejected(ProjectRoot().generic_string() + "-outside/New.scene");
}

/// @brief Rejects missing inputs without changing outputs.
TEST_F(EditorProjectFileTest, RejectsMissingInputsWithoutChangingOutputs)
{
    ExpectRejected("");
    Context().projectRoot.clear();
    ExpectRejected("Assets/Scenes/New.scene");
}

/// @brief AI save to new file preserves named objects and missing script references.
TEST_F(EditorProjectFileTest, AiSaveToNewFilePreservesNamedObjectsAndMissingScriptReferences)
{
    auto& scene = AttachScene();
    auto& target = scene.CreateGameObject("Player");
    auto& actor = scene.CreateGameObject("Enemy");
    auto& entry = actor.AddComponent<scene::ScriptComponent>().scripts.emplace_back();
    const std::string type = "cs:abababababababababababababababab";
    const std::string fields = "target = '" + target.instanceId + "'\ntargets = ['" + target.instanceId + "', '', 'missing-target']\n";
    entry.serialized = std::make_unique<scene::SerializedScriptData>(scene::SerializedScriptData{type, fields, true});
    Context().saveScenePathImmediate = [this](const std::string& path) {
        if (!scene::SceneSerializer::Save(*AttachedScene(), path)) {
            return false;
        }
        Context().currentScenePath = path;
        Context().sceneDirty = false;
        return true;
    };

    editor::ai::JsonValue payload = editor::ai::JsonValue::MakeObject();
    payload.Set("t", editor::ai::JsonValue("scene.save"));
    payload.Set("path", editor::ai::JsonValue("Assets/Scenes/NewSaved.scene"));
    editor::ai::JsonValue request = editor::ai::JsonValue::MakeObject();
    request.Set("protocol", editor::ai::JsonValue(editor::ai::kEditorProtocol));
    request.Set("id", editor::ai::JsonValue("new-scene-save"));
    request.Set("kind", editor::ai::JsonValue("command"));
    request.Set("dryRun", editor::ai::JsonValue(false));
    request.Set("payload", std::move(payload));
    editor::ai::EditorBusDispatcher dispatcher(Context());
    const std::string response = dispatcher.Handle(editor::ai::SerializeJson(request));
    const auto parsed = editor::ai::ParseJson(response);
    ASSERT_TRUE(parsed.has_value()) << response;
    ASSERT_NE(parsed->Find("ok"), nullptr);
    ASSERT_TRUE(parsed->Find("ok")->AsBool()) << response;
    ASSERT_TRUE(std::filesystem::is_regular_file(File("Assets/Scenes/NewSaved.scene")));

    auto restored = scene::SceneSerializer::Load(File("Assets/Scenes/NewSaved.scene").generic_string(), nullptr);
    ASSERT_NE(restored, nullptr);
    EXPECT_NE(restored->Find("Player"), nullptr);
    auto* restoredActor = restored->Find("Enemy");
    ASSERT_NE(restoredActor, nullptr);
    auto* scripts = restoredActor->GetComponent<scene::ScriptComponent>();
    ASSERT_NE(scripts, nullptr);
    ASSERT_EQ(scripts->scripts.size(), 1u);
    ASSERT_NE(scripts->scripts.front().serialized, nullptr);
    EXPECT_EQ(scripts->scripts.front().serialized->type, type);
    const std::string& restoredFields = scripts->scripts.front().serialized->fieldsToml;
    const std::size_t targetPosition = restoredFields.find(target.instanceId);
    ASSERT_NE(targetPosition, std::string::npos);
    EXPECT_NE(restoredFields.find(target.instanceId, targetPosition + target.instanceId.size()), std::string::npos);
    EXPECT_NE(restoredFields.find("missing-target"), std::string::npos);
}

} /// @note namespace fbzz::tests
