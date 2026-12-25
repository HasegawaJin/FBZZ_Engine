/// @file    MeshFilePreloadTests.cpp
/// @brief   .mesh の読み取りと、共有ワーカーでの先読みが、これまでの 1 本ずつの読み込みと同じ結果になることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-25
/// @see Docs/design/asset-streaming.md «同期ロードの先読み»
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/LogSinks.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include "../../../../../Engine/src/Asset/Model/MeshFilePreload.hpp"
#include <Core/Util/FileIO.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Engine/Format/FzAssetFormat.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Serialization/SceneSerializer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace fbzz::tests {
namespace {
constexpr int WORKERS = 3; ///< テストで動かすワーカーの数。
constexpr uint32_t CORNERS = 3; ///< 三角形 1 枚の頂点数。添字の数も同じ。
using Preload = asset::detail::MeshFilePreload;

/// @brief .mesh 1 本の中身。末尾を削ると、途中で切れたファイルになる。
struct MeshFileParts {
    asset::FzMeshHeader header{ { 'F', 'Z', 'M', 'H' }, asset::FZMESH_VERSION, 0u, CORNERS, CORNERS, {}, 1.0f }; ///< ヘッダー。
    std::vector<renderer::Vertex> vertices = std::vector<renderer::Vertex>(CORNERS); ///< 静的な頂点。
    std::vector<uint32_t> indices{ 0, 2, 1 }; ///< 添字。
    std::vector<math::Vector2> lightmapUvs; ///< 添字の後ろに続く UV2。

    /// @param[in] size 三角形の x 方向の長さ。読んだ中身を見分ける印に使う。
    explicit MeshFileParts(float size = 1.0f)
    {
        vertices[1].position = { size, 0.0f, 0.0f };
        vertices[2].position = { 0.0f, 1.0f, 0.0f };
    }

    /// @param[in] missing 末尾から削るバイト数。
    [[nodiscard]] bool Write(const std::filesystem::path& path, size_t missing = 0) const
    {
        std::vector<uint8_t> bytes;
        Append(bytes, &header, sizeof(header));
        Append(bytes, vertices.data(), vertices.size() * sizeof(renderer::Vertex));
        Append(bytes, indices.data(), indices.size() * sizeof(uint32_t));
        Append(bytes, lightmapUvs.data(), lightmapUvs.size() * sizeof(math::Vector2));
        return util::file_io::WriteBinary(path, bytes.data(), bytes.size() - missing);
    }

private:
    static void Append(std::vector<uint8_t>& bytes, const void* data, size_t size)
    {
        const auto* const first = static_cast<const uint8_t*>(data);
        bytes.insert(bytes.end(), first, first + size);
    }
};

/// @brief これまでに共有ワーカーへ渡された仕事の数。
uint64_t SubmittedTasks()
{
    const auto stats = TaskSystem::GetStats();
    return stats.completedCount + static_cast<uint64_t>(stats.queuedCount) + static_cast<uint64_t>(stats.activeCount);
}

/// @brief 渡した仕事が全部終わるまで待つ。
bool WaitForWorkers()
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (TaskSystem::PendingCount() > 0) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}
} // namespace

class MeshFilePreloadTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
        TaskSystem::Init(WORKERS);
        m_resources = std::make_unique<renderer::ResourceManager>(m_device);
        asset::AssetManager::Init(*m_resources, m_temp.Path().generic_string() + "/");
    }
    void TearDown() override
    {
        asset::AssetManager::UnloadAll();
        m_resources.reset();
        TaskSystem::Shutdown();
        EngineFixture::TearDown();
    }

    /// @brief 大きさの違う三角形を size と同じ番号の名前で書き、その参照を返す。
    std::vector<std::string> WriteTriangles(int count)
    {
        std::vector<std::string> references;
        for (int number = 1; number <= count; ++number) {
            const std::string name = "Piece" + std::to_string(number) + ".mesh";
            EXPECT_TRUE(MeshFileParts(static_cast<float>(number)).Write(m_temp.File(name)));
            references.push_back("Assets/" + name);
        }
        return references;
    }

    /// @brief 参照を同期で読み、三角形の x 方向の長さを返す。読めなければ 0。
    static float LoadedSize(const std::string& reference)
    {
        const auto* const model = asset::AssetManager::Get(asset::AssetManager::Load<asset::Model>(reference));
        return model && model->meshes.size() == 1u ? model->meshes[0]->cpuVertices[1].position.x : 0.0f;
    }

    testkit::TempDir m_temp{ "mesh-file-preload" }; ///< Assets の代わりに使う置き場所。
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない描画器。
    std::unique_ptr<renderer::ResourceManager> m_resources; ///< 読み込んだバッファの持ち主。
};

