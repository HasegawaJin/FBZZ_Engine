/// @file    MeshArraySharingTests.cpp
/// @brief   読み込んだメッシュの頂点と添字が、GPU バッファの読み返しと合わせて 1 部だけになることを、3 つの読み込み経路で検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-25
/// @see Docs/design/gpu-driven-geometry.md «頂点と添字をCPUに持つ形»
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <TestKit/Engine/SharedMeshContent.hpp>
#include "../../../../../Engine/src/Asset/Streaming/ModelStreamChannel.hpp"
#include <Core/Util/FileIO.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Model/Format/FzModelFormat.hpp>
#include <Engine/Asset/Model/Import/ModelAssetImporter.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <Engine/Asset/Streaming/AssetStreamChannel.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {
constexpr uint32_t CORNERS = 3; ///< 書き出す三角形 1 枚の頂点数。添字の数も同じ。

/// @brief value のバイト列を bytes の後ろへ足す。
template<typename T>
void Append(std::vector<uint8_t>& bytes, const T& value)
{
    const auto* const first = static_cast<const uint8_t*>(static_cast<const void*>(&value));
    bytes.insert(bytes.end(), first, first + sizeof(T));
}

/// @brief 三角形 1 枚の頂点を、ファイルに並ぶ形で足す。
template<typename T>
void AppendVertices(std::vector<uint8_t>& bytes)
{
    std::array<T, CORNERS> vertices{};
    vertices[1].position = { 1.0f, 0.0f, 0.0f };
    vertices[2].position = { 0.0f, 1.0f, 0.0f };
    Append(bytes, vertices);
}

/// @brief 三角形 1 枚の頂点と添字を、ファイルに並ぶ形で足す。
void AppendTriangle(std::vector<uint8_t>& bytes, bool skinned)
{
    if (skinned) {
        AppendVertices<renderer::SkinnedVertex>(bytes);
    } else {
        AppendVertices<renderer::Vertex>(bytes);
    }
    Append(bytes, std::array<uint32_t, CORNERS>{ 0, 2, 1 });
}

/// @brief 三角形 1 枚の .mesh を書く。
bool WriteMeshFile(const std::filesystem::path& path, bool skinned)
{
    const asset::FzMeshHeader header{ { 'F', 'Z', 'M', 'H' }, asset::FZMESH_VERSION,
        skinned ? asset::FZMESH_FLAG_SKINNED : 0u, CORNERS, CORNERS, {}, 1.0f };
    std::vector<uint8_t> bytes;
    Append(bytes, header);
    AppendTriangle(bytes, skinned);
    return util::file_io::WriteBinary(path, bytes.data(), bytes.size());
}

/// @brief 静的なサブメッシュとスキン付きのサブメッシュを 1 つずつ持つ .fzasset を書く。
bool WriteModelFile(const std::filesystem::path& path)
{
    std::vector<uint8_t> bytes;
    asset::FzModelHeader header{};
    std::memcpy(header.magic, "FZMD", sizeof(header.magic));
    header.version = asset::FZMODEL_VERSION;
    header.lodCount = 1;
    Append(bytes, header);
    Append(bytes, asset::FzLodHeader{ 0.0f, 2 });
    for (const bool skinned : { false, true }) {
        asset::FzSubmeshHeader submesh{};
        submesh.vertexFormat = skinned ? 1u : 0u;
        submesh.vertexCount = CORNERS;
        submesh.indexCount = CORNERS;
        submesh.boundsRadius = 1.0f;
        Append(bytes, submesh);
        Append(bytes, asset::FzSubmeshExtensionV3{});
        AppendTriangle(bytes, skinned);
    }
    return util::file_io::WriteBinary(path, bytes.data(), bytes.size());
}
} // namespace

class MeshArraySharingTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
        m_resources = std::make_unique<renderer::ResourceManager>(m_device);
        asset::AssetManager::Init(*m_resources, m_temp.Path().generic_string() + "/");
    }
    void TearDown() override
    {
        asset::AssetManager::UnloadAll();
        m_resources.reset();
        EngineFixture::TearDown();
    }
    /// @brief 頂点と添字の両方のバッファが、mesh の配列を共有していることを確かめる。
    void ExpectShared(renderer::Mesh& mesh)
    {
        const renderer::IBuffer* const vertices = m_resources->Get(mesh.vertexBuffer);
        if (mesh.isSkinned) {
            testkit::ExpectBufferSharesTheArray(vertices, mesh.cpuSkinnedVertices);
        } else {
            testkit::ExpectBufferSharesTheArray(vertices, mesh.cpuVertices);
        }
        testkit::ExpectBufferSharesTheArray(m_resources->Get(mesh.indexBuffer), mesh.cpuIndices);
    }
    testkit::TempDir m_temp{ "mesh-array-sharing" }; ///< 読み込むファイルの置き場所。
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない描画器。
    std::unique_ptr<renderer::ResourceManager> m_resources; ///< 読み込んだバッファの持ち主。
};

/// @brief .mesh から読んだメッシュは、静的でもスキン付きでも、バッファと配列を共有する。
TEST_F(MeshArraySharingTest, MeshFilesShareTheirArraysWithTheBuffers)
{
    for (const bool skinned : { false, true }) {
        SCOPED_TRACE(skinned);
        const auto path = m_temp.File(skinned ? "Skinned.mesh" : "Static.mesh");
        ASSERT_TRUE(WriteMeshFile(path, skinned));

        auto* const model = asset::AssetManager::Get(asset::AssetManager::Load<asset::Model>(path.generic_string()));

        ASSERT_NE(model, nullptr);
        ASSERT_EQ(model->meshes.size(), 1u);
        ASSERT_EQ(model->meshes[0]->isSkinned, skinned);
        ExpectShared(*model->meshes[0]);
    }
}

/// @brief .fzasset を同期で読んだメッシュは、バッファと配列を共有する。
TEST_F(MeshArraySharingTest, ImportedModelsShareTheirArraysWithTheBuffers)
{
    const auto path = m_temp.File("Model.fzasset");
    ASSERT_TRUE(WriteModelFile(path));

    asset::ModelAssetImporter importer;
    const auto model = importer.Import(path.generic_string(), m_resources.get());

    ASSERT_NE(model, nullptr);
    ASSERT_EQ(model->lods.size(), 1u);
    ASSERT_EQ(model->lods[0].submeshes.size(), 2u);
    for (auto& submesh : model->lods[0].submeshes) {
        ASSERT_NE(submesh.mesh, nullptr);
        SCOPED_TRACE(submesh.mesh->IsSkinned());
        ExpectShared(*submesh.mesh);
    }
}

/// @brief .fzasset を非同期で読んだメッシュは、メインスレッドでバッファを作った時点から配列を共有する。
TEST_F(MeshArraySharingTest, StreamedModelsShareTheirArraysWithTheBuffers)
{
    const auto path = m_temp.File("Streamed.fzasset");
    ASSERT_TRUE(WriteModelFile(path));
    const auto channel = asset::CreateModelStreamChannel(*m_resources);
    asset::AssetJobInput input;
    std::string error;
    ASSERT_TRUE(channel->Snapshot(path.generic_string(), input, error)) << error;

    const auto result = channel->Decode(input);
    ASSERT_NE(result.decoded, nullptr) << result.message;
    uint64_t token = 0;
    const auto candidate = channel->BeginUpload(*result.decoded, token, error);

    ASSERT_NE(candidate, nullptr) << error;
    const auto& model = static_cast<const asset::AssetCandidate<asset::Model>&>(*candidate).asset;
    ASSERT_NE(model, nullptr);
    ASSERT_EQ(model->meshes.size(), 2u);
    for (const auto& mesh : model->meshes) {
        SCOPED_TRACE(mesh->IsSkinned());
        ExpectShared(*mesh);
    }
}

} // namespace fbzz::tests
