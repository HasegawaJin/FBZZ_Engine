/// @file    WorldAssetOperatorBackedBusTests.cpp
/// @brief   terrain.* / navmesh.bake / audio.control / sprite.* / vfx.generateMotionVectors / asset.import が Operator を呼ぶ薄い口になっていることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note    バスと Operator に同じ操作の実体を 2 つ持たせると、dryRun・Undo・検証が経路ごとに食い違う。ここでは同じ要求を両方の口から行い、状態・履歴・エラーコードが一致することを確かめる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <TestKit/Support/TempDir.hpp>

#include <Editor/Ai/Bus/EditorBusDispatcher.hpp>
#include <Editor/Ai/Bus/EditorBusProtocol.hpp>
#include <Editor/Ai/Serialization/Json.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Scene/Components/Audio/AudioSourceComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace fbzz::tests {
namespace {

using editor::ai::JsonValue;

JsonValue Payload(const std::string& type)
{
    JsonValue payload = JsonValue::MakeObject();
    payload.Set("t", JsonValue(type));
    return payload;
}

JsonValue Vec3Json(float x, float y, float z)
{
    JsonValue array = JsonValue::MakeArray();
    array.Push(JsonValue(x));
    array.Push(JsonValue(y));
    array.Push(JsonValue(z));
    return array;
}

class WorldAssetOperatorBusTest : public testkit::EditorFixture {
protected:
    void SetUp() override
    {
        EditorFixture::SetUp();
        m_scene = &AttachScene();
        Context().undoStack = &m_undo;
        Context().markSceneDirty = [this]() { Context().sceneDirty = true; };
        m_dispatcher = std::make_unique<editor::ai::EditorBusDispatcher>(Context());
    }

    void TearDown() override
    {
        m_dispatcher.reset();
        Context().operators = nullptr;
        Context().undoStack = nullptr;
        Context().markSceneDirty = {};
        Context().projectRoot.clear();
        EditorFixture::TearDown();
    }

    JsonValue Send(const JsonValue& payload, bool dryRun = false)
    {
        JsonValue root = JsonValue::MakeObject();
        root.Set("protocol", JsonValue(editor::ai::kEditorProtocol));
        root.Set("id", JsonValue("world-asset-operator-backed"));
        root.Set("kind", JsonValue("command"));
        root.Set("dryRun", JsonValue(dryRun));
        root.Set("payload", payload);
        const std::string line = m_dispatcher->Handle(editor::ai::SerializeJson(root));
        const std::optional<JsonValue> parsed = editor::ai::ParseJson(line, nullptr);
        EXPECT_TRUE(parsed.has_value()) << line;
        return parsed.has_value() ? *parsed : JsonValue::MakeObject();
    }

    static bool IsOk(const JsonValue& response)
    {
        const JsonValue* ok = response.Find("ok");
        return ok != nullptr && ok->AsBool();
    }

    static std::string ErrorCode(const JsonValue& response)
    {
        const JsonValue* error = response.Find("error");
        const JsonValue* code = error != nullptr ? error->Find("code") : nullptr;
        return code != nullptr ? code->AsString() : std::string{};
    }

    /// @brief 平らな Terrain を持つノードを作る。同じ寸法のものを複数作れば、経路ごとの結果を突き合わせられる。
    scene::GameObject& MakeTerrainNode(const std::string& name)
    {
        scene::GameObject& node = m_scene->CreateGameObject(name);
        auto& terrain = node.AddComponent<scene::TerrainComponent>();
        terrain.Resize(17, 17);
        terrain.InitFlat(0.0f);
        terrain.EnsureSplat();
        return node;
    }

    static scene::TerrainComponent& TerrainOf(scene::GameObject& node)
    {
        return *node.GetComponent<scene::TerrainComponent>();
    }