/// @brief 読み終えたメッシュは、頂点・添字・境界・UV2 を持ち、GPU バッファは持たない。
TEST_F(MeshFilePreloadTest, DecodingReadsEverythingButTheGpuBuffers)
{
    MeshFileParts parts(4.0f);
    parts.header.flags = asset::FZMESH_FLAG_UV2;
    parts.lightmapUvs = { { 0.25f, 0.5f }, { 0.5f, 0.5f }, { 0.75f, 1.0f } };
    const auto path = m_temp.File("Whole.mesh");
    ASSERT_TRUE(parts.Write(path));

    const auto decoded = asset::detail::DecodeMeshFile(path.generic_string());

    ASSERT_NE(decoded.mesh, nullptr) << decoded.error;
    EXPECT_TRUE(decoded.warning.empty());
    EXPECT_EQ(decoded.mesh->cpuIndices.Values(), parts.indices);
    ASSERT_EQ(decoded.mesh->cpuVertices.size(), CORNERS);
    EXPECT_FLOAT_EQ(decoded.mesh->cpuVertices[1].position.x, 4.0f);
    ASSERT_EQ(decoded.mesh->cpuLightmapUvs.size(), CORNERS);
    EXPECT_FLOAT_EQ(decoded.mesh->cpuLightmapUvs[2].x, 0.75f);
    EXPECT_FLOAT_EQ(decoded.mesh->boundsExtents.x, 4.0f);
    EXPECT_NE(decoded.mesh->CpuGeometryRevision(), 0u);
    EXPECT_FALSE(decoded.mesh->vertexBuffer.IsValid());
    EXPECT_FALSE(decoded.mesh->indexBuffer.IsValid());
}

/// @brief 壊れたファイルは、壊れ方ごとの理由を持ち帰る。UV2 だけが切れていれば、UV2 を捨てて読む。
TEST_F(MeshFilePreloadTest, DecodingExplainsBrokenFiles)
{
    const auto problemOf = [this](const MeshFileParts& parts, size_t missing) {
        const auto path = m_temp.File("Broken.mesh");
        EXPECT_TRUE(parts.Write(path, missing));
        const auto decoded = asset::detail::DecodeMeshFile(path.generic_string());
        EXPECT_EQ(decoded.mesh == nullptr, decoded.warning.empty());
        return decoded.error + decoded.warning;
    };
    constexpr size_t INDEX_BYTES = CORNERS * sizeof(uint32_t);
    MeshFileParts badMagic;
    badMagic.header.magic[0] = 'X';
    MeshFileParts badVersion;
    badVersion.header.version = asset::FZMESH_VERSION + 1u;
    MeshFileParts skinnedUv2;
    skinnedUv2.header.flags = asset::FZMESH_FLAG_UV2 | asset::FZMESH_FLAG_SKINNED;
    MeshFileParts uv2;
    uv2.header.flags = asset::FZMESH_FLAG_UV2;
    uv2.lightmapUvs.resize(CORNERS);

    EXPECT_NE(asset::detail::DecodeMeshFile(m_temp.File("Nothing.mesh").generic_string()).error.find("cannot open .mesh"), std::string::npos);
    EXPECT_NE(problemOf(badMagic, 0).find("bad .mesh magic"), std::string::npos);
    EXPECT_NE(problemOf(badVersion, 0).find("unsupported .mesh header"), std::string::npos);
    EXPECT_NE(problemOf(skinnedUv2, 0).find("invalid .mesh UV2 header"), std::string::npos);
    EXPECT_NE(problemOf(MeshFileParts(), INDEX_BYTES + 1).find("truncated .mesh vertices"), std::string::npos);
    EXPECT_NE(problemOf(MeshFileParts(), 1).find("truncated .mesh indices"), std::string::npos);
    EXPECT_NE(problemOf(uv2, 1).find("truncated .mesh UV2"), std::string::npos);
}

