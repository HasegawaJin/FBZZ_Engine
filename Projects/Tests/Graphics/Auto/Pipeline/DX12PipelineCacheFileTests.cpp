/// @file    DX12PipelineCacheFileTests.cpp
/// @brief   PSO 記録のファイル (DX12PipelineCacheFile) の読み書きを、GPU を使わずに検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-10
///
/// @note 記録から PSO を作り直す部分はデバイスが要るので、ここでは形式の往復と壊れたファイルの拒否だけを見る。
#include <TestKit/TestKit.hpp>
#include "RHI/Platform/DX12/Pipeline/DX12PipelineCacheFile.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace fbzz::tests {
namespace {

namespace r = renderer;
using r::DX12PipelineCacheFile;

constexpr uint64_t SHADER_HASH = 0x1234'5678'9abc'def0ull; ///< 記録に載せるシェーダーの中身のハッシュ。

/// @brief 頂点シェーダー経路のシェーダー 1 本と、それを使う PSO 2 件を持つ記録を作る。
DX12PipelineCacheFile MakeSample(bool bindless)
{
    DX12PipelineCacheFile file;
    file.bindlessEnabled = bindless;
    r::DX12ShaderSnapshot shader;
    shader.path = "Assets/Shaders/Sample.hlsl";
    shader.vertex = {1, 2, 3, 4};
    shader.pixel = {5, 6};
    shader.semanticNames = {"POSITION", "TEXCOORD"};
    D3D12_INPUT_ELEMENT_DESC position{};
    position.Format = DXGI_FORMAT_R32G32B32_FLOAT;
    D3D12_INPUT_ELEMENT_DESC texcoord{};
    texcoord.SemanticIndex = 1;
    texcoord.Format = DXGI_FORMAT_R32G32_FLOAT;
    texcoord.AlignedByteOffset = 12;
    shader.inputLayout = {position, texcoord};
    file.shaders.emplace(SHADER_HASH, shader);

    r::DX12PersistedPipeline opaque;
    opaque.shaderHash = SHADER_HASH;
    opaque.renderTargetFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    opaque.renderTargetCount = 4;
    opaque.reversedZ = true;
    r::DX12PersistedPipeline shadow = opaque;
    shadow.state.depth = r::DepthMode::DEPTH_WRITE_NO_PS;
    shadow.state.depthBias = 3;
    shadow.state.depthBiasSlope = 1.5f;
    shadow.renderTargetCount = 0;
    shadow.withStencil = true;
    shadow.unusedSessions = 2;
    file.pipelines = {opaque, shadow};
    return file;
}

class DX12PipelineCacheFileTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        ASSERT_TRUE(m_directory.IsValid());
    }

    /// @brief 書いたファイルの大きさを変える (切り詰め・余りの付け足し)。
    void Resize(std::uintmax_t size)
    {
        std::error_code error;
        std::filesystem::resize_file(m_path, size, error);
        ASSERT_FALSE(static_cast<bool>(error));
    }

    testkit::TempDir m_directory{"psocache"}; ///< テストごとの一時フォルダー。終了時に消える。
    std::filesystem::path m_path = m_directory.Path() / "Nested" / "DirectX12.psocache"; ///< 記録のファイル。親フォルダーは Write が作る。
};

} // namespace