    JsonValue SculptPayload(const scene::GameObject& node) const
    {
        JsonValue payload = Payload("terrain.sculpt");
        payload.Set("id", JsonValue(node.instanceId));
        payload.Set("position", Vec3Json(16.0f, 0.0f, 16.0f));
        payload.Set("radius", JsonValue(6.0));
        payload.Set("strength", JsonValue(1.0));
        return payload;
    }

    editor::OpResult InvokeSculptOperator(const scene::GameObject& node)
    {
        editor::OpArgs args;
        args.Set("node", node.instanceId);
        args.Set("position", math::Vector3{16.0f, 0.0f, 16.0f});
        args.Set("radius", 6.0f);
        args.Set("strength", 1.0f);
        return editor::InvokeOperator(Context(), "terrain.sculpt", args);
    }

    static float MaxHeight(const scene::TerrainComponent& terrain)
    {
        float maxValue = 0.0f;
        for (const float value : terrain.heightData) {
            maxValue = std::max(maxValue, value);
        }
        return maxValue;
    }

    scene::Scene* m_scene = nullptr; ///< Context に繋いだ、テストが操作するシーン。
    editor::UndoStack m_undo; ///< バスと Operator が編集を記録する履歴。
    editor::OperatorRegistry m_registry; ///< テストごとに必要な Operator だけを登録する登録簿。
    std::unique_ptr<editor::ai::EditorBusDispatcher> m_dispatcher; ///< 検証対象のバス。
};

} // namespace

/// @brief 同じ sculpt をバスと Operator から行うと、地形も Undo も一致する。履歴名は AI 経由だけ区別される。
TEST_F(WorldAssetOperatorBusTest, SculptViaBusAndOperatorProduceTheSameTerrain)
{
    editor::RegisterTerrainOperators(m_registry);
    Context().operators = &m_registry;
    scene::GameObject& viaBus = MakeTerrainNode("Bus");
    scene::GameObject& viaOperator = MakeTerrainNode("Operator");

    const JsonValue response = Send(SculptPayload(viaBus));
    ASSERT_TRUE(IsOk(response)) << editor::ai::SerializeJson(response);
    EXPECT_GT(MaxHeight(TerrainOf(viaBus)), 0.0f);
    EXPECT_EQ(m_undo.GetUndoDescription(), "AI: Sculpt Terrain");

    const editor::OpResult result = InvokeSculptOperator(viaOperator);
    ASSERT_TRUE(result.ok) << result.message;
    EXPECT_EQ(m_undo.GetUndoDescription(), "Sculpt Terrain");
    EXPECT_EQ(TerrainOf(viaBus).heightData, TerrainOf(viaOperator).heightData);

    ASSERT_TRUE(m_undo.Undo());
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(MaxHeight(TerrainOf(viaBus)), 0.0f);
    EXPECT_EQ(MaxHeight(TerrainOf(viaOperator)), 0.0f);
}

/// @brief 登録簿が結線されていない文脈でも、バスは同じ Operator の定義で動く。
TEST_F(WorldAssetOperatorBusTest, BusWorksWithoutAnEditorOperatorRegistry)
{
    ASSERT_EQ(Context().operators, nullptr);
    scene::GameObject& node = MakeTerrainNode("Terrain");
    ASSERT_TRUE(IsOk(Send(SculptPayload(node))));
    EXPECT_GT(MaxHeight(TerrainOf(node)), 0.0f);
    EXPECT_EQ(m_undo.GetHistorySize(), 1u);
}

