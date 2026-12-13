/// @file    ModelImportOperatorTests.cpp
/// @brief   モデル変換Operatorの設定保全・原本境界・非同期生成結果を検証する。
/// @author  Hasegawa Jin
/// @date    2026-11-03
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Import/Fbx/FbxMetaSerializer.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Model/Format/FzModelFormat.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

namespace fbzz::tests {

namespace {

/// @brief Blender の FBX 書き出し (Y 上・-Z 前方・FBX_SCALE_NONE) と同じ形の ASCII FBX を書く。
/// @note Blender はオブジェクトの変換に -90°X とスケール 100 を入れ、頂点はメートルのまま書く。
///       箱は Blender の軸で X が -0.5〜0.5、Y が -2〜0、Z が 0〜3 [m]。
/// @see https://docs.blender.org/manual/en/latest/addons/import_export/scene_fbx.html Blender Manual「FBX」Export の Transform (Apply Scalings, Forward, Up)
void WriteBlenderStaticBox(const std::filesystem::path& path)
{
    std::ofstream(path) << R"(; FBX 7.4.0 project file
FBXHeaderExtension:  {
	FBXHeaderVersion: 1003
	FBXVersion: 7400
	Creator: "Blender (stable FBX IO) - 5.3.0 - 5.10.0"
}
Creator: "Blender (stable FBX IO) - 5.3.0 - 5.10.0"
GlobalSettings:  {
	Version: 1000
	Properties70:  {
		P: "UpAxis", "int", "Integer", "",1
		P: "UpAxisSign", "int", "Integer", "",1
		P: "FrontAxis", "int", "Integer", "",2
		P: "FrontAxisSign", "int", "Integer", "",1
		P: "CoordAxis", "int", "Integer", "",0
		P: "CoordAxisSign", "int", "Integer", "",1
		P: "UnitScaleFactor", "double", "Number", "",1
	}
}
Objects:  {
	Geometry: 1001, "Geometry::Box", "Mesh" {
		Vertices: *24 {
			a: -0.5,-2,0,0.5,-2,0,0.5,0,0,-0.5,0,0,-0.5,-2,3,0.5,-2,3,0.5,0,3,-0.5,0,3
		}
		PolygonVertexIndex: *24 {
			a: 0,3,2,-2,4,5,6,-8,0,1,5,-5,2,3,7,-7,3,0,4,-8,1,2,6,-6
		}
		GeometryVersion: 124
		LayerElementMaterial: 0 {
			Version: 101
			Name: ""
			MappingInformationType: "AllSame"
			ReferenceInformationType: "IndexToDirect"
			Materials: *1 {
				a: 0
			}
		}
		Layer: 0 {
			Version: 100
			LayerElement:  {
				Type: "LayerElementMaterial"
				TypedIndex: 0
			}
		}
	}
	Model: 2001, "Model::Box", "Mesh" {
		Version: 232
		Properties70:  {
			P: "Lcl Rotation", "Lcl Rotation", "", "A",-90,0,0
			P: "Lcl Scaling", "Lcl Scaling", "", "A",100,100,100
		}
	}
	Material: 3001, "Material::M_Box", "" {
		Version: 102
		ShadingModel: "phong"
	}
}
Connections:  {
	C: "OO",2001,0
	C: "OO",1001,2001
	C: "OO",3001,2001
}
)";
}

/// @brief バイト列の offset から T を 1 つ取り出し、offset を進める。
/// @return 残りが足りなければ false。
template <typename T>
bool Take(const std::string& bytes, size_t& offset, T& value)
{
    if (offset + sizeof(T) > bytes.size()) {
        return false;
    }
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    offset += sizeof(T);
    return true;
}

/// @brief 焼いた .fzasset の LOD0 の全サブメッシュから、頂点位置の軸ごとの最小と最大を読む。
/// @param[in] bytes .fzasset の中身。
/// @param[out] minimum 軸ごとの最小 [m]。
/// @param[out] maximum 軸ごとの最大 [m]。
/// @return 形式どおりに読めて、頂点が 1 つ以上あれば true。
bool ReadBakedBounds(const std::string& bytes, std::array<float, 3>& minimum, std::array<float, 3>& maximum)
{
    size_t offset = 0;
    asset::FzModelHeader header{};
    if (!Take(bytes, offset, header) || std::string(header.magic, 4) != "FZMD" || header.lodCount == 0) {
        return false;
    }
    offset += static_cast<size_t>(header.materialSlotCount) * asset::FZMODEL_SLOT_NAME_LEN;
    asset::FzLodHeader lod{};
    if (!Take(bytes, offset, lod)) {
        return false;
    }
    minimum.fill(std::numeric_limits<float>::max());
    maximum.fill(std::numeric_limits<float>::lowest());
    bool any = false;
    for (uint32_t submeshIndex = 0; submeshIndex < lod.submeshCount; ++submeshIndex) {
        asset::FzSubmeshHeader submesh{};
        asset::FzSubmeshExtensionV3 extension{};
        if (!Take(bytes, offset, submesh) || !Take(bytes, offset, extension) || extension.morphTargetCount != 0) {
            return false;
        }
        for (uint32_t vertexIndex = 0; vertexIndex < submesh.vertexCount; ++vertexIndex) {
            renderer::Vertex vertex{};
            if (!Take(bytes, offset, vertex)) {
                return false;
            }
            const std::array<float, 3> position{vertex.position.x, vertex.position.y, vertex.position.z};
            for (size_t axis = 0; axis < 3; ++axis) {
                minimum[axis] = std::min(minimum[axis], position[axis]);
                maximum[axis] = std::max(maximum[axis], position[axis]);
            }
            any = true;
        }
        offset += static_cast<size_t>(submesh.indexCount) * sizeof(uint32_t);
        if (submesh.vertexFormat == asset::FZMESH_VERTEX_STATIC_UV2) {
            offset += static_cast<size_t>(submesh.vertexCount) * 2 * sizeof(float);
        }
    }
    return any && offset <= bytes.size();
}

} // namespace

