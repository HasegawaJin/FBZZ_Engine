/// @file    DX12PassMarkerTrackTests.cpp
/// @brief   GPU が書いた番号から、止まったパス・巻き込まれたパス・直前のパスの名前が分かることを GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include <TestKit/TestKit.hpp>
#include "../../../../Graphics/src/RHI/Platform/DX12/Commands/DX12PassMarkerTrack.hpp"

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

class DX12PassMarkerTrackTest : public testkit::Fixture {
protected:
    /// @brief 開いた区間を閉じ、終わりの値を返す。
    static uint32_t End(renderer::DX12PassMarkerTrack& track)
    {
        uint32_t value = 0;
        EXPECT_TRUE(track.End(value));
        return value;
    }

    /// @brief 報告の行を改行でつなぐ。
    static std::string Describe(const renderer::DX12PassMarkerTrack& track, uint32_t begun, uint32_t ended)
    {
        std::string text;
        for (const auto& line : track.Describe("Graphics Queue", begun, ended)) {
            text += line + '\n';
        }
        return text;
    }

    renderer::DX12PassMarkerTrack m_track; ///< 試験対象。
};
} // namespace

/// @brief 始まって終わっていないパスは、外側の区間と一緒に名前が出る。直前に終わったパスと、まだ始まっていないパスも分かる。
TEST_F(DX12PassMarkerTrackTest, StoppedPassIsNamedWithItsOuterScopes)
{
    (void)m_track.Begin("Frame 7");
    (void)m_track.Begin("ShadowPass");
    const uint32_t shadowEnd = End(m_track);
    const uint32_t gbufferBegin = m_track.Begin("GBufferPass");
    (void)End(m_track);
    (void)m_track.Begin("LightingPass");
    (void)End(m_track);
    (void)End(m_track);

    const std::string text = Describe(m_track, gbufferBegin, shadowEnd);

    EXPECT_NE(text.find("\"Graphics Queue\" stopped inside: Frame 7 > GBufferPass\n"), std::string::npos) << text;
    EXPECT_NE(text.find("last finished: ShadowPass\n"), std::string::npos) << text;
    EXPECT_NE(text.find("not started: LightingPass\n"), std::string::npos) << text;
    EXPECT_EQ(text.find("also started"), std::string::npos) << text;
}

/// @brief GPU は前のパスを待たずに次のパスを始める。終わっていないパスが複数あれば、最も古いものを疑い、残りは別の行に出す。
TEST_F(DX12PassMarkerTrackTest, OldestUnfinishedPassIsBlamedFirst)
{
    (void)m_track.Begin("HungPass");
    (void)End(m_track);
    (void)m_track.Begin("NextPass");
    (void)End(m_track);
    const uint32_t lastBegin = m_track.Begin("LastPass");
    (void)End(m_track);

    const std::string text = Describe(m_track, lastBegin, 0);

    EXPECT_NE(text.find("stopped inside: HungPass\n"), std::string::npos) << text;
    EXPECT_NE(text.find("also started: NextPass\n"), std::string::npos) << text;
    EXPECT_NE(text.find("also started: LastPass\n"), std::string::npos) << text;
    EXPECT_EQ(text.find("last finished"), std::string::npos) << "1 つも終わっていない\n" << text;
}

/// @brief 終わっていないパスが多すぎるときは、件数だけにまとめる。
TEST_F(DX12PassMarkerTrackTest, LongListOfFollowersIsShortened)
{
    uint32_t lastBegin = 0;
    for (int index = 0; index < 50; ++index) {
        lastBegin = m_track.Begin("Pass " + std::to_string(index));
        (void)End(m_track);
    }

    const std::vector<std::string> lines = m_track.Describe("Graphics Queue", lastBegin, 0);

    EXPECT_LE(lines.size(), 12u);
    EXPECT_NE(Describe(m_track, lastBegin, 0).find("... and 42 more\n"), std::string::npos) << Describe(m_track, lastBegin, 0);
}