/// @brief dryRun は Operator を呼んでも地形にも履歴にも触れない。
TEST_F(WorldAssetOperatorBusTest, DryRunLeavesTerrainAndHistoryUntouched)
{
    scene::GameObject& node = MakeTerrainNode("Terrain");

    ASSERT_TRUE(IsOk(Send(SculptPayload(node), true)));
    EXPECT_EQ(MaxHeight(TerrainOf(node)), 0.0f);

    JsonValue hole = Payload("terrain.hole");
    hole.Set("id", JsonValue(node.instanceId));
    hole.Set("position", Vec3Json(16.0f, 0.0f, 16.0f));
    hole.Set("radius", JsonValue(4.0));
    ASSERT_TRUE(IsOk(Send(hole, true)));
    EXPECT_FALSE(TerrainOf(node).IsHoleAtLocal(16.0f, 16.0f));

    JsonValue layer = Payload("terrain.setLayerMaterial");
    layer.Set("id", JsonValue(node.instanceId));
    layer.Set("layer", JsonValue(0));
    const int layersBefore = TerrainOf(node).LayerCount();
    ASSERT_TRUE(IsOk(Send(layer, true)));
    EXPECT_EQ(TerrainOf(node).LayerCount(), layersBefore);

    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

/// @brief editor.transaction は Operator 由来の地形編集を 1 つの Undo 単位へ束ねる。
TEST_F(WorldAssetOperatorBusTest, TransactionGroupsTerrainEditsIntoOneUndoStep)
{
    scene::GameObject& node = MakeTerrainNode("Terrain");
    JsonValue commands = JsonValue::MakeArray();
    commands.Push(SculptPayload(node));
    commands.Push(SculptPayload(node));
    JsonValue transaction = Payload("editor.transaction");
    transaction.Set("label", JsonValue("Group"));
    transaction.Set("cmds", std::move(commands));

    ASSERT_TRUE(IsOk(Send(transaction)));
    EXPECT_GT(MaxHeight(TerrainOf(node)), 0.0f);
    EXPECT_EQ(m_undo.GetHistorySize(), 1u);

    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(MaxHeight(TerrainOf(node)), 0.0f);
}

/// @brief 穴・レイヤーの追加と取り消し。穴は Undo で埋まり、追加した層は Undo で消える。
TEST_F(WorldAssetOperatorBusTest, HoleAndLayerEditsAreUndoable)
{
    scene::GameObject& node = MakeTerrainNode("Terrain");

    JsonValue hole = Payload("terrain.hole");
    hole.Set("id", JsonValue(node.instanceId));
    hole.Set("position", Vec3Json(16.0f, 0.0f, 16.0f));
    hole.Set("radius", JsonValue(4.0));
    const JsonValue holeResponse = Send(hole);
    ASSERT_TRUE(IsOk(holeResponse)) << editor::ai::SerializeJson(holeResponse);
    EXPECT_TRUE(TerrainOf(node).IsHoleAtLocal(16.0f, 16.0f));
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_FALSE(TerrainOf(node).IsHoleAtLocal(16.0f, 16.0f));

    JsonValue layer = Payload("terrain.setLayerMaterial");
    layer.Set("id", JsonValue(node.instanceId));
    layer.Set("layer", JsonValue(TerrainOf(node).LayerCount()));
    const int before = TerrainOf(node).LayerCount();
    ASSERT_TRUE(IsOk(Send(layer)));
    EXPECT_EQ(TerrainOf(node).LayerCount(), before + 1);
    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(TerrainOf(node).LayerCount(), before);
}

/// @brief 失敗の符号は従来のバスの応答と同じ。
TEST_F(WorldAssetOperatorBusTest, TerrainFailuresKeepTheWireErrorCodes)
{
    scene::GameObject& node = MakeTerrainNode("Terrain");

    JsonValue noPosition = Payload("terrain.sculpt");
    noPosition.Set("id", JsonValue(node.instanceId));
    EXPECT_EQ(ErrorCode(Send(noPosition)), "BAD_ARG");

    JsonValue badRadius = SculptPayload(node);
    badRadius.Set("radius", JsonValue(0.0));
    EXPECT_EQ(ErrorCode(Send(badRadius)), "BAD_ARG");

    JsonValue badOp = SculptPayload(node);
    badOp.Set("op", JsonValue("melt"));
    EXPECT_EQ(ErrorCode(Send(badOp)), "BAD_ARG");

    JsonValue farAway = SculptPayload(node);
    farAway.Set("position", Vec3Json(5000.0f, 0.0f, 5000.0f));
    EXPECT_EQ(ErrorCode(Send(farAway)), "NO_TERRAIN");

    JsonValue paint = Payload("terrain.paint");
    paint.Set("id", JsonValue(node.instanceId));
    paint.Set("position", Vec3Json(16.0f, 0.0f, 16.0f));
    EXPECT_EQ(ErrorCode(Send(paint)), "BAD_ARG");
    paint.Set("layer", JsonValue(99));
    EXPECT_EQ(ErrorCode(Send(paint)), "BAD_ARG");
    TerrainOf(node).layerMaterials.clear();
    EXPECT_EQ(ErrorCode(Send(paint)), "NO_LAYER");

    JsonValue fillHole = Payload("terrain.hole");
    fillHole.Set("id", JsonValue(node.instanceId));
    fillHole.Set("position", Vec3Json(16.0f, 0.0f, 16.0f));
    fillHole.Set("erase", JsonValue(true));
    EXPECT_EQ(ErrorCode(Send(fillHole)), "NO_CHANGE");

    JsonValue badErase = fillHole;
    badErase.Set("erase", JsonValue("yes"));
    EXPECT_EQ(ErrorCode(Send(badErase)), "BAD_ARG");

    JsonValue flatRamp = Payload("terrain.ramp");
    flatRamp.Set("id", JsonValue(node.instanceId));
    flatRamp.Set("start", Vec3Json(4.0f, 0.0f, 4.0f));
    flatRamp.Set("end", Vec3Json(4.0f, 5.0f, 4.0f));
    EXPECT_EQ(ErrorCode(Send(flatRamp)), "BAD_ARG");

    JsonValue unknownNode = Payload("terrain.setLayerMaterial");
    unknownNode.Set("id", JsonValue("00000000-0000-4000-8000-000000000000"));
    unknownNode.Set("layer", JsonValue(0));
    EXPECT_EQ(ErrorCode(Send(unknownNode)), "NODE_NOT_FOUND");

    JsonValue badLayer = Payload("terrain.setLayerMaterial");
    badLayer.Set("id", JsonValue(node.instanceId));
    badLayer.Set("layer", JsonValue(99));
    EXPECT_EQ(ErrorCode(Send(badLayer)), "BAD_ARG");

    JsonValue outsideMaterial = Payload("terrain.setLayerMaterial");
    outsideMaterial.Set("id", JsonValue(node.instanceId));
    outsideMaterial.Set("layer", JsonValue(0));
    outsideMaterial.Set("material", JsonValue("Missing.mat"));
    EXPECT_EQ(ErrorCode(Send(outsideMaterial)), "BAD_PATH");

    EXPECT_EQ(m_undo.GetHistorySize(), 0u);

    Context().activeScene = nullptr;
    EXPECT_EQ(ErrorCode(Send(SculptPayload(node))), "NO_SCENE");
    Context().activeScene = m_scene;
}

/// @brief navmesh.bake はバスからも Operator からも同じ Surface へベイクを要求し、dryRun は要求しない。
TEST_F(WorldAssetOperatorBusTest, NavMeshBakeRequestsTheSameSurfacesFromBothRoutes)
{
    editor::RegisterRenderOperators(m_registry);
    Context().operators = &m_registry;
    scene::GameObject& viaBus = m_scene->CreateGameObject("BusSurface");
    viaBus.AddComponent<scene::NavMeshSurfaceComponent>();
    viaBus.GetComponent<scene::NavMeshSurfaceComponent>()->needsBake = false;
    auto* surface = viaBus.GetComponent<scene::NavMeshSurfaceComponent>();

    JsonValue bake = Payload("navmesh.bake");
    bake.Set("id", JsonValue(viaBus.instanceId));
    ASSERT_TRUE(IsOk(Send(bake, true)));
    EXPECT_FALSE(surface->needsBake);
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);

    ASSERT_TRUE(IsOk(Send(bake)));
    EXPECT_TRUE(surface->needsBake);
    EXPECT_EQ(m_undo.GetUndoDescription(), "AI: Bake NavMesh");

    surface->needsBake = false;
    editor::OpArgs args;
    args.Set("surface", viaBus.instanceId);
    const editor::OpResult result = editor::InvokeOperator(Context(), "navmesh.bake_all", args);
    ASSERT_TRUE(result.ok) << result.message;
    EXPECT_TRUE(surface->needsBake);

    Context().activeScene = nullptr;
    EXPECT_EQ(ErrorCode(Send(bake)), "NO_SCENE");
    Context().activeScene = m_scene;

    JsonValue unknown = Payload("navmesh.bake");
    unknown.Set("id", JsonValue("00000000-0000-4000-8000-000000000000"));
    EXPECT_EQ(ErrorCode(Send(unknown)), "NO_NAVMESH_SURFACE");
}

