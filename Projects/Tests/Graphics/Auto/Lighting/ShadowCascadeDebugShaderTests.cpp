/// @file    ShadowCascadeDebugShaderTests.cpp
/// @brief   影のカスケードの色分け表示が書く色を、実 GPU の読み戻しで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include "../../Fixtures/EmptyOwnerFixture.hpp"
#include "../../Fixtures/GraphicsQualityFixture.hpp"
#include "../../Fixtures/PassRunFixture.hpp"
#include <Graphics/Features/Geometry/Lighting/ShadowCascadeDebugPass.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Constants/ShadowConstantsCB.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <array>
#include <vector>

namespace fbzz::tests {
namespace {

constexpr uint32_t SIZE = 8; ///< 描画先の 1 辺 (px)。フィクスチャの画面と同じ。
constexpr math::Vector4 SOURCE_COLOR{0.5f, 0.25f, 1.0f, 0.75f}; ///< 色を掛ける前の HDR の色。
constexpr std::array<float, 4> SPLIT_FAR{4.0f, 8.0f, 12.0f, 16.0f}; ///< 各カスケードが受け持つ範囲の終わり。カメラからの前方距離 [m]。

/// @brief カスケードごとの色 (Shadow.hlsli の FBZZ_CASCADE_DEBUG_COLOR と、範囲の外の色)。
constexpr std::array<math::Vector3, 5> TINTS{{
    {0.35f, 1.00f, 0.35f}, {1.00f, 0.95f, 0.35f}, {1.00f, 0.60f, 0.30f}, {1.00f, 0.35f, 0.35f}, {0.45f, 0.45f, 0.55f}}};

class ShadowCascadeDebugShaderTest : public GraphicsQualityShaderTest {
protected:
    /// @brief 影の定数を作る。どのカスケードの行列も全域を覆うので、距離だけで担当が決まる。
    r::ResourceHandle<r::ConstantBufferTag> CreateShadowConstants()
    {
        r::ShadowConstantsCB shadow{};
        for (auto& matrix : shadow.cascadeViewProjection) {
            matrix = {};
            matrix.m[3][3] = 1.0f;
        }
        shadow.cascadeCount = 4;
        shadow.cascadeDebugView = 1;
        shadow.cascadeSplitFar = {SPLIT_FAR[0], SPLIT_FAR[1], SPLIT_FAR[2], SPLIT_FAR[3]};
        const auto position = m_camera.m_position;
        shadow.shadowCameraPosition = {position.x, position.y, position.z, 1.0f};
        shadow.shadowCameraForward = {0.0f, 0.0f, 1.0f, 0.0f};
        const auto buffer = m_resources->Buffers().CreateConstant(sizeof(shadow));
        m_resources->Update(buffer, &shadow, sizeof(shadow));
        return buffer;
    }

    /// @brief 描画先の全画素を読み戻す。
    std::vector<float> ReadPixels(r::ResourceHandle<r::RenderTargetTag> target)
    {
        std::vector<float> pixels;
        uint32_t width = 0;
        uint32_t height = 0;
        const bool captured = m_bundle.renderer->CaptureRenderTargetToLinearRGBA(target, *m_resources, pixels, width, height);
        EXPECT_TRUE(captured && width == SIZE && height == SIZE);
        pixels.resize(static_cast<size_t>(SIZE) * SIZE * 4);
        return pixels;
    }