/// @brief 書いた中身がそのまま読み戻せる。親フォルダーが無くても Write が作る。
TEST_F(DX12PipelineCacheFileTest, RoundTripKeepsShadersAndPipelines)
{
    const DX12PipelineCacheFile written = MakeSample(true);
    ASSERT_TRUE(written.Write(m_path));

    const auto read = DX12PipelineCacheFile::Read(m_path, true);
    ASSERT_TRUE(read.has_value());
    EXPECT_TRUE(read->bindlessEnabled);
    ASSERT_EQ(read->shaders.size(), 1u);
    const r::DX12ShaderSnapshot& shader = read->shaders.at(SHADER_HASH);
    EXPECT_EQ(shader.path, std::string("Assets/Shaders/Sample.hlsl"));
    EXPECT_TRUE(shader.vertex == written.shaders.at(SHADER_HASH).vertex);
    EXPECT_TRUE(shader.pixel == written.shaders.at(SHADER_HASH).pixel);
    EXPECT_TRUE(shader.mesh.empty());
    ASSERT_EQ(shader.inputLayout.size(), 2u);
    EXPECT_EQ(shader.semanticNames[1], std::string("TEXCOORD"));
    EXPECT_EQ(shader.inputLayout[1].SemanticIndex, 1u);
    EXPECT_EQ(shader.inputLayout[1].AlignedByteOffset, 12u);
    EXPECT_EQ(static_cast<int>(shader.inputLayout[1].Format), static_cast<int>(DXGI_FORMAT_R32G32_FLOAT));

    ASSERT_EQ(read->pipelines.size(), 2u);
    const r::DX12PersistedPipeline& shadow = read->pipelines[1];
    EXPECT_EQ(shadow.shaderHash, SHADER_HASH);
    EXPECT_EQ(static_cast<int>(shadow.state.depth), static_cast<int>(r::DepthMode::DEPTH_WRITE_NO_PS));
    EXPECT_EQ(shadow.state.depthBias, 3);
    EXPECT_EQ(shadow.state.depthBiasSlope, 1.5f);
    EXPECT_EQ(shadow.renderTargetCount, 0u);
    EXPECT_TRUE(shadow.reversedZ);
    EXPECT_TRUE(shadow.withStencil);
    EXPECT_FALSE(shadow.meshShader);
    EXPECT_EQ(shadow.unusedSessions, 2u);
    EXPECT_EQ(static_cast<int>(read->pipelines[0].renderTargetFormat), static_cast<int>(DXGI_FORMAT_R16G16B16A16_FLOAT));
}

/// @brief 2 回目の Write は前のファイルを置き換える (一時ファイルからの置き換えが既存ファイルで失敗しない)。
TEST_F(DX12PipelineCacheFileTest, WriteReplacesTheExistingFile)
{
    ASSERT_TRUE(MakeSample(false).Write(m_path));
    DX12PipelineCacheFile smaller = MakeSample(false);
    smaller.pipelines.resize(1);
    ASSERT_TRUE(smaller.Write(m_path));

    const auto read = DX12PipelineCacheFile::Read(m_path, false);
    ASSERT_TRUE(read.has_value());
    EXPECT_EQ(read->pipelines.size(), 1u);
    EXPECT_FALSE(std::filesystem::exists(m_path.string() + ".tmp"));
}

/// @brief ファイルが無いときは記録なし。
TEST_F(DX12PipelineCacheFileTest, MissingFileReadsAsNothing)
{
    EXPECT_FALSE(DX12PipelineCacheFile::Read(m_path, false).has_value());
}

/// @brief ルートシグネチャの種類 (bindless か) が今のデバイスと違う記録は読まない。
TEST_F(DX12PipelineCacheFileTest, BindlessMismatchIsRejected)
{
    ASSERT_TRUE(MakeSample(true).Write(m_path));
    EXPECT_FALSE(DX12PipelineCacheFile::Read(m_path, false).has_value());
}

/// @brief 途中で切れたファイルと、末尾に余りがあるファイルは壊れているとみなす。
TEST_F(DX12PipelineCacheFileTest, TruncatedOrPaddedFileIsRejected)
{
    ASSERT_TRUE(MakeSample(false).Write(m_path));
    const std::uintmax_t size = std::filesystem::file_size(m_path);

    Resize(size - 1);
    EXPECT_FALSE(DX12PipelineCacheFile::Read(m_path, false).has_value());

    ASSERT_TRUE(MakeSample(false).Write(m_path));
    Resize(size + 1);
    EXPECT_FALSE(DX12PipelineCacheFile::Read(m_path, false).has_value());
}

/// @brief 別の種類のファイル (先頭の印が違う) は読まない。
TEST_F(DX12PipelineCacheFileTest, ForeignFileIsRejected)
{
    std::filesystem::create_directories(m_path.parent_path());
    {
        std::ofstream file(m_path, std::ios::binary);
        file << "not a pipeline cache";
    }
    EXPECT_FALSE(DX12PipelineCacheFile::Read(m_path, false).has_value());
}

/// @brief シェーダーの表に無いシェーダーを指す PSO は捨て、残りは読む。
TEST_F(DX12PipelineCacheFileTest, PipelineWithUnknownShaderIsDropped)
{
    DX12PipelineCacheFile file = MakeSample(false);
    file.pipelines[0].shaderHash = SHADER_HASH + 1;
    ASSERT_TRUE(file.Write(m_path));

    const auto read = DX12PipelineCacheFile::Read(m_path, false);
    ASSERT_TRUE(read.has_value());
    ASSERT_EQ(read->pipelines.size(), 1u);
    EXPECT_EQ(read->pipelines[0].shaderHash, SHADER_HASH);
}

} // namespace fbzz::tests
