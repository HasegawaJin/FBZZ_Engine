/// @file    ManagedRenderTransfersTests.cpp
/// @brief   線の点列を小分けに渡す受け取りの、原子性・全件転送・birth と caller fence を CPU kernel で検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include "../../../../../Engine/src/Scene/Managed/Services/Rendering/ManagedRenderTransfers.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/ManagedServiceCall.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/ManagedServicesBridge.hpp"
#include "../../../../../Engine/src/Scene/Managed/Objects/ManagedObjectControls.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace fbzz::tests {
using RenderTransferStatus = scene::ManagedBridgeStatus;
using RenderTransferOp = scene::ManagedBridgeOp;

class ManagedRenderTransfersTest : public testkit::EngineFixture {
protected:
    scene::Scene m_scene;
    scene::GameObject* m_object = nullptr;
    scene::Script m_view;
    scene::managed_detail::ManagedRenderTransfers m_transfers;
    scene::managed_detail::ManagedServiceResult m_result;
    scene::ManagedBridgeRequest m_request;
    bool m_previousPlay = false;

    void SetUp() override
    {
        EngineFixture::SetUp();
        m_previousPlay = scene::Script::IsInPlayMode();
        scene::Script::SetInPlayMode(true);
        m_object = &m_scene.CreateGameObject("Geometry transfer");
        m_view.SetContext(&m_scene, m_object);
        auto& line = m_object->AddComponent<scene::LineRendererComponent>();
        line.points = {{7, 8, 9}};
        line.enabled = false;
        m_request.ownerId = 11;
        m_request.instanceId = 12;
        m_request.generation = 13;
        m_request.callId = 14;
        m_request.integer = 15;
    }
    void TearDown() override
    {
        m_transfers.EndCall(m_request.callId);
        m_view.SetContext(nullptr, nullptr);
        m_scene.Clear();
        scene::Script::SetInPlayMode(m_previousPlay);
        EngineFixture::TearDown();
    }
    RenderTransferStatus Run(RenderTransferOp op, uint32_t selector, int64_t integer = 0,
        std::span<const float> values = {}, std::span<const std::string> text = {})
    {
        m_request.op = op;
        m_request.index = selector;
        const scene::managed_detail::ManagedServiceCall call{m_scene, m_view, m_view, *m_object, nullptr, m_request, integer, values, text, false};
        return m_transfers.Run(call, m_result);
    }
    int64_t BeginLine(uint32_t count, bool world = false)
    {
        const std::array<float, 1> mode{world ? 1.0f : 0.0f};
        EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 50, count, mode), RenderTransferStatus::OK);
        return m_result.integer;
    }
    void ExpectOriginalLine()
    {
        const auto* line = m_object->GetComponent<scene::LineRendererComponent>();
        ASSERT_NE(line, nullptr);
        ASSERT_EQ(line->points.size(), 1U);
        EXPECT_VEC3_NEAR(line->points[0], (math::Vector3{7, 8, 9}), testkit::kTolerance);
        EXPECT_EQ(line->space, scene::LineSpace::Local);
    }
};

/// @brief Large line pages publish every point only at commit and preserve enabled.
TEST_F(ManagedRenderTransfersTest, LargeLinePagesPublishEveryPointOnlyAtCommitAndPreserveEnabled)
{
    constexpr uint32_t count = 5003;
    const int64_t token = BeginLine(count, true);
    ASSERT_GT(token, 0);
    for (uint32_t offset = 0; offset < count;) {
        const uint32_t take = std::min<uint32_t>(42, count - offset);
        std::vector<float> values;
        values.reserve(take * 3);
        for (uint32_t index = 0; index < take; ++index) {
            values.push_back(static_cast<float>(offset + index));
            values.push_back(2);
            values.push_back(3);
        }
        const std::array<std::string, 1> text{std::to_string(offset)};
        ASSERT_EQ(Run(RenderTransferOp::SERVICE_LINE, 51, token, values, text), RenderTransferStatus::OK);
        offset += take;
        EXPECT_EQ(m_result.integer, offset);
        ExpectOriginalLine();
    }
    ASSERT_EQ(Run(RenderTransferOp::SERVICE_LINE, 52, token), RenderTransferStatus::OK);
    EXPECT_EQ(m_result.integer, 1);
    const auto& line = *m_object->GetComponent<scene::LineRendererComponent>();
    ASSERT_EQ(line.points.size(), count);
    EXPECT_VEC3_NEAR(line.points.back(), (math::Vector3{5002, 2, 3}), testkit::kTolerance);
    EXPECT_EQ(line.space, scene::LineSpace::World);
    EXPECT_FALSE(line.enabled);
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 52, token), RenderTransferStatus::NOT_FOUND);
}

