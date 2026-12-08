/// @file    FileSystemTests.cpp
/// @brief   一時ディレクトリ内で列挙、コピー、失敗時の原本保護を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/AtomicFileReplace.hpp>
#include <algorithm>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#undef CopyFile
#undef GetCurrentDirectory

namespace fbzz::tests {

namespace dir_util = util::dir_util;
namespace file_io = util::file_io;
namespace path_util = util::path_util;

class FileSystemTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
    }

    testkit::TempDir m_temp{"FileSystem"};
};

/// @brief Enumerates unicode files and directories without depending on order.
TEST_F(FileSystemTest, EnumeratesUnicodeFilesAndDirectoriesWithoutDependingOnOrder)
{
    const auto root = m_temp.Path();
    const auto textFile = root / L"日本語.txt";
    const auto binaryFile = root / "other.bin";
    const auto nested = root / "child" / "nested.txt";
    ASSERT_TRUE(file_io::WriteText(textFile, "text"));
    ASSERT_TRUE(file_io::WriteText(binaryFile, "bytes"));
    ASSERT_TRUE(file_io::WriteText(nested, "nested"));

    auto files = dir_util::ListFiles(root);
    auto recursive = dir_util::ListFilesRecursive(root);
    auto directories = dir_util::ListDirectories(root);
    const auto utf8Root = path_util::ToUtf8(root);
    const auto filtered = dir_util::ListFiles(utf8Root, ".txt");
    const auto all = dir_util::ListAll(utf8Root);

    EXPECT_EQ(files.size(), 2u);
    EXPECT_NE(std::find(files.begin(), files.end(), textFile), files.end());
    EXPECT_NE(std::find(files.begin(), files.end(), binaryFile), files.end());
    EXPECT_EQ(recursive.size(), 3u);
    EXPECT_NE(std::find(recursive.begin(), recursive.end(), nested), recursive.end());
    ASSERT_EQ(directories.size(), 1u);
    EXPECT_EQ(directories[0], root / "child");
    ASSERT_EQ(filtered.size(), 1u);
    EXPECT_TRUE(path_util::SamePath(path_util::FromUtf8(filtered[0]), textFile));
    EXPECT_EQ(dir_util::ListFiles(utf8Root).size(), 2u);
    EXPECT_EQ(all.size(), 3u);
    EXPECT_TRUE(dir_util::ListAll(path_util::ToUtf8(root / "missing")).empty());
    EXPECT_TRUE(dir_util::ListFiles(root / "missing").empty());
    EXPECT_TRUE(dir_util::ListFilesRecursive(root / "missing").empty());
    EXPECT_TRUE(dir_util::ListDirectories(root / "missing").empty());
    EXPECT_TRUE(dir_util::ListFiles(path_util::ToUtf8(root / "missing")).empty());
}

/// @brief Copy honors overwrite and creates destination parents.
TEST_F(FileSystemTest, CopyHonorsOverwriteAndCreatesDestinationParents)
{
    const auto source = m_temp.File("source.txt");
    const auto destination = m_temp.File("child/copy.txt");
    ASSERT_TRUE(file_io::WriteText(source, "original"));
    ASSERT_TRUE(file_io::CopyFile(source, destination, false));
    ASSERT_TRUE(file_io::WriteText(source, "changed"));

    EXPECT_FALSE(file_io::CopyFileA(source, destination, false));
    std::string text;
    ASSERT_TRUE(file_io::ReadText(destination, text));
    EXPECT_EQ(text, "original");
    ASSERT_TRUE(file_io::CopyFileW(source, destination, true));
    ASSERT_TRUE(file_io::ReadText(destination, text));
    EXPECT_EQ(text, "changed");
}

/// @brief Copies nested directories and removes only the copy.
TEST_F(FileSystemTest, CopiesNestedDirectoriesAndRemovesOnlyTheCopy)
{
    const auto source = m_temp.File("source");
    const auto destination = m_temp.File("copy");
    ASSERT_TRUE(file_io::WriteText(source / "nested/file.txt", "original"));

    ASSERT_TRUE(dir_util::CopyDirectoryRecursive(source, destination, false));
    EXPECT_FALSE(dir_util::CopyDirectoryRecursive(source, destination, false));
    ASSERT_TRUE(file_io::WriteText(source / "nested/file.txt", "changed"));
    ASSERT_TRUE(dir_util::CopyDirectoryRecursive(source, destination, true));

    std::string text;
    ASSERT_TRUE(file_io::ReadText(destination / "nested/file.txt", text));
    EXPECT_EQ(text, "changed");
    EXPECT_TRUE(dir_util::RemoveAll(destination));
    EXPECT_TRUE(dir_util::RemoveAll(destination));
    EXPECT_FALSE(file_io::Exists(destination));
    EXPECT_TRUE(file_io::Exists(source / "nested/file.txt"));
}

