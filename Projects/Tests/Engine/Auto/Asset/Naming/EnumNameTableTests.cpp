/// @file    EnumNameTableTests.cpp
/// @brief   名前表へ集約した enum の保存名の往復と、読み込みだけで受け付ける旧名を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Asset/Animation/Controllers/AnimatorControllerDefinition.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Input/InputBinding.hpp>
#include <Engine/Input/KeyCode.hpp>
#include <Engine/Scene/Components/Particles/ParticleTypes.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>
#include <Graphics/Renderer/View/RenderSettings.hpp>
#include <optional>
#include <string_view>

namespace fbzz::tests {
namespace {

/// @brief 全行で保存名が往復し、保存名が空でも重複でもないことを確かめる。
template <typename Table>
void ExpectSaveNamesRoundTrip(const Table& table)
{
    const auto& entries = table.Entries();
    for (std::size_t i = 0; i < entries.size(); ++i) {
        EXPECT_FALSE(entries[i].saveName.empty());
        const auto parsed = table.FromString(entries[i].saveName);
        ASSERT_TRUE(parsed.has_value()) << entries[i].saveName;
        EXPECT_EQ(*parsed, entries[i].value) << entries[i].saveName;
        EXPECT_EQ(table.ToString(entries[i].value, "<none>"), entries[i].saveName);
        for (std::size_t j = i + 1; j < entries.size(); ++j) {
            EXPECT_NE(entries[i].saveName, entries[j].saveName);
            EXPECT_NE(entries[i].value, entries[j].value);
        }
    }
}

} // namespace

/// @brief 全ての名前表で保存名が往復する。
TEST(EnumNameTableTest, EverySaveNameRoundTrips)
{
    ExpectSaveNamesRoundTrip(asset::TEXTURE_TYPE_TABLE);
    ExpectSaveNamesRoundTrip(asset::TEXTURE_COMPRESSION_TABLE);
    ExpectSaveNamesRoundTrip(asset::TEXTURE_FILTER_TABLE);
    ExpectSaveNamesRoundTrip(asset::TEXTURE_WRAP_TABLE);
    ExpectSaveNamesRoundTrip(asset::RENDER_PATH_TABLE);
    ExpectSaveNamesRoundTrip(asset::DEPTH_TEST_TABLE);
    ExpectSaveNamesRoundTrip(renderer::BLEND_MODE_TABLE);
    ExpectSaveNamesRoundTrip(scene::PARTICLE_ALPHA_SOURCE_TABLE);
    ExpectSaveNamesRoundTrip(scene::PARTICLE_FLIPBOOK_MODE_TABLE);
    ExpectSaveNamesRoundTrip(scene::CONDITION_OP_TABLE);
    ExpectSaveNamesRoundTrip(scene::ANIMATION_STATE_MODE_TABLE);
    ExpectSaveNamesRoundTrip(core::LOG_LEVEL_TABLE);
    ExpectSaveNamesRoundTrip(input::KEY_CODE_TABLE);
    ExpectSaveNamesRoundTrip(input::BINDING_SOURCE_TABLE);
    ExpectSaveNamesRoundTrip(renderer::RENDERING_PIPELINE_TABLE);
}

/// @brief ファイルへ書く綴りが従来と同じ (保存形式の互換)。
TEST(EnumNameTableTest, SaveNamesKeepTheOnDiskSpelling)
{
    EXPECT_EQ(asset::TEXTURE_TYPE_TABLE.ToString(asset::TextureType::HDR, ""), "hdr");
    EXPECT_EQ(asset::TEXTURE_COMPRESSION_TABLE.ToString(asset::TextureCompression::BC6H, ""), "BC6H");
    EXPECT_EQ(asset::TEXTURE_FILTER_TABLE.ToString(asset::TextureFilter::Anisotropic, ""), "Anisotropic");
    EXPECT_EQ(asset::TEXTURE_WRAP_TABLE.ToString(asset::TextureWrap::Mirror, ""), "Mirror");
    EXPECT_EQ(asset::RENDER_PATH_TABLE.ToString(asset::RenderPath::PostProcess, ""), "post_process");
    EXPECT_EQ(asset::DEPTH_TEST_TABLE.ToString(asset::DepthTest::GreaterEqual, ""), "GreaterEqual");
    EXPECT_EQ(renderer::BLEND_MODE_TABLE.ToString(renderer::BlendMode::ALPHA_BLEND, ""), "AlphaBlend");
    EXPECT_EQ(renderer::BLEND_MODE_TABLE.ToString(renderer::BlendMode::OPAQUE_BLEND, ""), "Opaque");
    EXPECT_EQ(scene::PARTICLE_ALPHA_SOURCE_TABLE.ToString(scene::ParticleAlphaSource::LuminanceInverted, ""), "luminance_inverted");
    EXPECT_EQ(scene::PARTICLE_FLIPBOOK_MODE_TABLE.ToString(scene::ParticleFlipbookMode::FramesPerSecond, ""), "fps");
    EXPECT_EQ(scene::CONDITION_OP_TABLE.ToString(scene::ConditionOp::NotEqual, ""), "notEqual");
    EXPECT_EQ(scene::ANIMATION_STATE_MODE_TABLE.ToString(scene::AnimationStateMode::BlendTree2D, ""), "blendTree2D");
    EXPECT_EQ(core::LOG_LEVEL_TABLE.ToString(core::LogLevel::LOG_ERROR, ""), "error");
    EXPECT_EQ(input::KEY_CODE_TABLE.ToString(input::KeyCode::KEY_5, ""), "5");
    EXPECT_EQ(input::KEY_CODE_TABLE.ToString(input::KeyCode::MouseMiddle, ""), "MouseMiddle");
    EXPECT_EQ(input::BINDING_SOURCE_TABLE.ToString(input::BindingSource::GAMEPAD_AXIS, ""), "GamepadAxis");
}

/// @brief 表示名は UI 用の綴りで、保存名とは独立している。
TEST(EnumNameTableTest, DisplayNamesStayIndependentFromSaveNames)
{
    EXPECT_EQ(asset::TEXTURE_TYPE_TABLE.ToDisplayName(asset::TextureType::Color, ""), "Color");
    EXPECT_EQ(asset::TEXTURE_COMPRESSION_TABLE.ToDisplayName(asset::TextureCompression::BC1, ""), "BC1 (RGB)");
    EXPECT_EQ(asset::TEXTURE_COMPRESSION_TABLE.ToDisplayName(asset::TextureCompression::None, ""), "None (Uncompressed)");
    EXPECT_EQ(asset::TEXTURE_COMPRESSION_TABLE.ToDisplayName(asset::TextureCompression::Auto, ""), "Auto");
    EXPECT_EQ(scene::CONDITION_OP_TABLE.ToDisplayName(scene::ConditionOp::True, ""), "is true");
    EXPECT_EQ(scene::ANIMATION_STATE_MODE_TABLE.ToDisplayName(scene::AnimationStateMode::BlendTree1D, ""), "BLEND TREE 1D");
    EXPECT_EQ(core::LOG_LEVEL_TABLE.ToDisplayName(core::LogLevel::LOG_ERROR, ""), "ERROR");
}

/// @brief 読み込みでは旧来の綴りを受け付け続ける。未知の綴りは既定値に落ちる。
TEST(EnumNameTableTest, LegacySpellingsAreStillAcceptedWhenReading)
{
    EXPECT_EQ(asset::RENDER_PATH_TABLE.FromString("PostProcess"), std::optional<asset::RenderPath>(asset::RenderPath::PostProcess));
    EXPECT_EQ(asset::RENDER_PATH_TABLE.FromString("UI"), std::optional<asset::RenderPath>(asset::RenderPath::UI));
    EXPECT_EQ(asset::RENDER_PATH_TABLE.FromString("Decal"), std::optional<asset::RenderPath>(asset::RenderPath::Decal));
    EXPECT_EQ(asset::RENDER_PATH_TABLE.FromStringOr("unknown", asset::RenderPath::Auto), asset::RenderPath::Auto);

    EXPECT_EQ(renderer::BLEND_MODE_TABLE.FromString("Alpha Blend"), std::optional<renderer::BlendMode>(renderer::BlendMode::ALPHA_BLEND));
    EXPECT_EQ(renderer::BLEND_MODE_TABLE.FromString("Alpha"), std::optional<renderer::BlendMode>(renderer::BlendMode::ALPHA_BLEND));
    EXPECT_EQ(renderer::BLEND_MODE_TABLE.FromString("Transparent"), std::optional<renderer::BlendMode>(renderer::BlendMode::ALPHA_BLEND));
    EXPECT_EQ(renderer::BLEND_MODE_TABLE.FromString("Add"), std::optional<renderer::BlendMode>(renderer::BlendMode::ADDITIVE));
    EXPECT_EQ(renderer::BLEND_MODE_TABLE.FromString("PremultipliedAlpha"), std::optional<renderer::BlendMode>(renderer::BlendMode::PREMULTIPLIED));
    EXPECT_EQ(renderer::BLEND_MODE_TABLE.FromStringOr("Typo", renderer::BlendMode::OPAQUE_BLEND), renderer::BlendMode::OPAQUE_BLEND);

    // 大文字小文字は従来どおり区別する (TextureType の保存名は小文字)。
    EXPECT_FALSE(asset::TEXTURE_TYPE_TABLE.FromString("Color").has_value());
    EXPECT_EQ(asset::TEXTURE_TYPE_TABLE.FromStringOr("Color", asset::TextureType::Color), asset::TextureType::Color);
    EXPECT_EQ(asset::TEXTURE_COMPRESSION_TABLE.FromStringOr("bc7", asset::TextureCompression::Auto), asset::TextureCompression::Auto);
    EXPECT_FALSE(input::BINDING_SOURCE_TABLE.FromString("key").has_value());
}

/// @brief RenderingPipeline は旧来の小文字・記号の綴りを読み込みだけで受け付け、書き出しは "Forward+" のまま。
TEST(EnumNameTableTest, RenderingPipelineKeepsLegacyAliases)
{
    using renderer::RenderingPipeline;
    EXPECT_EQ(renderer::RENDERING_PIPELINE_TABLE.ToString(RenderingPipeline::ForwardPlus, ""), "Forward+");
    EXPECT_EQ(renderer::RENDERING_PIPELINE_TABLE.ToString(RenderingPipeline::DeferredPlus, ""), "Deferred+");
    EXPECT_EQ(renderer::RENDERING_PIPELINE_TABLE.FromString("forward"), std::optional<RenderingPipeline>(RenderingPipeline::Forward));
    EXPECT_EQ(renderer::RENDERING_PIPELINE_TABLE.FromString("forward_plus"), std::optional<RenderingPipeline>(RenderingPipeline::ForwardPlus));
    EXPECT_EQ(renderer::RENDERING_PIPELINE_TABLE.FromString("forward+"), std::optional<RenderingPipeline>(RenderingPipeline::ForwardPlus));
    EXPECT_EQ(renderer::RENDERING_PIPELINE_TABLE.FromString("deferred_plus"), std::optional<RenderingPipeline>(RenderingPipeline::DeferredPlus));
    EXPECT_EQ(renderer::RENDERING_PIPELINE_TABLE.FromString("deferred+"), std::optional<RenderingPipeline>(RenderingPipeline::DeferredPlus));
    EXPECT_EQ(renderer::RENDERING_PIPELINE_TABLE.FromStringOr("bogus", RenderingPipeline::Deferred), RenderingPipeline::Deferred);
}

/// @brief Console の見出しに出さない値 (表にない LogLevel) は呼び出し側の既定名になる。
TEST(EnumNameTableTest, UnknownEnumValueUsesCallerFallback)
{
    const auto unknownLevel = static_cast<core::LogLevel>(99);
    EXPECT_STREQ(core::LOG_LEVEL_TABLE.ToDisplayCString(unknownLevel, "LOG"), "LOG");
    EXPECT_STREQ(input::KEY_CODE_TABLE.ToCString(static_cast<input::KeyCode>(0xFF), "Unknown"), "Unknown");
}

} // namespace fbzz::tests