class ModelImportOperatorTest : public testkit::EditorFixture {
protected:
    void SetUp() override
    {
        EditorFixture::SetUp();
        Context().projectRoot = ProjectRoot().generic_string();
        std::ofstream(File("Assets/Triangle.obj")) << "o Triangle\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
        asset::AssetDatabase::Init(File("Assets").generic_string());
        editor::RegisterModelImportOperators(m_registry);
    }

    void TearDown() override
    {
        TaskSystem::Shutdown();
        m_registry.Clear();
        asset::AssetDatabase::Shutdown();
        EditorFixture::TearDown();
    }

    editor::OpArgs Args() const
    {
        editor::OpArgs args;
        args.Set("path", std::string("Assets/Triangle.obj"));
        return args;
    }

    editor::OpResult Invoke(const char* id, const editor::OpArgs& args)
    {
        editor::OpContext context{Context(), m_undo};
        return m_registry.Invoke(id, context, args);
    }

    std::string Read(const std::filesystem::path& path) const
    {
        std::ifstream input(path, std::ios::binary);
        std::ostringstream result;
        result << input.rdbuf();
        return result.str();
    }

    editor::OperatorRegistry m_registry;
    editor::UndoStack m_undo;
};

/// @brief Inspect reports source contents without creating baked outputs.
TEST_F(ModelImportOperatorTest, InspectReportsSourceContentsWithoutCreatingBakedOutputs)
{
    const auto result = Invoke("asset.model.inspect", Args());

    ASSERT_TRUE(result.ok) << result.message;
    const auto* meshes = result.data.Find("meshNames");
    ASSERT_NE(meshes, nullptr);
    ASSERT_EQ(meshes->AsArray().size(), 1u);
    EXPECT_EQ(meshes->AsArray()[0].AsString(), "Triangle");
    EXPECT_FALSE(std::filesystem::exists(File("Library/Baked")));
}

/// @brief Configure preserves unspecified options and the source GUID.
TEST_F(ModelImportOperatorTest, ConfigurePreservesUnspecifiedOptionsAndTheSourceGuid)
{
    editor::FbxImportOptions original;
    original.generateTangents = false;
    original.unitScaleMultiplier = 2.0f;
    ASSERT_TRUE(editor::FbxMetaSerializer::SaveOptions(File("Assets/Triangle.obj").generic_string(), original));
    const std::string guid = asset::AssetDatabase::GuidFromPath(File("Assets/Triangle.obj").generic_string());
    auto args = Args();
    auto options = editor::OpData::MakeObject();
    options.Set("generateNormals", editor::OpData(false));
    args.Set("options", options);

    const auto result = Invoke("asset.model.configure", args);

    ASSERT_TRUE(result.ok) << result.message;
    editor::FbxImportOptions actual;
    ASSERT_TRUE(editor::FbxMetaSerializer::LoadOptions(File("Assets/Triangle.obj").generic_string(), actual));
    EXPECT_FALSE(actual.generateNormals);
    EXPECT_FALSE(actual.generateTangents);
    EXPECT_NEAR(actual.unitScaleMultiplier, 2.0f, 0.0001f);
    EXPECT_EQ(asset::AssetDatabase::GuidFromPath(File("Assets/Triangle.obj").generic_string()), guid);
}

/// @brief Invalid partial settings leave the whole sidecar unchanged.
TEST_F(ModelImportOperatorTest, InvalidPartialSettingsLeaveTheWholeSidecarUnchanged)
{
    const auto meta = File("Assets/Triangle.obj.meta");
    const std::string before = Read(meta);
    auto args = Args();
    auto options = editor::OpData::MakeObject();
    options.Set("unitScaleMultiplier", editor::OpData(4.0f));
    options.Set("sourceDcc", editor::OpData("Unknown"));
    args.Set("options", options);

    const auto result = Invoke("asset.model.configure", args);

    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.errorCode, "BAD_ARG");
    EXPECT_EQ(Read(meta), before);
}