/// @brief Rejects file operations when a parent is a file.
TEST_F(FileSystemTest, RejectsFileOperationsWhenAParentIsAFile)
{
    const auto blocker = m_temp.File("blocker");
    const auto source = m_temp.File("source.txt");
    const auto destination = blocker / "child.txt";
    ASSERT_TRUE(file_io::WriteText(blocker, "keep"));
    ASSERT_TRUE(file_io::WriteText(source, "source"));

    EXPECT_FALSE(file_io::CopyFile(source, destination));
    EXPECT_FALSE(dir_util::CopyDirectoryRecursive(m_temp.File("missing"), destination));
    EXPECT_FALSE(file_io::Rename(source, destination));
    EXPECT_FALSE(file_io::OpenBinaryWriter(destination).is_open());
    EXPECT_FALSE(file_io::WriteTextAtomic(path_util::ToUtf8(destination), "replacement"));

    std::string text;
    ASSERT_TRUE(file_io::ReadText(blocker, text));
    EXPECT_EQ(text, "keep");
    EXPECT_TRUE(file_io::Exists(source));
}

/// @brief Failed atomic replacement preserves the target and removes the temporary file.
TEST_F(FileSystemTest, FailedAtomicReplacementPreservesTheTargetAndRemovesTheTemporaryFile)
{
    const auto target = m_temp.File("target");
    ASSERT_TRUE(file_io::WriteText(target / "keep.txt", "original"));

    EXPECT_FALSE(file_io::WriteTextAtomic(path_util::ToUtf8(target), "replacement"));

    EXPECT_FALSE(file_io::Exists(m_temp.File(".target.tmp")));
    std::string text;
    ASSERT_TRUE(file_io::ReadText(target / "keep.txt", text));
    EXPECT_EQ(text, "original");
}

/// @brief Resolves existing and missing paths consistently.
TEST_F(FileSystemTest, ResolvesExistingAndMissingPathsConsistently)
{
    const auto file = m_temp.File("file.txt");
    ASSERT_TRUE(file_io::WriteText(file, "text"));

    EXPECT_TRUE(path_util::SamePath(file, m_temp.Path() / "." / "file.txt"));
    EXPECT_FALSE(path_util::SamePath(file, m_temp.Path()));
    EXPECT_TRUE(path_util::SamePath(m_temp.File("missing.txt"), m_temp.File("MISSING.TXT")));
    EXPECT_EQ(path_util::RelativePath(file, m_temp.Path()), std::filesystem::path("file.txt"));
    EXPECT_EQ(path_util::MakeAbsolute(m_temp.Path() / "." / "file.txt"), file);
    EXPECT_EQ(dir_util::GetCurrentDirectoryA(), dir_util::GetCurrentDirectory());
    EXPECT_EQ(dir_util::GetCurrentDirectoryW(), dir_util::GetCurrentDirectory());
    EXPECT_FALSE(dir_util::GetExecutableDirectory().empty());
    EXPECT_TRUE(dir_util::IsDirectory(path_util::ToUtf8(dir_util::GetExecutableDirectory())));
    EXPECT_EQ(file_io::LastWriteTime(m_temp.File("missing")), std::filesystem::file_time_type{});
    std::error_code error;
    const auto expectedTime = std::filesystem::last_write_time(file, error);
    ASSERT_FALSE(error);
    EXPECT_EQ(file_io::LastWriteTime(file), expectedTime);
}