/// @brief audio.control の失敗の符号と、再生要求・取り消し。
TEST_F(WorldAssetOperatorBusTest, AudioControlKeepsTheWireContract)
{
    editor::RegisterEffectOperators(m_registry);
    Context().operators = &m_registry;
    scene::GameObject& node = m_scene->CreateGameObject("Speaker");
    node.AddComponent<scene::AudioSourceComponent>();
    auto* source = node.GetComponent<scene::AudioSourceComponent>();
    source->clipPath.clear();

    JsonValue play = Payload("audio.control");
    play.Set("id", JsonValue(node.instanceId));
    play.Set("action", JsonValue("play"));
    EXPECT_EQ(ErrorCode(Send(play)), "NO_CLIP");

    JsonValue bad = play;
    bad.Set("action", JsonValue("rewind"));
    EXPECT_EQ(ErrorCode(Send(bad)), "BAD_ARG");

    scene::GameObject& plain = m_scene->CreateGameObject("Plain");
    JsonValue missing = play;
    missing.Set("id", JsonValue(plain.instanceId));
    missing.Set("action", JsonValue("stop"));
    EXPECT_EQ(ErrorCode(Send(missing)), "NOT_PRESENT");

    JsonValue stop = play;
    stop.Set("action", JsonValue("stop"));
    ASSERT_TRUE(IsOk(Send(stop, true)));
    EXPECT_FALSE(source->m_pendingStop);
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);

    ASSERT_TRUE(IsOk(Send(stop)));
    EXPECT_TRUE(source->m_pendingStop);
    EXPECT_EQ(m_undo.GetUndoDescription(), "AI: Audio Control");

    source->m_pendingStop = false;
    editor::OpArgs args;
    args.Set("node", node.instanceId);
    args.Set("action", std::string("stop"));
    ASSERT_TRUE(editor::InvokeOperator(Context(), "audio.control", args).ok);
    EXPECT_TRUE(source->m_pendingStop);
    EXPECT_EQ(m_undo.GetUndoDescription(), "Audio Control");
}