    /// @brief 1 画素の色が、元の色へ tint を掛けたものかを確かめる。アルファは変わらない。
    static void ExpectTinted(const std::vector<float>& pixels, uint32_t x, uint32_t y, const math::Vector3& tint)
    {
        const float* color = &pixels[(static_cast<size_t>(y) * SIZE + x) * 4];
        EXPECT_NEAR(color[0], SOURCE_COLOR.x * tint.x, 0.002f);
        EXPECT_NEAR(color[1], SOURCE_COLOR.y * tint.y, 0.002f);
        EXPECT_NEAR(color[2], SOURCE_COLOR.z * tint.z, 0.002f);
        EXPECT_NEAR(color[3], SOURCE_COLOR.w, 0.002f);
    }
};

/// @brief 深度から復元した距離で担当のカスケードの色が付き、何も描かれていない画素は変わらない。
TEST_F(ShadowCascadeDebugShaderTest, ColorsEachPixelByItsViewDistance)
{
    // 左端の列は空 (深度 0)。続く列は、各カスケードの中ほどと、最後の範囲より奥に置く。
    constexpr std::array<float, 5> DISTANCES{2.0f, 6.0f, 10.0f, 14.0f, 18.0f};
    std::array<uint8_t, SIZE * SIZE * 4> depth{};
    for (uint32_t y = 0; y < SIZE; ++y) {
        for (uint32_t column = 0; column < DISTANCES.size(); ++column) {
            const float ndc = (m_camera.m_far - DISTANCES[column]) / (m_camera.m_far - m_camera.m_near);
            depth[(static_cast<size_t>(y) * SIZE + column + 1) * 4] = static_cast<uint8_t>(std::lround(ndc * 255.0f));
        }
    }
    const auto depthTexture = m_resources->Textures().Create(depth.data(), SIZE, SIZE);
    const auto shader = m_resources->Shaders().Load("Assets/Shaders/Debug/ShadowCascadeDebug.hlsl");
    ASSERT_TRUE(depthTexture.IsValid() && shader.IsValid());

    Begin();
    const auto shadow = CreateShadowConstants();
    m_bundle.renderer->SetRenderTarget(m_delta, *m_resources);
    m_bundle.renderer->Clear(SOURCE_COLOR);
    m_bundle.renderer->SetRenderTarget(m_output, *m_resources);
    auto draw = Draw(shader);
    draw.constantBuffers[r::cb::SHADOW] = shadow;
    draw.textures[r::srv::POST_COLOR] = m_resources->RenderTargets().GetColorTexture(m_delta, 0);
    draw.textures[r::srv::DEPTH] = depthTexture;
    m_bundle.renderer->Submit(draw, *m_resources);
    End();

    const auto pixels = ReadPixels(m_output);
    ExpectTinted(pixels, 0, 4, {1.0f, 1.0f, 1.0f});
    for (uint32_t column = 0; column < DISTANCES.size(); ++column) {
        SCOPED_TRACE(DISTANCES[column]);
        ExpectTinted(pixels, column + 1, 4, TINTS[column]);
    }
}

/// @brief パスは、色を掛けた結果を HDR 自身へ戻す。空だけの HDR は変えない。
TEST_F(ShadowCascadeDebugShaderTest, PassWritesTheTintBackIntoHdr)
{
    auto& shared = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    auto& shadowOwner = renderer_test::AcquireEmptyOwner<r::ShadowResources>(*m_resources);
    shared.frameCB = m_frame;
    shared.postprocPSO = m_opaque;
    shared.copyColorShader = m_resources->Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    const auto scratch = m_resources->RenderTargets().Create(SIZE, SIZE, r::RenderTargetDesc{1, r::Format::RGBA16F, false});
    r::RenderSettings settings;
    settings.shadow.debugVisualizeCascades = true;

    // クリアした深度をそのまま使う。通常の向きの深度は 1 (カメラの手前の面)、Reversed-Z は 0 (空) で埋まる。
    for (const bool sky : {false, true}) {
        SCOPED_TRACE(sky);
        const auto hdr = m_resources->RenderTargets().Create(SIZE, SIZE, r::RenderTargetDesc{1, r::Format::RGBA16F, true, sky});
        Begin();
        shadowOwner.shadowCB = CreateShadowConstants();
        m_bundle.renderer->SetRenderTarget(hdr, *m_resources);
        m_bundle.renderer->Clear(SOURCE_COLOR);
        m_bundle.renderer->ClearDepth();
        r::RenderViewInputs context{{}, {*m_bundle.renderer, *m_resources, m_camera, settings, m_output, ~0u}};
        context.width = context.height = SIZE;
        context.resourceRegistry.BindTarget(r::resname::HDR, hdr);
        context.resourceRegistry.BindTarget(r::resname::CASCADE_DEBUG, scratch);
        r::RenderPassOutputs outputs;
        r::ShadowCascadeDebugPass pass;
        renderer_test::ExecutePassOutsideGraph(pass, context, outputs);
        End();

        ExpectTinted(ReadPixels(hdr), 4, 4, sky ? math::Vector3{1.0f, 1.0f, 1.0f} : TINTS[0]);
    }
}

} // namespace
} // namespace fbzz::tests
