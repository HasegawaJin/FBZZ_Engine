/// @file    SaveStoreLoadTests.cpp
/// @brief   SaveStore::Load が、替わっていないファイルの解析だけを省くことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-25
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Util/Files/SaveStore.hpp>
#include <chrono>
#include <filesystem>
#include <string>

namespace fbzz::tests {

/// @note 解析を省いたかは外から見えない。大きさと更新時刻を保ったまま中身だけ替え、古い値が残るかで確かめる。
class SaveStoreLoadTest : public testkit::EngineFixture {
protected:
    using FileTime = std::filesystem::file_time_type;

    /// @param[in] text ファイルの中身。
    /// @param[in] time 書き終えた後に付ける更新時刻。
    void WriteFile(const std::string& text, FileTime time) const
    {
        ASSERT_TRUE(util::file_io::WriteText(m_path, text));
        std::filesystem::last_write_time(m_file, time);
    }

    testkit::TempDir m_temp{ "SaveStoreLoad" }; ///< セーブデータを置く一時フォルダ。
    std::filesystem::path m_file = m_temp.File("save.toml"); ///< 書き換えるファイル。
    std::string m_path = util::path_util::ToUtf8(m_file); ///< m_file の UTF-8 表記。
    FileTime m_longAgo = FileTime::clock::now() - std::chrono::hours(1); ///< 書かれてから時間のたったファイルの更新時刻。
    util::SaveStore m_store{ m_path }; ///< 調べるストア。
};

/// @brief The same file is parsed only once.
TEST_F(SaveStoreLoadTest, TheSameFileIsParsedOnlyOnce)
{
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 1", m_longAgo));
    ASSERT_TRUE(m_store.Load());
    const uint64_t revision = m_store.GetRevision();
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 2", m_longAgo));

    ASSERT_TRUE(m_store.Load());

    EXPECT_EQ(m_store.GetInt("lap"), 1);
    EXPECT_FALSE(m_store.IsDirty());
    EXPECT_NE(m_store.GetRevision(), revision);
}

/// @brief A new write time or size makes the file load again.
TEST_F(SaveStoreLoadTest, ANewWriteTimeOrSizeMakesTheFileLoadAgain)
{
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 1", m_longAgo));
    ASSERT_TRUE(m_store.Load());

    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 2", m_longAgo + std::chrono::minutes(1)));
    ASSERT_TRUE(m_store.Load());
    EXPECT_EQ(m_store.GetInt("lap"), 2);

    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 30", m_longAgo + std::chrono::minutes(1)));
    ASSERT_TRUE(m_store.Load());
    EXPECT_EQ(m_store.GetInt("lap"), 30);
}

/// @brief A file written just now is never trusted.
TEST_F(SaveStoreLoadTest, AFileWrittenJustNowIsNeverTrusted)
{
    const FileTime now = FileTime::clock::now();
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 1", now));
    ASSERT_TRUE(m_store.Load());
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 2", now));

    ASSERT_TRUE(m_store.Load());

    EXPECT_EQ(m_store.GetInt("lap"), 2);
}

/// @brief Loading an unchanged file still drops unsaved changes.
TEST_F(SaveStoreLoadTest, LoadingAnUnchangedFileStillDropsUnsavedChanges)
{
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 1", m_longAgo));
    ASSERT_TRUE(m_store.Load());
    m_store.SetInt("lap", 9);
    m_store.SetInt("pit", 3);

    ASSERT_TRUE(m_store.Load());

    EXPECT_EQ(m_store.GetInt("lap"), 1);
    EXPECT_FALSE(m_store.Has("pit"));
    EXPECT_FALSE(m_store.IsDirty());
}

/// @brief Saving forgets the file that was loaded before.
TEST_F(SaveStoreLoadTest, SavingForgetsTheFileThatWasLoadedBefore)
{
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 1", m_longAgo));
    ASSERT_TRUE(m_store.Load());
    m_store.SetInt("lap", 2);
    ASSERT_TRUE(m_store.Save());
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 1", m_longAgo));

    ASSERT_TRUE(m_store.Load());

    EXPECT_EQ(m_store.GetInt("lap"), 1);
}

/// @brief A removed file loads as empty and is read again when it returns.
TEST_F(SaveStoreLoadTest, ARemovedFileLoadsAsEmptyAndIsReadAgainWhenItReturns)
{
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 1", m_longAgo));
    ASSERT_TRUE(m_store.Load());

    std::filesystem::remove(m_file);
    ASSERT_TRUE(m_store.Load());
    EXPECT_FALSE(m_store.Has("lap"));

    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 1", m_longAgo));
    ASSERT_TRUE(m_store.Load());
    EXPECT_EQ(m_store.GetInt("lap"), 1);
}

/// @brief Another path never reuses the values of the first file.
TEST_F(SaveStoreLoadTest, AnotherPathNeverReusesTheValuesOfTheFirstFile)
{
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 1", m_longAgo));
    ASSERT_TRUE(m_store.Load());
    m_file = m_temp.File("other.toml");
    m_path = util::path_util::ToUtf8(m_file);
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 2", m_longAgo));
    m_store.SetPath(m_path);

    ASSERT_TRUE(m_store.Load());

    EXPECT_EQ(m_store.GetInt("lap"), 2);
}

/// @brief A broken file keeps the previous values and is tried again.
TEST_F(SaveStoreLoadTest, ABrokenFileKeepsThePreviousValuesAndIsTriedAgain)
{
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = 1", m_longAgo));
    ASSERT_TRUE(m_store.Load());
    ASSERT_NO_FATAL_FAILURE(WriteFile("lap = = ", m_longAgo + std::chrono::minutes(1)));

    EXPECT_FALSE(m_store.Load());
    EXPECT_FALSE(m_store.Load());

    EXPECT_EQ(m_store.GetInt("lap"), 1);
}

} // namespace fbzz::tests