/// @brief asset.import はバスと Operator で同じファイルを取り込み、取り込み先は projectRoot の外へ出られない。
TEST_F(WorldAssetOperatorBusTest, AssetImportCopiesThroughTheOperator)
{
    editor::RegisterAssetFileOperators(m_registry);
    Context().operators = &m_registry;
    testkit::TempDir project("asset-import-project");
    testkit::TempDir external("asset-import-external");
    ASSERT_TRUE(project.IsValid());
    ASSERT_TRUE(external.IsValid());
    const std::filesystem::path source = external.File("source.txt");
    {
        std::ofstream file(source);
        file << "payload";
    }
    Context().projectRoot = project.Path().string();

    JsonValue import = Payload("asset.import");
    import.Set("src", JsonValue(source.string()));
    import.Set("dst", JsonValue("Assets/ViaBus.txt"));

    const JsonValue preview = Send(import, true);
    ASSERT_TRUE(IsOk(preview)) << editor::ai::SerializeJson(preview);
    EXPECT_FALSE(std::filesystem::exists(project.File("Assets/ViaBus.txt")));
    const JsonValue* previewResult = preview.Find("result");
    ASSERT_NE(previewResult, nullptr);
    ASSERT_NE(previewResult->Find("dryRun"), nullptr);
    EXPECT_TRUE(previewResult->Find("dryRun")->AsBool());
    ASSERT_NE(previewResult->Find("would"), nullptr);
    EXPECT_EQ(previewResult->Find("would")->AsString(), "asset.import");
    ASSERT_NE(previewResult->Find("dst"), nullptr);
    EXPECT_NE(previewResult->Find("dst")->AsString().find("ViaBus.txt"), std::string::npos);

    const JsonValue response = Send(import);
    ASSERT_TRUE(IsOk(response)) << editor::ai::SerializeJson(response);
    EXPECT_TRUE(std::filesystem::exists(project.File("Assets/ViaBus.txt")));
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);

    editor::OpArgs args;
    args.Set("src", source.string());
    args.Set("dst", std::string("Assets/ViaOperator.txt"));
    ASSERT_TRUE(editor::InvokeOperator(Context(), "asset.import", args).ok);
    EXPECT_TRUE(std::filesystem::exists(project.File("Assets/ViaOperator.txt")));

    JsonValue outside = import;
    outside.Set("dst", JsonValue("../Escaped.txt"));
    EXPECT_EQ(ErrorCode(Send(outside, true)), "BAD_PATH");
    EXPECT_EQ(ErrorCode(Send(outside)), "BAD_PATH");

    JsonValue missing = import;
    missing.Set("src", JsonValue(external.File("missing.txt").string()));
    EXPECT_EQ(ErrorCode(Send(missing, true)), "SRC_NOT_FOUND");

    Context().projectRoot.clear();
    EXPECT_EQ(ErrorCode(Send(import)), "NO_PROJECT");
}