/// @brief 始めたパスをすべて終えたキューは疑わない。別のキューを待っていることがあるので、次に始まるはずのパスは出す。
TEST_F(DX12PassMarkerTrackTest, FinishedQueueIsNotBlamed)
{
    const uint32_t begun = m_track.Begin("ShadowPass");
    const uint32_t ended = End(m_track);
    (void)m_track.Begin("GBufferPass");

    const std::string text = Describe(m_track, begun, ended);

    EXPECT_NE(text.find("finished every pass it had started\n"), std::string::npos) << text;
    EXPECT_EQ(text.find("stopped inside"), std::string::npos) << text;
    EXPECT_NE(text.find("last finished: ShadowPass\n"), std::string::npos) << text;
    EXPECT_NE(text.find("not started: GBufferPass\n"), std::string::npos) << text;
}

/// @brief 1 度も記録していないキュー (使わなかった非同期コンピュートなど) は、行を出さない。
TEST_F(DX12PassMarkerTrackTest, UnusedQueueIsSilent)
{
    EXPECT_TRUE(m_track.Describe("Async Compute Queue", 0, 0).empty());
    uint32_t value = 123;
    EXPECT_FALSE(m_track.End(value)) << "開いていない区間を閉じている";
    EXPECT_EQ(value, 123u);
}

/// @brief 覚えられる数を超えて記録し続けても、最近のパスは正しい名前で出る。
TEST_F(DX12PassMarkerTrackTest, OldScopesAreOverwritten)
{
    uint32_t begun = 0;
    uint32_t ended = 0;
    const std::size_t count = renderer::DX12PassMarkerTrack::SCOPE_CAPACITY * 2 + 3;
    for (std::size_t index = 0; index < count; ++index) {
        begun = m_track.Begin("Pass " + std::to_string(index));
        const uint32_t end = End(m_track);
        ended = index + 1 < count ? end : ended;
    }

    const std::string text = Describe(m_track, begun, ended);

    EXPECT_NE(text.find("stopped inside: Pass " + std::to_string(count - 1) + "\n"), std::string::npos) << text;
    EXPECT_NE(text.find("last finished: Pass " + std::to_string(count - 2) + "\n"), std::string::npos) << text;
}

/// @brief 1 つの外側の区間の中で上限を超えても、外側は名前を失うだけで、閉じる順番は崩れない。
TEST_F(DX12PassMarkerTrackTest, OverwrittenOuterScopeCanStillBeClosed)
{
    (void)m_track.Begin("Frame");
    for (std::size_t index = 0; index < renderer::DX12PassMarkerTrack::SCOPE_CAPACITY; ++index) {
        (void)m_track.Begin("Pass");
        (void)End(m_track);
    }
    const uint32_t frameEnd = End(m_track);
    const uint32_t begun = m_track.Begin("NextFrame");

    const std::string text = Describe(m_track, begun, frameEnd);

    EXPECT_NE(text.find("stopped inside: NextFrame\n"), std::string::npos) << text;
    EXPECT_NE(text.find("last finished: Pass\n"), std::string::npos) << text;
}

/// @brief GPU が書く番号は 32 bit で、描画し続けると 1 日ほどで一周する。一周をまたいでも、止まったパスを取り違えない。
TEST_F(DX12PassMarkerTrackTest, SerialWrapsAroundSafely)
{
    renderer::DX12PassMarkerTrack track{std::numeric_limits<uint32_t>::max() - 2u};
    (void)track.Begin("BeforeWrap");
    const uint32_t beforeEnd = End(track);
    const uint32_t acrossBegin = track.Begin("AcrossWrap");
    (void)End(track);
    ASSERT_LT(acrossBegin, beforeEnd) << "一周をまたいでいない";

    const std::string text = Describe(track, acrossBegin, beforeEnd);

    EXPECT_NE(text.find("stopped inside: AcrossWrap\n"), std::string::npos) << text;
    EXPECT_NE(text.find("last finished: BeforeWrap\n"), std::string::npos) << text;
}

} // namespace fbzz::tests
