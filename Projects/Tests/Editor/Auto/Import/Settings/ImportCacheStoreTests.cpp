/// @file    ImportCacheStoreTests.cpp
/// @brief   Library/ImportCache.toml の読み書きと、guid 付け替え・破棄・旧形式の無視。
/// @author  Hasegawa Jin
/// @date    2026-09-10
///
/// この索引のキーは guid で、生成物の置き場所 `Library/Baked/<guid>/` と対になっている。
/// 片方だけ動かすと «記録はあるのに焼き上がりが無い» / «焼き上がりはあるのに記録が無い» に
/// なり、どちらも起動のたびの焼き直しとして表に出る。対で動くことをここで固定する。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Editor/Import/Settings/ImportCacheStore.hpp>
#include <Engine/Asset/AssetDatabase.hpp>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fbzz::tests {
namespace {

using editor::ImportCacheStore;

constexpr const char* kGuidA = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr const char* kGuidB = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

void WriteFile(const std::filesystem::path& path, const std::string& text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << text;
}

std::string ReadFile(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

ImportCacheStore::Entry MakeEntry(const char* content, const char* settings,
                                  uint64_t size = 100, int64_t mtime = 1000)
{
    ImportCacheStore::Entry entry;
    entry.contentHash  = content;
    entry.settingsHash = settings;
    entry.size  = size;
    entry.mtime = mtime;
    return entry;
}

} // namespace

class ImportCacheStoreTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        testkit::EngineFixture::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
        std::filesystem::create_directories(AssetsRoot());
        // ImportCacheStore は AssetDatabase::ProjectRoot() から保存先を決める。
        asset::AssetDatabase::Init(AssetsRoot().generic_string());
    }

    void TearDown() override
    {
        asset::AssetDatabase::Shutdown();
        testkit::EngineFixture::TearDown();
    }

    std::filesystem::path AssetsRoot() const { return m_temp.File("Assets"); }
    std::filesystem::path CacheFile() const
    {
        return m_temp.Path() / "Library" / "ImportCache.toml";
    }

private:
    testkit::TempDir m_temp{"importcache"};
};

/// @brief Saves and reads back every field.
TEST_F(ImportCacheStoreTest, SavesAndReadsBackEveryField)
{
    ASSERT_TRUE(ImportCacheStore::Save(kGuidA, MakeEntry("c0ffee", "5e771465", 4096, 987654)));

    const ImportCacheStore::Entry loaded = ImportCacheStore::Load(kGuidA);
    EXPECT_EQ(loaded.contentHash,  "c0ffee");
    EXPECT_EQ(loaded.settingsHash, "5e771465");
    EXPECT_EQ(loaded.size,  4096u);
    EXPECT_EQ(loaded.mtime, 987654);
    EXPECT_FALSE(loaded.Empty());
}

/// @brief Writes the record to disk.
TEST_F(ImportCacheStoreTest, WritesTheRecordToDisk)
{
    ASSERT_TRUE(ImportCacheStore::Save(kGuidA, MakeEntry("c0ffee", "5e771465")));

    ASSERT_TRUE(std::filesystem::exists(CacheFile()));
    const std::string text = ReadFile(CacheFile());
    EXPECT_NE(text.find(kGuidA), std::string::npos);
    EXPECT_NE(text.find("content = 'c0ffee'"), std::string::npos);
}

/// @brief Unknown GUID reads back empty.
TEST_F(ImportCacheStoreTest, UnknownGuidReadsBackEmpty)
{
    EXPECT_TRUE(ImportCacheStore::Load(kGuidB).Empty());
    EXPECT_TRUE(ImportCacheStore::Load("").Empty());
}

/// @brief Rejects a GUID that is not 32 hex.
TEST_F(ImportCacheStoreTest, RejectsAGuidThatIsNot32Hex)
{
    // guid をそのまま TOML のキーとして書くため、壊れた値を通すとファイルごと道連れになる。
    EXPECT_FALSE(ImportCacheStore::Save("not-a-guid", MakeEntry("c0ffee", "5e771465")));
    EXPECT_FALSE(ImportCacheStore::Save("'; drop = 1", MakeEntry("c0ffee", "5e771465")));
}

/// @brief Rejects an incomplete entry.
TEST_F(ImportCacheStoreTest, RejectsAnIncompleteEntry)
{
    ImportCacheStore::Entry noContent;
    noContent.settingsHash = "5e771465";
    EXPECT_FALSE(ImportCacheStore::Save(kGuidA, noContent));

    ImportCacheStore::Entry noSettings;
    noSettings.contentHash = "c0ffee";
    EXPECT_FALSE(ImportCacheStore::Save(kGuidA, noSettings));
}

/// @brief Rekey moves the record to the new GUID.
TEST_F(ImportCacheStoreTest, RekeyMovesTheRecordToTheNewGuid)
{
    // guid を振り直すときは生成物 (`Library/Baked/<guid>/`) も移る。記録が付いていかないと焼き上がりが揃っているのに «未 import» と判定される。
    ASSERT_TRUE(ImportCacheStore::Save(kGuidA, MakeEntry("c0ffee", "5e771465")));

    EXPECT_TRUE(ImportCacheStore::Rekey(kGuidA, kGuidB));

    EXPECT_TRUE(ImportCacheStore::Load(kGuidA).Empty());
    EXPECT_EQ(ImportCacheStore::Load(kGuidB).contentHash, "c0ffee");
}

