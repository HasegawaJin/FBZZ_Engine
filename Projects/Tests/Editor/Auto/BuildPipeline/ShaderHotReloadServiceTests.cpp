/// @file    ShaderHotReloadServiceTests.cpp
/// @brief   ShaderHotReloadService のソースツリー指紋 (変更検知の正本) と、初期状態の予約・実行中判定を確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Editor/BuildPipeline/ShaderHotReloadService.hpp>
#include <filesystem>
#include <fstream>
#include <string>
namespace fbzz::tests {
namespace {
using editor::ShaderHotReloadService;

class ShaderHotReloadServiceTests : public ::testing::Test {
protected:
    /// @brief 指定した相対パスへ内容を書き、親ディレクトリも作る。
    void Write(const std::string& relative, const std::string& content) {
        const auto path = m_dir.File(relative);
        std::filesystem::create_directories(path.parent_path());
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        stream << content;
    }
    testkit::TempDir m_dir{"shader_hot_reload"}; ///< 各テストが使う空のシェーダーツリー。
};

/// @brief 監視対象の無いツリーの指紋は 0 で、予約も実行中も無い初期状態になる。
TEST_F(ShaderHotReloadServiceTests, EmptyTreeHasZeroFingerprintAndServiceStartsIdle) {
    ASSERT_TRUE(m_dir.IsValid());
    EXPECT_EQ(ShaderHotReloadService::ComputeSourceFingerprint(m_dir.Path()), 0u);
    Write("notes.txt", "ignored");
    EXPECT_EQ(ShaderHotReloadService::ComputeSourceFingerprint(m_dir.Path()), 0u);

    const ShaderHotReloadService service;
    EXPECT_FALSE(service.IsBusy());
    EXPECT_FALSE(service.IsCompiling());
}

/// @brief HLSL の追加・内容変更・削除・改名はいずれも指紋を変える。
TEST_F(ShaderHotReloadServiceTests, FingerprintChangesOnAddEditDeleteAndRename) {
    ASSERT_TRUE(m_dir.IsValid());
    Write("A.hlsl", "float4 main() { return 0; }");
    const auto first = ShaderHotReloadService::ComputeSourceFingerprint(m_dir.Path());
    EXPECT_NE(first, 0u);
    EXPECT_EQ(ShaderHotReloadService::ComputeSourceFingerprint(m_dir.Path()), first);

    Write("B.hlsli", "// include");
    const auto added = ShaderHotReloadService::ComputeSourceFingerprint(m_dir.Path());
    EXPECT_NE(added, first);

    Write("A.hlsl", "float4 main() { return 1.0; }");
    const auto edited = ShaderHotReloadService::ComputeSourceFingerprint(m_dir.Path());
    EXPECT_NE(edited, added);

    std::filesystem::rename(m_dir.File("B.hlsli"), m_dir.File("C.hlsli"));
    const auto renamed = ShaderHotReloadService::ComputeSourceFingerprint(m_dir.Path());
    EXPECT_NE(renamed, edited);

    std::filesystem::remove(m_dir.File("C.hlsli"));
    const auto removed = ShaderHotReloadService::ComputeSourceFingerprint(m_dir.Path());
    EXPECT_NE(removed, renamed);
}

/// @brief コンパイル結果のディレクトリと HLSL 以外のファイルは、指紋に影響しない。
TEST_F(ShaderHotReloadServiceTests, CompiledOutputAndNonShaderFilesDoNotAffectFingerprint) {
    ASSERT_TRUE(m_dir.IsValid());
    Write("A.hlsl", "float4 main() { return 0; }");
    const auto before = ShaderHotReloadService::ComputeSourceFingerprint(m_dir.Path());

    Write("compiled/A.cso", "binary");
    Write("compiled_dx12/B.hlsl", "ignored because the directory is output");
    Write("readme.md", "doc");
    EXPECT_EQ(ShaderHotReloadService::ComputeSourceFingerprint(m_dir.Path()), before);
}

/// @brief 統合スクリプトの変更も指紋を変える (差分コンパイルの入力のため)。
TEST_F(ShaderHotReloadServiceTests, CompileScriptChangeAffectsFingerprint) {
    ASSERT_TRUE(m_dir.IsValid());
    Write("A.hlsl", "float4 main() { return 0; }");
    const auto before = ShaderHotReloadService::ComputeSourceFingerprint(m_dir.Path());
    Write("compile_shaders.ps1", "# script");
    EXPECT_NE(ShaderHotReloadService::ComputeSourceFingerprint(m_dir.Path()), before);
}

/// @brief 同期元が空・存在しないときは、何も同期せず false を返す。
TEST_F(ShaderHotReloadServiceTests, SyncReturnsFalseWithoutCompiledOutput) {
    EXPECT_FALSE(ShaderHotReloadService::SyncCompiledToRuntimeAssets({}));
    ASSERT_TRUE(m_dir.IsValid());
    Write("A.hlsl", "float4 main() { return 0; }");
    EXPECT_FALSE(ShaderHotReloadService::SyncCompiledToRuntimeAssets(m_dir.Path()));
}
} // namespace
} // namespace fbzz::tests