/// @brief Rejects sources outside assets without creating metadata.
TEST_F(ModelImportOperatorTest, RejectsSourcesOutsideAssetsWithoutCreatingMetadata)
{
    std::ofstream(File("Outside.obj")) << Read(File("Assets/Triangle.obj"));
    auto args = Args();
    args.Set("path", std::string("Assets/../Outside.obj"));

    const auto result = Invoke("asset.model.import", args);

    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.errorCode, "MODEL_SOURCE_NOT_FOUND");
    EXPECT_FALSE(std::filesystem::exists(File("Outside.obj.meta")));
}

/// @brief Rejects unknown clip selection before changing settings or outputs.
TEST_F(ModelImportOperatorTest, RejectsUnknownClipSelectionBeforeChangingSettingsOrOutputs)
{
    const std::string before = Read(File("Assets/Triangle.obj.meta"));
    auto args = Args();
    auto options = editor::OpData::MakeObject();
    auto names = editor::OpData::MakeArray();
    names.Push(editor::OpData("Missing"));
    options.Set("selectedAnimNames", names);
    args.Set("options", options);

    const auto result = Invoke("asset.model.import", args);

    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.errorCode, "BAD_ARG");
    EXPECT_EQ(Read(File("Assets/Triangle.obj.meta")), before);
    EXPECT_FALSE(std::filesystem::exists(File("Library/Baked")));
}

/// @brief Import completes without opening a panel and publishes outputs.
TEST_F(ModelImportOperatorTest, ImportCompletesWithoutOpeningAPanelAndPublishesOutputs)
{
    TaskSystem::Init(1);
    const auto started = Invoke("asset.model.import", Args());
    ASSERT_TRUE(started.ok) << started.message;
    const auto* job = started.data.Find("job");
    ASSERT_NE(job, nullptr);
    editor::OpArgs args;
    args.Set("job", job->AsInt());
    // 通常のShutdownが投入済み処理をjoinするため、sleepや時計で完了を推測しない。
    TaskSystem::Shutdown();

    const auto completed = Invoke("asset.model.status", args);

    ASSERT_TRUE(completed.ok) << completed.message;
    ASSERT_NE(completed.data.Find("state"), nullptr);
    EXPECT_EQ(completed.data.Find("state")->AsString(), "done");
    ASSERT_NE(completed.data.Find("outputs"), nullptr);
    EXPECT_FALSE(completed.data.Find("outputs")->AsArray().empty());
    const auto guid = asset::AssetDatabase::GuidFromPath(File("Assets/Triangle.obj").generic_string());
    EXPECT_TRUE(std::filesystem::exists(File("Library/Baked/" + guid + "/Triangle.fzasset")));
    EXPECT_FALSE(editor::FbxMetaSerializer::LoadCacheInfo(File("Assets/Triangle.obj").generic_string()).contentHash.empty());
}

/// @brief Blender 製の静的 FBX は、ルートに焼かれた 100 倍を一度だけ打ち消し、Blender と同じメートルの寸法で焼く。
/// @note Blender の (x, y, z) はエンジンの (x, z, y) になる。100 倍を二重に打ち消すと 1/100 の大きさになる。
TEST_F(ModelImportOperatorTest, BlenderStaticFbxIsBakedInBlenderMeters)
{
    WriteBlenderStaticBox(File("Assets/BlenderBox.fbx"));
    editor::OpArgs args;
    args.Set("path", std::string("Assets/BlenderBox.fbx"));
    const auto inspected = Invoke("asset.model.inspect", args);
    ASSERT_TRUE(inspected.ok) << inspected.message;
    ASSERT_NE(inspected.data.Find("detectedSourceDcc"), nullptr);
    ASSERT_EQ(inspected.data.Find("detectedSourceDcc")->AsString(), "Blender");

    TaskSystem::Init(1);
    const auto started = Invoke("asset.model.import", args);
    ASSERT_TRUE(started.ok) << started.message;
    ASSERT_NE(started.data.Find("job"), nullptr);
    editor::OpArgs status;
    status.Set("job", started.data.Find("job")->AsInt());
    // 通常のShutdownが投入済み処理をjoinするため、sleepや時計で完了を推測しない。
    TaskSystem::Shutdown();
    const auto completed = Invoke("asset.model.status", status);
    ASSERT_TRUE(completed.ok) << completed.message;
    ASSERT_NE(completed.data.Find("state"), nullptr);
    ASSERT_EQ(completed.data.Find("state")->AsString(), "done");

    const auto guid = asset::AssetDatabase::GuidFromPath(File("Assets/BlenderBox.fbx").generic_string());
    std::array<float, 3> minimum{};
    std::array<float, 3> maximum{};
    ASSERT_TRUE(ReadBakedBounds(Read(File("Library/Baked/" + guid + "/BlenderBox.fzasset")), minimum, maximum));
    constexpr float TOLERANCE = 1e-3f;
    EXPECT_NEAR(minimum[0], -0.5f, TOLERANCE);
    EXPECT_NEAR(maximum[0], 0.5f, TOLERANCE);
    EXPECT_NEAR(minimum[1], 0.0f, TOLERANCE);
    EXPECT_NEAR(maximum[1], 3.0f, TOLERANCE);
    EXPECT_NEAR(minimum[2], -2.0f, TOLERANCE);
    EXPECT_NEAR(maximum[2], 0.0f, TOLERANCE);
}

} /// @note namespace fbzz::tests