/// @brief Rekey of an unknown GUID is harmless.
TEST_F(ImportCacheStoreTest, RekeyOfAnUnknownGuidIsHarmless)
{
    EXPECT_TRUE(ImportCacheStore::Rekey(kGuidA, kGuidB));
    EXPECT_TRUE(ImportCacheStore::Load(kGuidB).Empty());
}

/// @brief Forget drops only the named records.
TEST_F(ImportCacheStoreTest, ForgetDropsOnlyTheNamedRecords)
{
    ASSERT_TRUE(ImportCacheStore::Save(kGuidA, MakeEntry("aaa", "5e771465")));
    ASSERT_TRUE(ImportCacheStore::Save(kGuidB, MakeEntry("bbb", "5e771465")));

    EXPECT_EQ(ImportCacheStore::Forget({ kGuidA }), 1u);

    EXPECT_TRUE(ImportCacheStore::Load(kGuidA).Empty());
    EXPECT_EQ(ImportCacheStore::Load(kGuidB).contentHash, "bbb");
}

/// @brief Refresh stamp moves the marker but keeps the hash.
TEST_F(ImportCacheStoreTest, RefreshStampMovesTheMarkerButKeepsTheHash)
{
    // 中身を読んで «変わっていなかった» と分かった直後の更新。ここで新しい時刻を覚えないと、
    // touch されたファイルを以降ずっと読み直すことになる。
    ASSERT_TRUE(ImportCacheStore::Save(kGuidA, MakeEntry("c0ffee", "5e771465", 100, 1000)));

    EXPECT_TRUE(ImportCacheStore::RefreshStamp(kGuidA, 100, 2000));

    const ImportCacheStore::Entry loaded = ImportCacheStore::Load(kGuidA);
    // fingerprint は触らない
    EXPECT_EQ(loaded.contentHash, "c0ffee");
    EXPECT_EQ(loaded.mtime, 2000);
}

/// @brief Refresh stamp of an unknown GUID does nothing.
TEST_F(ImportCacheStoreTest, RefreshStampOfAnUnknownGuidDoesNothing)
{
    EXPECT_FALSE(ImportCacheStore::RefreshStamp(kGuidA, 1, 1));
}

/// @brief Ignores the retired path-and-time record.
TEST_F(ImportCacheStoreTest, IgnoresTheRetiredPathAndTimeRecord)
{
    // 旧形式 (source) は原本の «中身» ではなくパスと更新時刻から作られていた。値として使えないので読まない。
    // 旧記録だけの guid は «未記録» になり、IsOutdated が mtime 判定へ落とす。
    WriteFile(CacheFile(),
              "count = 1\n\n[hashes]\n"
              "'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa' = "
              "{ source = 'deadbeef', settings = '5e771465' }\n");

    const ImportCacheStore::Entry loaded = ImportCacheStore::Load(kGuidA);
    EXPECT_TRUE(loaded.contentHash.empty());
    EXPECT_TRUE(loaded.Empty());
}

/// @brief Survives a corrupt cache file.
TEST_F(ImportCacheStoreTest, SurvivesACorruptCacheFile)
{
    // 壊れていても復旧は要らない。空から作り直せば、次の走査で焼き直されるだけ。
    WriteFile(CacheFile(), "this is not = = toml [[[");

    EXPECT_TRUE(ImportCacheStore::Load(kGuidA).Empty());
    EXPECT_TRUE(ImportCacheStore::Save(kGuidA, MakeEntry("c0ffee", "5e771465")));
    EXPECT_EQ(ImportCacheStore::Load(kGuidA).contentHash, "c0ffee");
}

/// @brief Concurrent saves from many threads all land in the file, with no temporary file left behind.
TEST_F(ImportCacheStoreTest, ConcurrentSavesAllLandInTheFileAndLeaveNoTemporaryFile)
{
    // 修正前は s_importCacheMutex を持ったままファイルを書いていた (他の Load が書き込み中ずっと待たされる) うえ、書き込みが直書きで、途中で読むと半端な内容が見えた。
    // 今はロックの中で全文を作り、ロックを手放してから一時ファイル経由で書く。順番が入れ替わっても、新しい写しを古い写しが上書きしない。
    // 最後に書かれたファイルは、全スレッドの変更をすべて含む完全な内容でなければならない。
    constexpr int kThreadCount = 8;
    constexpr int kPerThread   = 12;
    auto guidFor = [](int thread, int index) {
        char buffer[33];
        std::snprintf(buffer, sizeof(buffer), "%016x%016x", thread + 1, index + 1);
        return std::string(buffer);
    };

    std::atomic<bool> go{false};
    std::atomic<int>  failures{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreadCount; ++t) {
        threads.emplace_back([&, t] {
            while (!go.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (int i = 0; i < kPerThread; ++i) {
                if (!ImportCacheStore::Save(guidFor(t, i), MakeEntry("c0ffee", "5e771465"))) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
                // 書き込み中でも Load は返る (ロックを持ったままファイルを書かない)。
                (void)ImportCacheStore::Load(guidFor(t, i));
            }
        });
    }
    go.store(true, std::memory_order_release);
    for (auto& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(failures.load(), 0);

    const std::string onDisk = ReadFile(CacheFile());
    EXPECT_NE(onDisk.find("count = " + std::to_string(kThreadCount * kPerThread)), std::string::npos);
    for (int t = 0; t < kThreadCount; ++t) {
        for (int i = 0; i < kPerThread; ++i) {
            EXPECT_NE(onDisk.find(guidFor(t, i)), std::string::npos);
        }
    }
    for (const auto& entry : std::filesystem::directory_iterator(CacheFile().parent_path())) {
        EXPECT_NE(entry.path().extension().string(), ".tmp");
    }
}

} // namespace fbzz::tests
