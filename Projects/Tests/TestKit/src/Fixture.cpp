/// @file    Fixture.cpp
/// @brief   基底 fixture の実装。
/// @author  Hasegawa Jin
/// @date    2026-09-02
#include <TestKit/Fixture.hpp>

#include <cstdint>
#include <string>

namespace fbzz::testkit {

namespace {

std::uint64_t Fnv1a(const std::string& text)
{
    // TestKit の基盤は Core を参照しないので、標準の FNV-1a 64 ビットの定数をここに持つ (Core/Util/Fnv1a.hpp と同じ値)。
    // @see http://www.isthe.com/chongo/tech/comp/fnv/index.html FNV Hash
    constexpr std::uint64_t FNV1A_64_OFFSET_BASIS = 14695981039346656037ull;
    constexpr std::uint64_t FNV1A_64_PRIME = 1099511628211ull;
    std::uint64_t hash = FNV1A_64_OFFSET_BASIS;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= FNV1A_64_PRIME;
    }
    return hash;
}

} // namespace

void Fixture::SetUp()
{
    const ::testing::TestInfo* info = ::testing::UnitTest::GetInstance()->current_test_info();
    const std::string          name = info ? std::string(info->test_suite_name()) + "." + info->name()
                                           : std::string("unknown");

    const std::uint64_t seed = Fnv1a(name);
    m_rng                    = DeterministicRng(seed);

    // 失敗した XML / JSON レポートからシードを読めるようにする。
    RecordProperty("rng_seed", std::to_string(seed));
}

} // namespace fbzz::testkit