/// @brief sprite.rename はバスと Operator から同じ .meta の結果になり、失敗の符号も保たれる。
TEST_F(WorldAssetOperatorBusTest, SpriteRenameWritesTheMetaAndKeepsTheWireErrorCodes)
{
    editor::RegisterTextureImportOperators(m_registry);
    Context().operators = &m_registry;
    testkit::TempDir project("sprite-rename-project");
    ASSERT_TRUE(project.IsValid());
    Context().projectRoot = project.Path().string();

    const auto makeTexture = [&project](const std::string& name) {
        const std::filesystem::path texture = project.File(name);
        {
            std::ofstream file(texture, std::ios::binary);
            file << "x";
        }
        asset::TextureAsset asset;
        asset.sourcePath = texture.generic_string();
        asset.settings.type = asset::TextureType::Sprite;
        asset.settings.spriteMode = asset::SpriteMode::Multiple;
        asset::SpriteRect sprite;
        sprite.id = "11111111-1111-4111-8111-111111111111";
        sprite.name = "Idle";
        sprite.width = 8;
        sprite.height = 8;
        asset.settings.sprites.push_back(sprite);
        asset::SpriteRect other = sprite;
        other.id = "22222222-2222-4222-8222-222222222222";
        other.name = "Walk";
        other.x = 8;
        asset.settings.sprites.push_back(other);
        EXPECT_TRUE(asset::TexDescSerializer{}.Save(asset, asset::MetaSidecarPath(texture.generic_string())));
        asset::InvalidateTextureImportSettings(texture.generic_string());
        return texture;
    };
    const auto spriteNames = [](const std::filesystem::path& texture) {
        asset::InvalidateTextureImportSettings(texture.generic_string());
        asset::TextureImportSettings settings;
        EXPECT_TRUE(asset::GetCachedTextureImportSettings(texture.generic_string(), settings));
        std::string names;
        for (const asset::SpriteRect& sprite : settings.sprites) {
            names += sprite.name + ",";
        }
        return names;
    };

    const std::filesystem::path viaBus = makeTexture("ViaBus.png");
    const std::filesystem::path viaOperator = makeTexture("ViaOperator.png");

    JsonValue rename = Payload("sprite.rename");
    rename.Set("path", JsonValue("ViaBus.png"));
    rename.Set("sprite", JsonValue("Idle"));
    rename.Set("name", JsonValue("Stand"));
    ASSERT_TRUE(IsOk(Send(rename, true)));
    EXPECT_EQ(spriteNames(viaBus), "Idle,Walk,");
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);

    ASSERT_TRUE(IsOk(Send(rename)));
    EXPECT_EQ(spriteNames(viaBus), "Stand,Walk,");

    editor::OpArgs args;
    args.Set("path", std::string("ViaOperator.png"));
    args.Set("sprite", std::string("Idle"));
    args.Set("name", std::string("Stand"));
    ASSERT_TRUE(editor::InvokeOperator(Context(), "sprite.rename", args).ok);
    EXPECT_EQ(spriteNames(viaOperator), spriteNames(viaBus));

    ASSERT_TRUE(m_undo.Undo());
    EXPECT_EQ(spriteNames(viaOperator), "Idle,Walk,");

    JsonValue duplicate = rename;
    duplicate.Set("sprite", JsonValue("Walk"));
    EXPECT_EQ(ErrorCode(Send(duplicate)), "DUPLICATE_NAME");

    JsonValue unknownSprite = rename;
    unknownSprite.Set("sprite", JsonValue("Missing"));
    EXPECT_EQ(ErrorCode(Send(unknownSprite)), "SPRITE_NOT_FOUND");

    JsonValue unknownTexture = rename;
    unknownTexture.Set("path", JsonValue("Nothing.png"));
    EXPECT_EQ(ErrorCode(Send(unknownTexture)), "ASSET_NOT_FOUND");

    JsonValue noName = rename;
    noName.Set("name", JsonValue(""));
    EXPECT_EQ(ErrorCode(Send(noName)), "BAD_ARG");

    JsonValue noSlicing = Payload("sprite.slice");
    noSlicing.Set("path", JsonValue("ViaBus.png"));
    EXPECT_EQ(ErrorCode(Send(noSlicing)), "DECODE_FAILED");
}