/// @brief Atomic unicode replacement preserves unowned temporary and leaves no owned orphans.
TEST_F(FileSystemTest, AtomicUnicodeReplacementPreservesUnownedTemporaryAndLeavesNoOwnedOrphans)
{
    const auto directory = m_temp.Path() / L"日本語の保存先";
    const auto target = directory / L"設定データ.toml";
    const auto unrelated = directory / L".設定データ.toml.tmp";
    ASSERT_TRUE(file_io::WriteText(target, "old"));
    ASSERT_TRUE(file_io::WriteText(unrelated, "unowned"));
    ASSERT_TRUE(file_io::WriteTextAtomic(path_util::ToUtf8(target), "\xE3\x81\x82-new"));
    std::string text;
    ASSERT_TRUE(file_io::ReadText(target, text));
    EXPECT_EQ(text, "\xE3\x81\x82-new");
    ASSERT_TRUE(file_io::ReadText(unrelated, text));
    EXPECT_EQ(text, "unowned");
    const HANDLE locked = ::CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(locked, INVALID_HANDLE_VALUE);
    struct Close {
        HANDLE handle;
        ~Close() { ::CloseHandle(handle); }
    } close{locked};
    EXPECT_FALSE(file_io::WriteTextAtomic(path_util::ToUtf8(target), "must-not-replace"));
    ASSERT_TRUE(file_io::ReadText(target, text));
    EXPECT_EQ(text, "\xE3\x81\x82-new");
    std::error_code error;
    size_t files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
        (void)entry;
        ++files;
    }
    EXPECT_FALSE(error);
    EXPECT_EQ(files, 2u);
}
/// @brief Atomic binary replacement preserves bytes and locked original.
TEST_F(FileSystemTest, AtomicBinaryReplacementPreservesBytesAndLockedOriginal)
{
    const auto target = m_temp.Path() / L"地形.bin";
    const std::vector<uint8_t> original{0, 13, 10, 255, 0, 128};
    ASSERT_TRUE(file_io::WriteBinaryAtomic(target, original.data(), original.size()));
    std::vector<uint8_t> loaded;
    ASSERT_TRUE(file_io::ReadBinary(target, loaded));
    EXPECT_EQ(loaded, original);
    EXPECT_FALSE(file_io::WriteBinaryAtomic(target, nullptr, 1));

    {
        const HANDLE locked = ::CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(locked, INVALID_HANDLE_VALUE);
        struct Close {
            HANDLE handle;
            ~Close() { ::CloseHandle(handle); }
        } close{locked};
        const std::vector<uint8_t> replacement{42};

        EXPECT_FALSE(file_io::WriteBinaryAtomic(target, replacement.data(), replacement.size()));

        ASSERT_TRUE(file_io::ReadBinary(target, loaded));
        EXPECT_EQ(loaded, original);
        EXPECT_EQ(dir_util::ListAll(path_util::ToUtf8(m_temp.Path())).size(), 1u);
    }

    EXPECT_TRUE(file_io::WriteBinaryAtomic(target, nullptr, 0));
    EXPECT_EQ(std::filesystem::file_size(target), 0u);
}

/// @brief Transient sharing violations are retried with backoff until the attempt succeeds.
TEST_F(FileSystemTest, TransientSharingViolationIsRetriedWithBackoffUntilSuccess)
{
    unsigned calls = 0;
    std::vector<unsigned> sleeps;
    const uint32_t status = util::RetryOnTransientSharingError(
        [&]() -> uint32_t {
            ++calls;
            if (calls == 1) {
                return ERROR_SHARING_VIOLATION;
            }
            if (calls == 2) {
                return ERROR_ACCESS_DENIED;
            }
            return 0;
        },
        util::TransientRetryPolicy{6, 10, 200},
        [&](unsigned delayMs) { sleeps.push_back(delayMs); });

    EXPECT_EQ(status, 0u);
    EXPECT_EQ(calls, 3u);
    EXPECT_EQ(sleeps, (std::vector<unsigned>{10, 20}));
}

/// @brief Retry is bounded and does not retry errors other than sharing violations.
TEST_F(FileSystemTest, TransientRetryIsBoundedAndIgnoresOtherErrors)
{
    unsigned calls = 0;
    unsigned sleepCount = 0;
    const auto countSleep = [&](unsigned) { ++sleepCount; };

    const uint32_t exhausted = util::RetryOnTransientSharingError(
        [&]() -> uint32_t { ++calls; return ERROR_SHARING_VIOLATION; }, util::TransientRetryPolicy{4, 1, 4}, countSleep);
    EXPECT_EQ(exhausted, static_cast<uint32_t>(ERROR_SHARING_VIOLATION));
    EXPECT_EQ(calls, 4u);
    EXPECT_EQ(sleepCount, 3u);

    calls = 0;
    sleepCount = 0;
    const uint32_t other = util::RetryOnTransientSharingError(
        [&]() -> uint32_t { ++calls; return ERROR_DISK_FULL; }, util::TransientRetryPolicy{4, 1, 4}, countSleep);
    EXPECT_EQ(other, static_cast<uint32_t>(ERROR_DISK_FULL));
    EXPECT_EQ(calls, 1u);
    EXPECT_EQ(sleepCount, 0u);
}

/// @brief MoveFileNoReplace publishes to a free name and refuses to overwrite an existing file.
TEST_F(FileSystemTest, MoveFileNoReplacePublishesFreeNameAndKeepsExistingTarget)
{
    const auto source = m_temp.Path() / "source.tmp";
    const auto target = m_temp.Path() / "target.bin";
    ASSERT_TRUE(file_io::WriteText(source, "new"));
    EXPECT_FALSE(util::MoveFileNoReplace(source, target));
    EXPECT_FALSE(file_io::Exists(source));

    ASSERT_TRUE(file_io::WriteText(source, "other"));
    const std::error_code refused = util::MoveFileNoReplace(source, target);
    EXPECT_TRUE(refused);
    EXPECT_TRUE(file_io::Exists(source));
    std::string loaded;
    ASSERT_TRUE(file_io::ReadText(path_util::ToUtf8(target), loaded));
    EXPECT_EQ(loaded, "new");
}

} /// @note namespace fbzz::tests
