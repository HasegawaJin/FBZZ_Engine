/// @file    SymbolArchiveTests.cpp
/// @brief   配布した実行ファイルと PDB の照合・配置・世代の保持を、実物の EXE と PDB で検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-31
/// @see Docs/design/crash-report.md
#include <TestKit/TestKit.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Editor/BuildPipeline/SymbolArchive.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <regex>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

constexpr wchar_t IMAGE_NAME[] = L"FBZZPackageLauncher.exe";
constexpr wchar_t PDB_NAME[]   = L"FBZZPackageLauncher.pdb";
constexpr size_t  GUID_BYTES   = 16;

using GuidBytes = std::array<uint8_t, GUID_BYTES>;

/// @brief 保管先で、ある名前のファイルに付いた署名フォルダーの一覧。
std::vector<std::string> SignatureFolders(const std::filesystem::path& store, const wchar_t* name)
{
    std::vector<std::string> folders;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(store / name, error)) {
        folders.push_back(entry.path().filename().string());
    }
    return folders;
}

} // namespace

class SymbolArchiveTest : public testing::Test {
protected:
    /// @brief ビルド出力に見立てたフォルダーへ、同じビルドの EXE と PDB を置く。
    void SetUp() override
    {
        ASSERT_TRUE(m_temp.IsValid());
        ASSERT_TRUE(util::dir_util::EnsureDirectory(m_build));
        const auto beside = util::dir_util::GetExecutableDirectory();
        ASSERT_TRUE(util::file_io::CopyFile(beside / IMAGE_NAME, m_build / IMAGE_NAME));
        ASSERT_TRUE(util::file_io::CopyFile(beside / PDB_NAME, m_build / PDB_NAME));
    }

    bool Archive()
    {
        return editor::ArchivePackageSymbols({ { m_build / IMAGE_NAME, m_build } }, m_store, m_reason);
    }

    /// @brief EXE のデバッグ情報 (RSDS) に続く GUID を書き換え、別のビルドの EXE に見立てる。
    /// @param[out] original 書き換える前の GUID を格納する。
    void ChangeImageGuid(GuidBytes& original)
    {
        constexpr std::array<uint8_t, 4> RSDS{ 'R', 'S', 'D', 'S' };
        std::vector<uint8_t> bytes;
        ASSERT_TRUE(util::file_io::ReadBinary(m_build / IMAGE_NAME, bytes));
        const auto record = std::search(bytes.begin(), bytes.end(), RSDS.begin(), RSDS.end());
        ASSERT_GT(bytes.end() - record, static_cast<std::ptrdiff_t>(RSDS.size() + GUID_BYTES));
        const auto guid = record + RSDS.size();
        std::copy_n(guid, GUID_BYTES, original.begin());
        *guid ^= 0xFF;
        ASSERT_TRUE(util::file_io::WriteBinary(m_build / IMAGE_NAME, bytes.data(), bytes.size()));
    }

    /// @brief PDB 側の同じ GUID も書き換え、EXE と組になる次のビルドに見立てる。
    void ChangePdbGuid(const GuidBytes& original)
    {
        std::vector<uint8_t> bytes;
        ASSERT_TRUE(util::file_io::ReadBinary(m_build / PDB_NAME, bytes));
        size_t replaced = 0;
        for (auto found = std::search(bytes.begin(), bytes.end(), original.begin(), original.end());
             found != bytes.end();
             found = std::search(found + 1, bytes.end(), original.begin(), original.end())) {
            *found ^= 0xFF;
            ++replaced;
        }
        ASSERT_GT(replaced, 0u);
        ASSERT_TRUE(util::file_io::WriteBinary(m_build / PDB_NAME, bytes.data(), bytes.size()));
    }

    testkit::TempDir m_temp{ "SymbolArchive" };          ///< テストが終わると消える作業場所。
    std::filesystem::path m_build = m_temp.Path() / "Build"; ///< EXE と PDB が並ぶビルド出力。
    std::filesystem::path m_store = m_temp.Path() / "Store"; ///< 保管先。最初は存在しない。
    std::string m_reason;                                ///< 最後の失敗の理由。
};

/// @brief デバッガーが探す `<名前>/<署名>/<名前>` に、EXE と PDB が同じ内容で入る。
TEST_F(SymbolArchiveTest, StoresImageAndPdbInTheLayoutDebuggersSearch)
{
    ASSERT_TRUE(Archive()) << m_reason;

    const auto imageFolders = SignatureFolders(m_store, IMAGE_NAME);
    const auto pdbFolders = SignatureFolders(m_store, PDB_NAME);
    ASSERT_EQ(imageFolders.size(), 1u);
    ASSERT_EQ(pdbFolders.size(), 1u);
    // EXE はリンク時刻 8 桁 + 大きさ、PDB は GUID 32 桁 + 世代。どちらも 16 進。
    EXPECT_TRUE(std::regex_match(imageFolders[0], std::regex("[0-9A-F]{8}[0-9a-f]+"))) << imageFolders[0];
    EXPECT_TRUE(std::regex_match(pdbFolders[0], std::regex("[0-9A-F]{33,40}"))) << pdbFolders[0];

    std::vector<uint8_t> original;
    std::vector<uint8_t> stored;
    ASSERT_TRUE(util::file_io::ReadBinary(m_build / PDB_NAME, original));
    ASSERT_TRUE(util::file_io::ReadBinary(m_store / PDB_NAME / pdbFolders[0] / PDB_NAME, stored));
    EXPECT_EQ(stored, original);
    EXPECT_TRUE(util::file_io::Exists(m_store / IMAGE_NAME / imageFolders[0] / IMAGE_NAME));
}

/// @brief 次の版を保管しても、前に配った版の PDB は残る。
TEST_F(SymbolArchiveTest, KeepsTheSymbolsOfThePreviousBuild)
{
    ASSERT_TRUE(Archive()) << m_reason;
    GuidBytes original{};
    ASSERT_NO_FATAL_FAILURE(ChangeImageGuid(original));
    ASSERT_NO_FATAL_FAILURE(ChangePdbGuid(original));

    ASSERT_TRUE(Archive()) << m_reason;
    EXPECT_EQ(SignatureFolders(m_store, PDB_NAME).size(), 2u);
}

/// @brief 同じ名前でも別のビルドの PDB なら受け付けず、保管先に何も作らない。
TEST_F(SymbolArchiveTest, RejectsAPdbFromAnotherBuildWithoutWriting)
{
    GuidBytes original{};
    ASSERT_NO_FATAL_FAILURE(ChangeImageGuid(original));

    EXPECT_FALSE(Archive());
    EXPECT_NE(m_reason.find("another build"), std::string::npos) << m_reason;
    EXPECT_FALSE(util::file_io::Exists(m_store));
}

/// @brief PDB が無ければ、どの実行ファイルの分かを示して失敗する。
TEST_F(SymbolArchiveTest, RejectsAMissingPdbAndNamesTheImage)
{
    ASSERT_TRUE(std::filesystem::remove(m_build / PDB_NAME));

    EXPECT_FALSE(Archive());
    EXPECT_NE(m_reason.find("FBZZPackageLauncher.exe"), std::string::npos) << m_reason;
    EXPECT_FALSE(util::file_io::Exists(m_store));
}

} // namespace fbzz::tests