/// @brief 先に読み終えた分は、その中身を使う。ファイルを開き直さない。先頭の 1 本は、呼んだ側が自分で読む。
TEST_F(MeshFilePreloadTest, LoadsUseWhatTheWorkersHaveRead)
{
    const auto references = WriteTriangles(6);
    const Preload preload({ .meshes = references });
    ASSERT_TRUE(WaitForWorkers());
    for (int number = 1; number <= 6; ++number) {
        ASSERT_TRUE(MeshFileParts(100.0f).Write(m_temp.File("Piece" + std::to_string(number) + ".mesh")));
    }

    EXPECT_FLOAT_EQ(LoadedSize(references[0]), 100.0f);
    for (int number = 2; number <= 6; ++number) {
        EXPECT_FLOAT_EQ(LoadedSize(references[static_cast<size_t>(number) - 1]), static_cast<float>(number)) << number;
    }

    EXPECT_EQ(m_device.m_buffersAlive, 12u);
}

/// @brief ワーカーが塞がっていて始まっていない分は、待たずに自分で読む。後から順番が来たワーカーは何もしない。
TEST_F(MeshFilePreloadTest, LoadsDoNotWaitForWorkThatHasNotStarted)
{
    std::promise<void> release;
    const auto released = release.get_future().share();
    for (int worker = 0; worker < WORKERS; ++worker) {
        (void)TaskSystem::Submit([released] { released.wait(); });
    }
    const auto references = WriteTriangles(6);
    {
        const Preload preload({ .meshes = references });
        for (size_t index = 0; index < references.size(); ++index) {
            EXPECT_FLOAT_EQ(LoadedSize(references[index]), static_cast<float>(index + 1)) << references[index];
        }
    }

    release.set_value();

    EXPECT_TRUE(WaitForWorkers());
}

/// @brief 読み込み済みのメッシュ、失敗と分かっているメッシュ、重複、対象外の参照は、ワーカーへ渡さない。
TEST_F(MeshFilePreloadTest, OnlyNewFilesGoToTheWorkers)
{
    auto references = WriteTriangles(3);
    references.push_back("Assets/Nothing.mesh");
    for (const auto& reference : references) {
        (void)LoadedSize(reference);
    }
    const uint64_t before = SubmittedTasks();

    const Preload known({ .meshes = references });
    const Preload repeated({ .meshes = { "Assets/New.mesh", "Assets/New.mesh", "Assets/New.mesh" } });
    const Preload others({ .meshes = { "primitive:cube", "guid:0123", "Assets/Model.fzasset", "", "primitive:plane" } });

    EXPECT_EQ(SubmittedTasks(), before);
}

/// @brief 大文字と小文字が違う参照でも、読み込み済みと分かる。
TEST_F(MeshFilePreloadTest, LoadedMeshesAreRecognizedRegardlessOfCase)
{
    const auto references = WriteTriangles(2);
    for (const auto& reference : references) {
        EXPECT_NE(LoadedSize(reference), 0.0f);
    }
    const uint64_t before = SubmittedTasks();

    const Preload preload({ .meshes = { "Assets/PIECE1.mesh", "Assets/pIeCe2.mesh" } });

    EXPECT_EQ(SubmittedTasks(), before);
}

/// @brief 先読みで見つかった壊れたファイルも、自分で読んだときと同じ理由を 1 度だけ知らせ、読めなかったことになる。
TEST_F(MeshFilePreloadTest, BrokenFilesAreReportedByTheLoadThatNeedsThem)
{
    const auto references = WriteTriangles(3);
    ASSERT_TRUE(MeshFileParts().Write(m_temp.File("Piece2.mesh"), 1));
    ASSERT_TRUE(std::filesystem::remove(m_temp.File("Piece3.mesh")));
    testkit::RecordingLogSink log;
    const testkit::ScopedLogSink scope(&log);
    const Preload preload({ .meshes = references });
    ASSERT_TRUE(WaitForWorkers());
    EXPECT_EQ(log.CountOf(core::LogLevel::LOG_ERROR), 0u);

    EXPECT_FLOAT_EQ(LoadedSize(references[0]), 1.0f);
    EXPECT_FLOAT_EQ(LoadedSize(references[1]), 0.0f);
    EXPECT_FLOAT_EQ(LoadedSize(references[2]), 0.0f);

    EXPECT_EQ(log.CountOf(core::LogLevel::LOG_ERROR), 2u);
    EXPECT_NE(log.Find("truncated .mesh indices"), nullptr);
    EXPECT_NE(log.Find("cannot open .mesh"), nullptr);
}