/// @brief vfx.generateMotionVectors はテクスチャが無ければ従来の符号で断る (Scene が無くても動く)。
TEST_F(WorldAssetOperatorBusTest, MotionVectorGenerationFailsWithTheWireErrorCodes)
{
    testkit::TempDir project("motion-vector-project");
    ASSERT_TRUE(project.IsValid());
    Context().projectRoot = project.Path().string();
    Context().activeScene = nullptr;

    JsonValue generate = Payload("vfx.generateMotionVectors");
    generate.Set("texturePath", JsonValue("Missing.png"));
    EXPECT_EQ(ErrorCode(Send(generate)), "TEXTURE_NOT_FOUND");
    EXPECT_EQ(ErrorCode(Send(generate, true)), "TEXTURE_NOT_FOUND");

    {
        std::ofstream file(project.File("Atlas.png"), std::ios::binary);
        file << "x";
    }
    JsonValue withMaterial = Payload("vfx.generateMotionVectors");
    withMaterial.Set("texturePath", JsonValue("Atlas.png"));
    withMaterial.Set("materialPath", JsonValue("Missing.mat"));
    EXPECT_EQ(ErrorCode(Send(withMaterial)), "MATERIAL_NOT_FOUND");

    // 生成は command の実行時に行うので、dryRun はファイルを書かない。
    JsonValue dry = Payload("vfx.generateMotionVectors");
    dry.Set("texturePath", JsonValue("Atlas.png"));
    EXPECT_TRUE(IsOk(Send(dry, true)));
    EXPECT_FALSE(std::filesystem::exists(project.File("Atlas_mv.png")));
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
    Context().activeScene = m_scene;
}

} // namespace fbzz::tests