/// @brief Edit visual line commit under live callback scope.
TEST_F(ManagedRenderTransfersTest, EditVisualLineCommitUnderLiveCallbackScope)
{
    scene::Script::SetInPlayMode(false);
    const int64_t token = BeginLine(1, true);
    const std::array<float, 3> point{1, 2, 3};
    const std::array<std::string, 1> first{"0"};
    ASSERT_EQ(Run(RenderTransferOp::SERVICE_LINE, 51, token, point, first), RenderTransferStatus::OK);
    ASSERT_EQ(Run(RenderTransferOp::SERVICE_LINE, 52, token), RenderTransferStatus::OK);
    const auto& line = *m_object->GetComponent<scene::LineRendererComponent>();
    ASSERT_EQ(line.points.size(), 1U);
    EXPECT_VEC3_NEAR(line.points[0], (math::Vector3{1, 2, 3}), testkit::kTolerance);
    EXPECT_EQ(line.space, scene::LineSpace::World);
    const std::array<float, 1> mode{0};
    m_request.flags = 1;
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 50, 0, mode), RenderTransferStatus::INVALID_ARGUMENT);
}

/// @brief Incomplete out of order oversized and nonfinite line pages leave live geometry unchanged.
TEST_F(ManagedRenderTransfersTest, IncompleteOutOfOrderOversizedAndNonfiniteLinePagesLeaveLiveGeometryUnchanged)
{
    const std::array<float, 3> point{1, 2, 3};
    const std::array<std::string, 1> first{"0"}, second{"1"};
    int64_t token = BeginLine(2);
    ASSERT_EQ(Run(RenderTransferOp::SERVICE_LINE, 51, token, point, first), RenderTransferStatus::OK);
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 52, token), RenderTransferStatus::INVALID_ARGUMENT);
    ExpectOriginalLine();
    token = BeginLine(2);
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 51, token, point, second), RenderTransferStatus::INVALID_ARGUMENT);
    ExpectOriginalLine();
    token = BeginLine(43);
    const std::array<float, 129> oversized{};
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 51, token, oversized, first), RenderTransferStatus::INVALID_ARGUMENT);
    ExpectOriginalLine();
    token = BeginLine(1);
    const std::array<float, 3> nonfinite{1, 2, std::numeric_limits<float>::infinity()};
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 51, token, nonfinite, first), RenderTransferStatus::INVALID_ARGUMENT);
    ExpectOriginalLine();
    const std::array<float, 1> mode{0};
    m_result.integer = 987;
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 50, INT64_MAX, mode), RenderTransferStatus::INVALID_ARGUMENT);
    EXPECT_EQ(m_result.integer, 987);
    ExpectOriginalLine();
}

/// @brief Checks all scope fields and target birth fence one reception without mutating output.
TEST_F(ManagedRenderTransfersTest, AllScopeFieldsAndTargetBirthFenceOneReceptionWithoutMutatingOutput)
{
    const int64_t token = BeginLine(1);
    const auto original = m_request;
    const std::array<float, 3> point{1, 2, 3};
    const std::array<std::string, 1> offset{"0"};
    for (auto field : std::array{&scene::ManagedBridgeRequest::ownerId, &scene::ManagedBridgeRequest::instanceId,
        &scene::ManagedBridgeRequest::generation, &scene::ManagedBridgeRequest::callId}) {
        m_request = original;
        ++(m_request.*field);
        m_result.integer = 789;
        EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 51, token, point, offset), RenderTransferStatus::INVALID_SCOPE);
        EXPECT_EQ(m_result.integer, 789);
        ExpectOriginalLine();
    }
    m_request = original;
    ++m_request.integer;
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 51, token, point, offset), RenderTransferStatus::INVALID_SCOPE);
    m_request = original;
    auto* previous = m_object;
    m_object = &m_scene.CreateGameObject("Other target");
    m_object->AddComponent<scene::LineRendererComponent>();
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 51, token, point, offset), RenderTransferStatus::INVALID_SCOPE);
    m_object = previous;
    m_object->RemoveComponent<scene::LineRendererComponent>();
    m_object->AddComponent<scene::LineRendererComponent>().points = {{7, 8, 9}};
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 51, token, point, offset), RenderTransferStatus::NOT_FOUND);
    ExpectOriginalLine();
}

/// @brief Abort call owner and generation cleanup reclaim every candidate and resource limit.
TEST_F(ManagedRenderTransfersTest, AbortCallOwnerAndGenerationCleanupReclaimEveryCandidateAndResourceLimit)
{
    std::vector<int64_t> tokens;
    for (uint32_t index = 0; index < 32; ++index) tokens.push_back(BeginLine(0));
    const std::array<float, 1> mode{0};
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 50, 0, mode), RenderTransferStatus::PENDING_LIMIT);
    ASSERT_EQ(Run(RenderTransferOp::SERVICE_LINE, 53, tokens.front()), RenderTransferStatus::OK);
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 52, tokens.front()), RenderTransferStatus::NOT_FOUND);
    const int64_t replacement = BeginLine(0);
    ASSERT_GT(replacement, 0);
    m_transfers.EndCall(m_request.callId);
    for (int64_t token : tokens) EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 52, token), RenderTransferStatus::NOT_FOUND);
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 52, replacement), RenderTransferStatus::NOT_FOUND);
    int64_t token = BeginLine(0);
    m_transfers.CancelOwner(m_request.ownerId);
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 52, token), RenderTransferStatus::NOT_FOUND);
    token = BeginLine(0);
    m_transfers.RetireGeneration(m_request.generation);
    EXPECT_EQ(Run(RenderTransferOp::SERVICE_LINE, 52, token), RenderTransferStatus::NOT_FOUND);
    ExpectOriginalLine();
}

} /// @note namespace fbzz::tests