/// @brief 内側の先読みが生きている間も、外側が読んだ分を受け取れる。内側が終われば、また外側だけになる。
TEST_F(MeshFilePreloadTest, InnerScopesStillReceiveTheOuterResults)
{
    const auto references = WriteTriangles(4);
    const Preload outer({ .meshes = references });
    ASSERT_TRUE(WaitForWorkers());
    for (const char* name : { "Piece2.mesh", "Piece3.mesh" }) {
        ASSERT_TRUE(MeshFileParts(100.0f).Write(m_temp.File(name)));
    }
    {
        const Preload inner({ .meshes = { "Assets/Other.mesh" } });
        EXPECT_FLOAT_EQ(LoadedSize(references[1]), 2.0f);
    }

    EXPECT_FLOAT_EQ(LoadedSize(references[2]), 3.0f);
}

/// @brief 先読みを終えた後は、どのファイルも開いたままにならない。受け取らなかった分が残っていてもよい。
TEST_F(MeshFilePreloadTest, NoFileStaysOpenAfterTheScope)
{
    constexpr uint32_t MANY = 60'000;
    for (int round = 0; round < 4; ++round) {
        SCOPED_TRACE(round);
        std::vector<std::string> references;
        for (int number = 0; number < 8; ++number) {
            MeshFileParts parts;
            parts.header.vertexCount = MANY;
            parts.vertices.resize(MANY);
            const std::string name = "Large" + std::to_string(round) + "_" + std::to_string(number) + ".mesh";
            ASSERT_TRUE(parts.Write(m_temp.File(name)));
            references.push_back("Assets/" + name);
        }
        {
            const Preload preload({ .meshes = references });
            EXPECT_FLOAT_EQ(LoadedSize(references[0]), 1.0f);
        }
        for (const auto& reference : references) {
            std::error_code error;
            EXPECT_TRUE(std::filesystem::remove(m_temp.File(reference.substr(7)), error)) << reference << ": " << error.message();
        }
    }
}

/// @brief シーンを読むと、個体が使うメッシュを先に読み始める。描かない復元では読まない。
TEST_F(MeshFilePreloadTest, SceneLoadsReadTheirMeshesInAdvance)
{
    const auto references = WriteTriangles(5);
    std::string text = "[scene]\nformat_version = 2\n";
    for (size_t index = 0; index < references.size(); ++index) {
        text += "\n[[gameobjects]]\nname = 'Part" + std::to_string(index) + "'\n\n    [gameobjects.MeshRenderer]\n    mesh = '"
            + references[index] + "'\n";
    }
    const uint64_t before = SubmittedTasks();
    ASSERT_NE(scene::SceneSerializer::LoadFromText(text, nullptr, "Assets/Test.scene"), nullptr);
    EXPECT_EQ(SubmittedTasks(), before);

    const auto loaded = scene::SceneSerializer::LoadFromText(text, m_resources.get(), "Assets/Test.scene");

    EXPECT_GT(SubmittedTasks(), before);
    ASSERT_NE(loaded, nullptr);
    for (size_t index = 0; index < references.size(); ++index) {
        auto* const object = loaded->Find("Part" + std::to_string(index));
        ASSERT_NE(object, nullptr) << index;
        const auto* const renderer = object->GetComponent<scene::MeshRenderer>();
        ASSERT_NE(renderer, nullptr) << index;
        ASSERT_NE(renderer->mesh, nullptr) << index;
        EXPECT_FLOAT_EQ(renderer->mesh->cpuVertices[1].position.x, static_cast<float>(index + 1));
    }
}

} // namespace fbzz::tests
