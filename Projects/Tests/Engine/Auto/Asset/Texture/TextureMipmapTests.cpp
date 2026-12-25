/// @file    TextureMipmapTests.cpp
/// @brief   PNG/JPEG の設定に応じたミップ生成とキャッシュ経路を検証する。
/// @author  Hasegawa Jin
/// @date    2026-11-18
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/Streaming/TextureStreamCache.hpp>
#include <Engine/Asset/Streaming/TextureStreamChannel.hpp>
#include <Engine/Scene/SceneManager.hpp>
#include <Core/Util/FileIO.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include "../../../Fixtures/ColorMarkedPng.hpp"
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <span>
#include <thread>
#include <utility>

namespace fbzz::tests {
namespace {

/// @note 固定の 8x4 白黒縞画像。PNG と JPEG の実デコーダーを通すため符号化済みバイトを保持する。
constexpr uint8_t PNG_BYTES[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x04, 0x08, 0x06, 0x00, 0x00, 0x00, 0xb3, 0xcd, 0x7e,
    0xf0, 0x00, 0x00, 0x00, 0x01, 0x73, 0x52, 0x47, 0x42, 0x00, 0xae, 0xce, 0x1c, 0xe9, 0x00, 0x00,
    0x00, 0x04, 0x67, 0x41, 0x4d, 0x41, 0x00, 0x00, 0xb1, 0x8f, 0x0b, 0xfc, 0x61, 0x05, 0x00, 0x00,
    0x00, 0x09, 0x70, 0x48, 0x59, 0x73, 0x00, 0x00, 0x0e, 0xc3, 0x00, 0x00, 0x0e, 0xc3, 0x01, 0xc7,
    0x6f, 0xa8, 0x64, 0x00, 0x00, 0x00, 0x1b, 0x49, 0x44, 0x41, 0x54, 0x18, 0x57, 0x63, 0x60, 0x60,
    0x60, 0xf8, 0x0f, 0x02, 0x78, 0x68, 0x0c, 0x01, 0x74, 0x1a, 0x43, 0x00, 0x9d, 0xc6, 0x10, 0x40,
    0xa1, 0x01, 0x15, 0x88, 0x4f, 0xb1, 0x29, 0xc7, 0xfc, 0x03, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
    0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
};
constexpr uint8_t JPEG_BYTES[] = {
    0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x01, 0x00, 0x60,
    0x00, 0x60, 0x00, 0x00, 0xff, 0xdb, 0x00, 0x43, 0x00, 0x03, 0x02, 0x02, 0x03, 0x02, 0x02, 0x03,
    0x03, 0x03, 0x03, 0x04, 0x03, 0x03, 0x04, 0x05, 0x08, 0x05, 0x05, 0x04, 0x04, 0x05, 0x0a, 0x07,
    0x07, 0x06, 0x08, 0x0c, 0x0a, 0x0c, 0x0c, 0x0b, 0x0a, 0x0b, 0x0b, 0x0d, 0x0e, 0x12, 0x10, 0x0d,
    0x0e, 0x11, 0x0e, 0x0b, 0x0b, 0x10, 0x16, 0x10, 0x11, 0x13, 0x14, 0x15, 0x15, 0x15, 0x0c, 0x0f,
    0x17, 0x18, 0x16, 0x14, 0x18, 0x12, 0x14, 0x15, 0x14, 0xff, 0xdb, 0x00, 0x43, 0x01, 0x03, 0x04,
    0x04, 0x05, 0x04, 0x05, 0x09, 0x05, 0x05, 0x09, 0x14, 0x0d, 0x0b, 0x0d, 0x14, 0x14, 0x14, 0x14,
    0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
    0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
    0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0xff, 0xc0,
    0x00, 0x11, 0x08, 0x00, 0x04, 0x00, 0x08, 0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11,
    0x01, 0xff, 0xc4, 0x00, 0x1f, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
    0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05,
    0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7d, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21,
    0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23,
    0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17,
    0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a,
    0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a,
    0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a,
    0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99,
    0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7,
    0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5,
    0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1,
    0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xff, 0xc4, 0x00, 0x1f, 0x01, 0x00, 0x03,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x11, 0x00,
    0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00,
    0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13,
    0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15,
    0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27,
    0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88,
    0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6,
    0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4,
    0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9,
    0xfa, 0xff, 0xda, 0x00, 0x0c, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3f, 0x00, 0x4f,
    0x84, 0x7f, 0xf3, 0x4d, 0xff, 0x00, 0xee, 0x56, 0xff, 0x00, 0xde, 0x65, 0x45, 0x14, 0x50, 0x07,
    0xff, 0xd9,
};
constexpr uint8_t ODD_PNG_BYTES[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x03, 0x08, 0x06, 0x00, 0x00, 0x00, 0x5f, 0xc3, 0x15,
    0xc5, 0x00, 0x00, 0x00, 0x01, 0x73, 0x52, 0x47, 0x42, 0x00, 0xae, 0xce, 0x1c, 0xe9, 0x00, 0x00,
    0x00, 0x04, 0x67, 0x41, 0x4d, 0x41, 0x00, 0x00, 0xb1, 0x8f, 0x0b, 0xfc, 0x61, 0x05, 0x00, 0x00,
    0x00, 0x09, 0x70, 0x48, 0x59, 0x73, 0x00, 0x00, 0x0e, 0xc3, 0x00, 0x00, 0x0e, 0xc3, 0x01, 0xc7,
    0x6f, 0xa8, 0x64, 0x00, 0x00, 0x00, 0x16, 0x49, 0x44, 0x41, 0x54, 0x18, 0x57, 0x63, 0x60, 0x60,
    0x60, 0xf8, 0x0f, 0x02, 0xd8, 0x68, 0x06, 0x6c, 0x82, 0x44, 0x49, 0x02, 0x00, 0x0e, 0xb9, 0x2f,
    0xd1, 0x88, 0xdc, 0x01, 0xda, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60,
    0x82,
};
constexpr uint8_t THIN_PNG_BYTES[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x08, 0x08, 0x06, 0x00, 0x00, 0x00, 0x38, 0x1a, 0x95,
    0x41, 0x00, 0x00, 0x00, 0x01, 0x73, 0x52, 0x47, 0x42, 0x00, 0xae, 0xce, 0x1c, 0xe9, 0x00, 0x00,
    0x00, 0x04, 0x67, 0x41, 0x4d, 0x41, 0x00, 0x00, 0xb1, 0x8f, 0x0b, 0xfc, 0x61, 0x05, 0x00, 0x00,
    0x00, 0x09, 0x70, 0x48, 0x59, 0x73, 0x00, 0x00, 0x0e, 0xc3, 0x00, 0x00, 0x0e, 0xc3, 0x01, 0xc7,
    0x6f, 0xa8, 0x64, 0x00, 0x00, 0x00, 0x10, 0x49, 0x44, 0x41, 0x54, 0x18, 0x57, 0x63, 0x60, 0x60,
    0x60, 0xf8, 0xcf, 0x40, 0x98, 0x00, 0x00, 0x93, 0x94, 0x07, 0xf9, 0x43, 0xc4, 0x92, 0x5c, 0x00,
    0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
};
constexpr uint8_t SINGLE_PNG_BYTES[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4,
    0x89, 0x00, 0x00, 0x00, 0x01, 0x73, 0x52, 0x47, 0x42, 0x00, 0xae, 0xce, 0x1c, 0xe9, 0x00, 0x00,
    0x00, 0x04, 0x67, 0x41, 0x4d, 0x41, 0x00, 0x00, 0xb1, 0x8f, 0x0b, 0xfc, 0x61, 0x05, 0x00, 0x00,
    0x00, 0x09, 0x70, 0x48, 0x59, 0x73, 0x00, 0x00, 0x0e, 0xc3, 0x00, 0x00, 0x0e, 0xc3, 0x01, 0xc7,
    0x6f, 0xa8, 0x64, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41, 0x54, 0x18, 0x57, 0x63, 0x60, 0x60,
    0x60, 0xf8, 0x0f, 0x00, 0x01, 0x04, 0x01, 0x00, 0x70, 0x20, 0x65, 0x0b, 0x00, 0x00, 0x00, 0x00,
    0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
};
class MipmapTexture final : public renderer::ITexture {
public:
    MipmapTexture(uint32_t width, uint32_t height) : m_width(width), m_height(height) {}
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }

private:
    uint32_t m_width; ///< 0 段目の幅 [px]。
    uint32_t m_height; ///< 0 段目の高さ [px]。
};

/// @note GPU へ渡された段と画素だけを記録する。ファイル生成やミップ生成は代行しない。
class MipmapRecordingRenderer final : public renderer::IRenderer {
public:
    std::vector<renderer::DecodedTextureMips::Mip> m_uploaded; ///< 最後に渡されたミップの段。0 段目から順に並ぶ。
    renderer::TexturePixelFormat m_uploadedFormat = renderer::TexturePixelFormat::RGBA8; ///< 最後に渡された 0 段目の形式。
    void Shutdown() override {}
    void BeginFrame() override {}
    void EndFrame() override {}
    void Clear(const math::Vector4&) override {}
    void Submit(const renderer::DrawCall&, renderer::ResourceManager&) override {}
    void Dispatch(const renderer::ComputeCall&, renderer::ResourceManager&) override {}
    void Resize(uint32_t, uint32_t) override {}
    uint32_t GetWidth() const override { return 1; }
    uint32_t GetHeight() const override { return 1; }
    void SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>, renderer::ResourceManager&) override {}
    void ClearDepth() override {}
    void SetViewport(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    std::unique_ptr<renderer::IShader> CreateNativeShader(const std::string&) override { return {}; }
    std::unique_ptr<renderer::IConstantBuffer> CreateNativeConstantBuffer(size_t) override { return {}; }
    std::unique_ptr<renderer::IBuffer> CreateNativeVertexBuffer(const void*, size_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IBuffer> CreateNativeIndexBuffer(const void*, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture(const std::string& path) override
    {
        renderer::DecodedTextureMips image;
        if (!renderer::DecodeTextureFileRGBA8(path, image)) {
            return {};
        }
        m_uploaded = std::move(image.mips);
        return std::make_unique<MipmapTexture>(m_uploaded[0].width, m_uploaded[0].height);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromData(const uint8_t* rgba, uint32_t width, uint32_t height) override
    {
        const renderer::TextureMipData mip{rgba, width, height};
        return CreateNativeTextureFromDataMips(&mip, 1);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromDataMips(const renderer::TextureMipData* mips, uint32_t count) override
    {
        m_uploaded.clear();
        for (uint32_t level = 0; level < count; ++level) {
            const auto& mip = mips[level];
            EXPECT_EQ(mip.format, mips[0].format) << "1 つのミップ列に形式を混ぜない";
            m_uploaded.push_back({mip.width, mip.height, {mip.pixels, mip.pixels + renderer::TextureMipBytes(mip.format, mip.width, mip.height)}});
        }
        m_uploadedFormat = count ? mips[0].format : renderer::TexturePixelFormat::RGBA8;
        return count ? std::make_unique<MipmapTexture>(mips[0].width, mips[0].height) : nullptr;
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromRenderTarget(renderer::IRenderTarget&, uint32_t, renderer::RenderTargetTextureKind) override { return {}; }
    std::unique_ptr<renderer::IPipelineState> CreateNativePipelineState(const renderer::PipelineStateDesc&) override { return {}; }
    std::unique_ptr<renderer::IRenderTarget> CreateNativeRenderTarget(uint32_t, uint32_t, const renderer::RenderTargetDesc&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture(uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
};

class TextureMipmapTest : public testkit::EngineFixture {
protected:
    testkit::TempDir m_temp{"TextureMipmap"}; ///< Assets フォルダーを置く一時フォルダー。
    MipmapRecordingRenderer m_renderer; ///< GPU へ渡された段と画素を記録するレンダラー。
    renderer::ResourceManager m_resources{m_renderer}; ///< m_renderer でテクスチャを作るリソース管理。

    void SetUp() override
    {
        testkit::EngineFixture::SetUp();
        std::error_code error;
        std::filesystem::create_directories(m_temp.File("Assets"), error);
        ASSERT_FALSE(error);
        asset::AssetManager::Init(m_resources, m_temp.File("Assets/").generic_string());
    }
    void TearDown() override
    {
        asset::AssetManager::UnloadAll();
        testkit::EngineFixture::TearDown();
    }
    std::string WriteImage(const std::string& name, std::span<const uint8_t> bytes)
    {
        const auto path = m_temp.File("Assets/" + name);
        EXPECT_TRUE(util::file_io::WriteBinary(path, bytes.data(), bytes.size()));
        return path.generic_string();
    }
    void ExpectMidtonePixel(const std::string& path)
    {
        renderer::DecodedTextureMips image;
        std::string error;
        ASSERT_TRUE(renderer::DecodeTextureFileRGBA8(path, image, &error)) << error;
        ASSERT_EQ(image.mips.size(), 1u);
        EXPECT_EQ(image.mips[0].pixels, std::vector<uint8_t>(MIDTONE_PIXEL.begin(), MIDTONE_PIXEL.end())) << path;
    }
    void SaveSettings(const std::string& path, bool mipmaps, bool srgb = true,
                      asset::TextureCompression compression = asset::TextureCompression::Auto, uint32_t maxSize = 4096)
    {
        asset::TextureAsset texture;
        texture.sourcePath = path;
        texture.settings = asset::DefaultSettingsForType(asset::TextureType::Color);
        texture.settings.mipmaps = mipmaps;
        texture.settings.srgb = srgb;
        texture.settings.compression = compression;
        texture.settings.maxSize = maxSize;
        ASSERT_TRUE(asset::TexDescSerializer{}.Save(texture, path + ".meta"));
        asset::InvalidateTextureImportSettings(path);
    }
    /// @brief ミップと sRGB は Color の既定のまま、最大辺だけを変えて保存する。
    void SaveMaxSize(const std::string& path, uint32_t maxSize)
    {
        SaveSettings(path, true, true, asset::TextureCompression::Auto, maxSize);
    }
    void DecodeAndUpload(const std::string& path, asset::AssetQuality quality = 0)
    {
        DecodeAndUpload(*asset::CreateTextureStreamChannel(m_resources), path, quality);
    }
    /// @note 裏で進む圧縮は経路が持つ。完了を待つテストは同じ経路を使い続ける。
    void DecodeAndUpload(asset::IAssetStreamChannel& channel, const std::string& path, asset::AssetQuality quality = 0)
    {
        asset::AssetJobInput input;
        input.quality = quality;
        std::string error;
        ASSERT_TRUE(channel.Snapshot(path, input, error)) << error;
        auto result = channel.Decode(input);
        ASSERT_NE(result.decoded, nullptr) << result.message;
        uint64_t token = 0;
        auto candidate = channel.BeginUpload(*result.decoded, token, error);
        ASSERT_NE(candidate, nullptr) << error;
        channel.Discard(*candidate, true);
    }
    uint64_t SourceStamp(const std::string& path, const renderer::TextureMipSettings& settings)
    {
        const auto source = std::filesystem::path(path);
        return asset::texturecache::MakeSourceStamp(std::filesystem::file_size(source),
            std::filesystem::last_write_time(source).time_since_epoch().count(), settings);
    }

    renderer::ResourceHandle<renderer::TextureTag> RenderFrames(const std::string& path, float pixels,
                                                                const float* secondView = nullptr,
                                                                unsigned frames = 40)
    {
        auto& resolver = asset::StreamedTextureResolver::Engine();
        auto& streamer = asset::AssetStreamer::Engine();
        renderer::ResourceHandle<renderer::TextureTag> result;
        for (unsigned i = 0; i < frames; ++i) {
            result = resolver.ResolveGpu(m_resources, path, pixels);
            if (secondView) {
                (void)resolver.ResolveGpu(m_resources, path, *secondView);
            }
            resolver.EndFrame();
            streamer.Pump();
        }
        return result;
    }
};

/// @brief sRGB の判定は .meta の設定に従い、設定が無ければファイル名からの推定に従う。
TEST_F(TextureMipmapTest, SrgbFollowsImportSettingsThenFileName)
{
    const uint8_t bytes[] = {0};
    const auto color = WriteImage("Stone.png", bytes);
    const auto data = WriteImage("Stone_roughness.png", bytes);
    EXPECT_FALSE(asset::IsTextureSrgb("")) << "指定が無ければ白で代用され、変換は要らない";
    EXPECT_TRUE(asset::IsTextureSrgb(color));
    EXPECT_FALSE(asset::IsTextureSrgb(data)) << "データ用の接尾辞は線形と推定する";
    SaveSettings(color, true, false);
    EXPECT_FALSE(asset::IsTextureSrgb(color)) << "保存した設定がすぐに効く";
    EXPECT_FALSE(asset::IsTextureSrgb(asset::MakeSpriteReference(color, "front"))) << "Sprite 参照でも同じ画像の設定を読む";
    SaveSettings(color, true, true);
    EXPECT_TRUE(asset::IsTextureSrgb(color));
}

/// @brief 外の道具が .meta を書き換えたときも、知らせが無くても少し後には新しい設定に従う。
TEST_F(TextureMipmapTest, SrgbFollowsSettingsWrittenByAnotherProgram)
{
    const uint8_t bytes[] = {0};
    const auto image = WriteImage("External.png", bytes);
    const std::string meta = image + ".meta";
    std::string linear;
    SaveSettings(image, true, false);
    ASSERT_TRUE(util::file_io::ReadText(meta, linear));
    SaveSettings(image, true, true);
    ASSERT_TRUE(asset::IsTextureSrgb(image));

    // エンジンの保存を通さずに、中身と更新時刻だけを変える。
    std::error_code error;
    const auto savedAt = std::filesystem::last_write_time(meta, error);
    ASSERT_FALSE(error);
    ASSERT_TRUE(util::file_io::WriteText(meta, linear));
    std::filesystem::last_write_time(meta, savedAt + std::chrono::seconds(2), error);
    ASSERT_FALSE(error);
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (asset::IsTextureSrgb(image) && std::chrono::steady_clock::now() < limit) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_FALSE(asset::IsTextureSrgb(image));
}

/// @brief 通常の描画要求で距離に相当する投影サイズを切り替え、転送するミップと常駐バイトが減ることを確認する。
TEST_F(TextureMipmapTest, StreamsFewerMipsForSmallProjectedSizeAndRestoresNearbyQuality)
{
    const auto path = WriteImage("distance.png", PNG_BYTES);
    const auto nearby = RenderFrames(path, 8.0f);
    ASSERT_NE(m_resources.Get(nearby), nullptr);
    ASSERT_EQ(m_resources.Get(nearby)->GetWidth(), 8u);
    const auto fullBytes = asset::AssetStreamer::Engine().GetStats().residentBytes;
    ASSERT_EQ(fullBytes, 172u);

    const auto distant = RenderFrames(path, 1.0f);
    EXPECT_EQ(distant, nearby);
    EXPECT_EQ(m_resources.Get(distant)->GetWidth(), 2u);
    EXPECT_EQ(asset::AssetStreamer::Engine().GetStats().residentBytes, 12u);
    ASSERT_EQ(m_renderer.m_uploaded.size(), 2u);
    EXPECT_EQ(m_renderer.m_uploaded.back().width, 1u);

    const auto restored = RenderFrames(path, 8.0f);
    EXPECT_EQ(restored, nearby);
    EXPECT_EQ(m_resources.Get(restored)->GetWidth(), 8u);
    EXPECT_EQ(asset::AssetStreamer::Engine().GetStats().residentBytes, fullBytes);
}

/// @brief マテリアルとシーンの保持中も、画面上の大きさに応じてテクスチャの常駐段を落とせる。
TEST_F(TextureMipmapTest, LetsVisibleDemandChooseQualityWhileSceneAndMaterialRetainTexture)
{
    const auto path = WriteImage("retained.png", PNG_BYTES);
    const auto materialPath = m_temp.File("Assets/retained.mat").generic_string();
    asset::MaterialAssetAuthoring material;
    material.textures["albedo"] = "Assets/retained.png";
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(materialPath, material));

    const auto scenePath = m_temp.File("Assets/retained.scene").generic_string();
    ASSERT_TRUE(util::file_io::WriteText(scenePath, "texture = \"Assets/retained.png\"\n"));
    scene::SceneManager scenes;
    scenes.RegisterFromFile("Retained", scenePath, m_resources);
    ASSERT_TRUE(scenes.PrefetchScene("Retained"));
    auto& streamer = asset::AssetStreamer::Engine();
    const auto materialLease = streamer.Request<asset::MaterialAsset>(materialPath);
    ASSERT_TRUE(materialLease.IsHeld());
    for (unsigned i = 0; i < 4; ++i) streamer.Pump();
    ASSERT_NE(streamer.TryGet(materialLease.Handle()), nullptr);

    const auto distant = RenderFrames(path, 1.0f);

    ASSERT_NE(m_resources.Get(distant), nullptr);
    EXPECT_EQ(m_resources.Get(distant)->GetWidth(), 2u);
    EXPECT_EQ(streamer.GetStats().residentBytes, 12u);
}

/// @brief 同一画像はフレーム中の最も細かい表示に合わせ、サイズ不明の利用は原寸を要求する。
TEST_F(TextureMipmapTest, SharesFineQualityWithLargerAndUnmeasuredViews)
{
    const auto path = WriteImage("shared.png", PNG_BYTES);
    const auto distant = RenderFrames(path, 1.0f);
    ASSERT_NE(m_resources.Get(distant), nullptr);
    ASSERT_EQ(m_resources.Get(distant)->GetWidth(), 2u);

    const float nearPixels = 8.0f;
    EXPECT_EQ(RenderFrames(path, 1.0f, &nearPixels), distant);
    EXPECT_EQ(m_resources.Get(distant)->GetWidth(), 8u);
    EXPECT_EQ(RenderFrames(path, 1.0f), distant);
    EXPECT_EQ(m_resources.Get(distant)->GetWidth(), 2u);

    const float unknown = 0.0f;
    EXPECT_EQ(RenderFrames(path, 1.0f, &unknown), distant);
    EXPECT_EQ(m_resources.Get(distant)->GetWidth(), 8u);
}

/// @brief Mipmaps OFF の PNG は画面上で小さくても自動選択の対象にしない。
TEST_F(TextureMipmapTest, KeepsMipDisabledImageAtSourceResolution)
{
    const auto path = WriteImage("nomip.png", PNG_BYTES);
    SaveSettings(path, false);

    const auto texture = RenderFrames(path, 1.0f);

    ASSERT_NE(m_resources.Get(texture), nullptr);
    EXPECT_EQ(m_resources.Get(texture)->GetWidth(), 8u);
    ASSERT_EQ(m_renderer.m_uploaded.size(), 1u);
}

/// @brief Mipmaps ON の PNG/JPG/JPEG は同期ロードで 8x4 から 1x1 まで GPU へ渡る。
TEST_F(TextureMipmapTest, UploadsFullMipChainForEnabledPngAndJpeg)
{
    const std::array paths{WriteImage("color.png", PNG_BYTES), WriteImage("color.jpg", JPEG_BYTES), WriteImage("color.jpeg", JPEG_BYTES)};
    for (const auto& path : paths) {
        SCOPED_TRACE(path);
        SaveSettings(path, true);

        ASSERT_TRUE(m_resources.Textures().Load(path).IsValid());

        ASSERT_EQ(m_renderer.m_uploaded.size(), 4u);
        EXPECT_EQ(m_renderer.m_uploaded[0].width, 8u);
        EXPECT_EQ(m_renderer.m_uploaded[0].height, 4u);
        EXPECT_EQ(m_renderer.m_uploaded[1].width, 4u);
        EXPECT_EQ(m_renderer.m_uploaded[1].height, 2u);
        EXPECT_EQ(m_renderer.m_uploaded[2].width, 2u);
        EXPECT_EQ(m_renderer.m_uploaded[2].height, 1u);
        EXPECT_EQ(m_renderer.m_uploaded[3].width, 1u);
        EXPECT_EQ(m_renderer.m_uploaded[3].height, 1u);
    }
}

/// @brief OFF は元画像だけを転送し、再インポートで ON/OFF を切り替えてもハンドルを保つ。
TEST_F(TextureMipmapTest, ReloadsMipToggleWithoutChangingHandle)
{
    const auto path = WriteImage("toggle.png", PNG_BYTES);
    SaveSettings(path, false);
    const auto handle = m_resources.Textures().Load(path);
    ASSERT_TRUE(handle.IsValid());
    ASSERT_EQ(m_renderer.m_uploaded.size(), 1u);

    SaveSettings(path, true);
    EXPECT_EQ(m_resources.Textures().Reload(path), handle);
    EXPECT_EQ(m_renderer.m_uploaded.size(), 4u);

    SaveSettings(path, false);
    EXPECT_EQ(m_resources.Textures().Reload(path), handle);
    EXPECT_EQ(m_renderer.m_uploaded.size(), 1u);
}

/// @brief 通常画像の既定は ON、UI 名の画像の既定は OFF として同期転送する。
TEST_F(TextureMipmapTest, UsesTextureTypeDefaultsWhenMetadataIsMissing)
{
    const auto color = WriteImage("default.png", PNG_BYTES);
    const auto ui = WriteImage("default_ui.png", PNG_BYTES);
    ASSERT_TRUE(m_resources.Textures().Load(color).IsValid());
    EXPECT_EQ(m_renderer.m_uploaded.size(), 4u);
    ASSERT_TRUE(m_resources.Textures().Load(ui).IsValid());
    EXPECT_EQ(m_renderer.m_uploaded.size(), 1u);
}

/// @brief 奇数寸法・高さまたは幅 1 の画像も各軸を 1 未満にせず 1x1 まで生成する。
TEST_F(TextureMipmapTest, HandlesOddThinAndSinglePixelImages)
{
    const auto odd = WriteImage("odd.png", ODD_PNG_BYTES);
    ASSERT_TRUE(m_resources.Textures().Load(odd).IsValid());
    ASSERT_EQ(m_renderer.m_uploaded.size(), 3u);
    EXPECT_EQ(m_renderer.m_uploaded[1].width, 3u);
    EXPECT_EQ(m_renderer.m_uploaded[1].height, 1u);
    EXPECT_EQ(m_renderer.m_uploaded.back().width, 1u);
    const auto thin = WriteImage("thin.png", THIN_PNG_BYTES);
    ASSERT_TRUE(m_resources.Textures().Load(thin).IsValid());
    ASSERT_EQ(m_renderer.m_uploaded.size(), 4u);
    EXPECT_EQ(m_renderer.m_uploaded.back().width, 1u);
    EXPECT_EQ(m_renderer.m_uploaded.back().height, 1u);
    const auto single = WriteImage("single.png", SINGLE_PNG_BYTES);
    ASSERT_TRUE(m_resources.Textures().Load(single).IsValid());
    EXPECT_EQ(m_renderer.m_uploaded.size(), 1u);
}

/// @brief PNG に sRGB やガンマの印が付いていても、保存された画素の値を変えずに読む。
TEST_F(TextureMipmapTest, KeepsPngPixelsWhenTheFileCarriesColorSpaceMarks)
{
    const std::pair<const char*, PngColorMark> cases[]{
        {"plain.png", PngColorMark::None}, {"srgb.png", PngColorMark::Srgb}, {"gamma.png", PngColorMark::Gamma}};

    for (const auto& [name, mark] : cases) {
        SCOPED_TRACE(name);
        ExpectMidtonePixel(WriteImage(name, MakeMidtonePng(mark)));
    }
}

/// @brief DDS と TGA も、sRGB の形式やガンマの記録に関係なく、保存された画素の値を変えずに読む。
TEST_F(TextureMipmapTest, KeepsDdsAndTgaPixelsWhenTheFileCarriesColorSpaceMarks)
{
    // DX10 拡張ヘッダーを持つ 1x1 の DDS。形式は R8G8B8A8_UNORM_SRGB (29)、次元は 2D (3)、配列は 1 枚。
    const std::array<uint32_t, 37> ddsHeader{0x20534444, 124, 0x1007, 1, 1, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        32, 4, 0x30315844, 0, 0, 0, 0, 0, 0x1000, 0, 0, 0, 0, 29, 3, 0, 1, 0};
    std::vector<uint8_t> dds(sizeof(ddsHeader));
    std::memcpy(dds.data(), ddsHeader.data(), dds.size());
    dds.insert(dds.end(), MIDTONE_PIXEL.begin(), MIDTONE_PIXEL.end());
    ExpectMidtonePixel(WriteImage("srgb.dds", dds));

    // 非圧縮 32 ビットの 1x1 の TGA。画素は BGRA の順。末尾の拡張領域にガンマ 22/10 を記録する。
    constexpr size_t EXTENSION_SIZE = 495;
    constexpr size_t GAMMA_OFFSET = 478;
    std::vector<uint8_t> tga{0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 32, 0x28,
        MIDTONE_PIXEL[2], MIDTONE_PIXEL[1], MIDTONE_PIXEL[0], MIDTONE_PIXEL[3]};
    const size_t extension = tga.size();
    tga.resize(extension + EXTENSION_SIZE);
    tga[extension] = EXTENSION_SIZE & 0xff;
    tga[extension + 1] = EXTENSION_SIZE >> 8;
    tga[extension + GAMMA_OFFSET] = 22;
    tga[extension + GAMMA_OFFSET + 2] = 10;
    tga[extension + EXTENSION_SIZE - 1] = 3; // アルファは通常の不透明度。
    const std::array<uint8_t, 8> footer{static_cast<uint8_t>(extension), 0, 0, 0, 0, 0, 0, 0};
    tga.insert(tga.end(), footer.begin(), footer.end());
    constexpr char SIGNATURE[] = "TRUEVISION-XFILE.";
    tga.insert(tga.end(), std::begin(SIGNATURE), std::end(SIGNATURE));
    ExpectMidtonePixel(WriteImage("gamma.tga", tga));
}

/// @brief sRGB はリニア空間で縮小し、元画像の画素を変えずデータ画像の線形平均と区別する。
TEST_F(TextureMipmapTest, FiltersSrgbInLinearSpaceAndPreservesBasePixels)
{
    const auto path = WriteImage("gamma.png", PNG_BYTES);
    renderer::DecodedTextureMips original;
    ASSERT_TRUE(renderer::DecodeTextureFileRGBA8(path, original));
    SaveSettings(path, true, true);
    ASSERT_TRUE(m_resources.Textures().Load(path).IsValid());
    ASSERT_EQ(m_renderer.m_uploaded.size(), 4u);
    EXPECT_EQ(m_renderer.m_uploaded[0].pixels, original.mips[0].pixels);
    EXPECT_GE(m_renderer.m_uploaded[1].pixels[0], 187u);
    EXPECT_LE(m_renderer.m_uploaded[1].pixels[0], 189u);

    SaveSettings(path, true, false);
    ASSERT_TRUE(m_resources.Textures().Reload(path).IsValid());
    ASSERT_EQ(m_renderer.m_uploaded.size(), 4u);
    EXPECT_GE(m_renderer.m_uploaded[1].pixels[0], 127u);
    EXPECT_LE(m_renderer.m_uploaded[1].pixels[0], 128u);
}

/// @brief ストリーミングは原画像・開発キャッシュの両方で設定を反映し品質段 1 では 4x2 以降を転送する。
TEST_F(TextureMipmapTest, AppliesSettingsAfterReadingSourceAndDevelopmentCache)
{
    const auto path = WriteImage("stream.png", PNG_BYTES);
    SaveSettings(path, true);
    DecodeAndUpload(path);
    EXPECT_EQ(m_renderer.m_uploaded.size(), 4u);
    const auto cachePath = asset::AssetManager::StreamCacheDir() + "/" + asset::texturecache::CacheFileName(path);
    ASSERT_TRUE(std::filesystem::exists(cachePath));

    SaveSettings(path, false);
    DecodeAndUpload(path);
    EXPECT_EQ(m_renderer.m_uploaded.size(), 1u);

    SaveSettings(path, true);
    DecodeAndUpload(path, 1);
    ASSERT_EQ(m_renderer.m_uploaded.size(), 3u);
    EXPECT_EQ(m_renderer.m_uploaded[0].width, 4u);
    EXPECT_EQ(m_renderer.m_uploaded[0].height, 2u);
}

/// @brief 部分常駐は全段と同じ画素を使い、sRGB を変更すると旧キャッシュを再利用しない。
TEST_F(TextureMipmapTest, KeepsQualityPixelsConsistentAndInvalidatesChangedColorSpace)
{
    const auto path = WriteImage("quality.png", PNG_BYTES);
    SaveSettings(path, true, true);
    DecodeAndUpload(path);
    ASSERT_EQ(m_renderer.m_uploaded.size(), 4u);
    const auto full = m_renderer.m_uploaded;

    DecodeAndUpload(path, 1);
    ASSERT_EQ(m_renderer.m_uploaded.size(), 3u);
    for (size_t level = 0; level < m_renderer.m_uploaded.size(); ++level)
        EXPECT_EQ(m_renderer.m_uploaded[level].pixels, full[level + 1].pixels);

    SaveSettings(path, true, false);
    DecodeAndUpload(path);
    ASSERT_EQ(m_renderer.m_uploaded.size(), 4u);
    EXPECT_GE(m_renderer.m_uploaded[1].pixels[0], 127u);
    EXPECT_LE(m_renderer.m_uploaded[1].pixels[0], 128u);
}

/// @brief 配布時に meta が未コピーでもコピー元の OFF 設定を使い、設定の異なるキャッシュを拒否する。
TEST_F(TextureMipmapTest, BakesWithSourceSettingsBeforeMetadataIsCopied)
{
    const auto source = WriteImage("authoring.png", PNG_BYTES);
    SaveSettings(source, false);
    const auto destination = WriteImage("distribution.png", PNG_BYTES);
    std::string error;

    ASSERT_TRUE(asset::texturecache::BakeDistributionTexture(destination, error, source)) << error;

    renderer::DecodedTextureMips cached;
    ASSERT_TRUE(asset::texturecache::ReadQuality(destination + ".fztc", SourceStamp(destination, {false, true}), 0, cached));
    EXPECT_EQ(cached.mips.size(), 1u);
    EXPECT_FALSE(asset::texturecache::ReadQuality(destination + ".fztc", SourceStamp(destination, {true, true}), 0, cached));
    EXPECT_FALSE(asset::texturecache::ReadQuality(destination + ".fztc", SourceStamp(destination, {false, false}), 0, cached));
}

/// @brief 配布キャッシュも ON/OFF を切り替えられ、同期完了では設定に従うミップ列を公開する。
TEST_F(TextureMipmapTest, AppliesSettingsToDistributionCacheAndImmediateLoad)
{
    const auto path = WriteImage("packaged.jpg", JPEG_BYTES);
    std::string error;
    ASSERT_TRUE(asset::texturecache::BakeDistributionTexture(path, error)) << error;
    SaveSettings(path, true);
    DecodeAndUpload(path);
    EXPECT_EQ(m_renderer.m_uploaded.size(), 4u);
    SaveSettings(path, false);
    DecodeAndUpload(path);
    EXPECT_EQ(m_renderer.m_uploaded.size(), 1u);

    SaveSettings(path, true);
    auto channel = asset::CreateTextureStreamChannel(m_resources);
    const auto key = channel->MakeKey(path);
    const auto handle = channel->Reserve(key);
    ASSERT_TRUE(channel->LoadImmediately(handle, key));
    EXPECT_EQ(m_renderer.m_uploaded.size(), 4u);
}

/// @brief BC7 を指定した画像は、最初は RGBA8 で待たせず表示し、圧縮が済んだ次の読み込みから BC7 で転送する。
TEST_F(TextureMipmapTest, ShowsRgba8FirstAndSwitchesToBc7AfterBackgroundCompression)
{
    const auto path = WriteImage("compressed.png", PNG_BYTES);
    SaveSettings(path, true, true, asset::TextureCompression::BC7);
    const auto cachePath = asset::AssetManager::StreamCacheDir() + "/" + asset::texturecache::CacheFileName(path);
    const auto channel = asset::CreateTextureStreamChannel(m_resources);

    DecodeAndUpload(*channel, path);
    ASSERT_EQ(m_renderer.m_uploaded.size(), 4u);
    EXPECT_EQ(m_renderer.m_uploadedFormat, renderer::TexturePixelFormat::RGBA8);

    // 8x4 の圧縮は一瞬で終わる。キャッシュは完成してから置き換わるので、現れた時点で読める。
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!std::filesystem::exists(cachePath) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(std::filesystem::exists(cachePath));

    DecodeAndUpload(*channel, path);
    ASSERT_EQ(m_renderer.m_uploaded.size(), 4u);
    EXPECT_EQ(m_renderer.m_uploadedFormat, renderer::TexturePixelFormat::BC7);
    EXPECT_EQ(m_renderer.m_uploaded[0].width, 8u);
    EXPECT_EQ(m_renderer.m_uploaded[0].pixels.size(), 32u) << "8x4 は 16 バイトのブロック 2 個";
    EXPECT_EQ(m_renderer.m_uploaded[3].pixels.size(), 16u) << "1x1 の段も 1 ブロックを使う";
}

/// @brief BC7 以外の指定は、これまでどおり RGBA8 のままキャッシュして転送する。
TEST_F(TextureMipmapTest, KeepsRgba8UnlessBc7IsRequested)
{
    const auto path = WriteImage("uncompressed.png", PNG_BYTES);
    for (const auto compression : {asset::TextureCompression::Auto, asset::TextureCompression::BC1, asset::TextureCompression::None}) {
        SaveSettings(path, true, true, compression);
        DecodeAndUpload(path);
        EXPECT_EQ(m_renderer.m_uploadedFormat, renderer::TexturePixelFormat::RGBA8);
        DecodeAndUpload(path);
        EXPECT_EQ(m_renderer.m_uploadedFormat, renderer::TexturePixelFormat::RGBA8);
    }
}

/// @brief 配布キャッシュは BC7 で生成し、同期完了でも圧縮したまま転送する。
TEST_F(TextureMipmapTest, BakesBc7ForDistributionAndUploadsItImmediately)
{
    const auto path = WriteImage("packaged_bc7.png", PNG_BYTES);
    SaveSettings(path, true, true, asset::TextureCompression::BC7);
    std::string error;
    ASSERT_TRUE(asset::texturecache::BakeDistributionTexture(path, error)) << error;

    auto channel = asset::CreateTextureStreamChannel(m_resources);
    const auto key = channel->MakeKey(path);
    ASSERT_TRUE(channel->LoadImmediately(channel->Reserve(key), key));

    EXPECT_EQ(m_renderer.m_uploadedFormat, renderer::TexturePixelFormat::BC7);
    EXPECT_EQ(m_renderer.m_uploaded.size(), 4u);
}

/// @brief ワーカー実行前に meta が変わっても Snapshot 時点の Mipmaps 設定で転送する。
TEST_F(TextureMipmapTest, KeepsSnapshottedMipSettingDuringDecode)
{
    const auto path = WriteImage("snapshot.png", PNG_BYTES);
    SaveSettings(path, true);
    auto channel = asset::CreateTextureStreamChannel(m_resources);
    asset::AssetJobInput input;
    std::string error;
    ASSERT_TRUE(channel->Snapshot(path, input, error));
    SaveSettings(path, false);

    auto result = channel->Decode(input);
    ASSERT_NE(result.decoded, nullptr) << result.message;
    uint64_t token = 0;
    auto candidate = channel->BeginUpload(*result.decoded, token, error);
    ASSERT_NE(candidate, nullptr) << error;
    EXPECT_EQ(m_renderer.m_uploaded.size(), 4u);
    channel->Discard(*candidate, true);
}

/// @brief 長い辺を最大辺に収めて縦横の比を保ち、縮めたときだけ、圧縮できる 4 の倍数へ切り捨てる。
TEST_F(TextureMipmapTest, FitsTheLongestSideIntoMaxSize)
{
    using renderer::FitTextureExtent;
    using renderer::TextureExtent;

    EXPECT_EQ(FitTextureExtent({8192, 4096}, 4096), (TextureExtent{4096, 2048}));
    EXPECT_EQ(FitTextureExtent({3000, 6000}, 4096), (TextureExtent{2048, 4096}));
    EXPECT_EQ(FitTextureExtent({6000, 4000}, 4096), (TextureExtent{4096, 2728})) << "2730 を 4 の倍数へ切り捨てる";
    EXPECT_EQ(FitTextureExtent({8192, 2}, 1024), (TextureExtent{1024, 1})) << "短い辺も 1 px は残す";
    EXPECT_EQ(FitTextureExtent({7, 3}, 7), (TextureExtent{7, 3})) << "収まる画像には触れない";
    EXPECT_EQ(FitTextureExtent({9001, 9001}, 0), (TextureExtent{9001, 9001})) << "0 は上限なし";
}

/// @brief 最大辺を超える画像は、同期ロードで縮めてからミップを作り、元画像の大きさも引ける。
TEST_F(TextureMipmapTest, ShrinksImagesAboveMaxSizeAndKeepsTheSourceSize)
{
    const auto path = WriteImage("large.png", PNG_BYTES);
    SaveMaxSize(path, 4);

    const auto handle = m_resources.Textures().Load(path);

    ASSERT_EQ(m_renderer.m_uploaded.size(), 3u);
    EXPECT_EQ(m_renderer.m_uploaded[0].width, 4u);
    EXPECT_EQ(m_renderer.m_uploaded[0].height, 2u);
    EXPECT_EQ(m_renderer.m_uploaded[2].width, 1u);
    const auto* texture = m_resources.Get(handle);
    ASSERT_NE(texture, nullptr);
    EXPECT_EQ(texture->GetWidth(), 4u);
    EXPECT_EQ(texture->GetSourceWidth(), 8u);
    EXPECT_EQ(texture->GetSourceHeight(), 4u);
}

/// @brief ミップを作らない画像も縮め、sRGB の画像はリニア空間で、データ画像は値のまま平均する。
TEST_F(TextureMipmapTest, ShrinksInTheColorSpaceOfTheImageWithoutMipmaps)
{
    const auto path = WriteImage("striped.png", PNG_BYTES);
    SaveSettings(path, false, true, asset::TextureCompression::Auto, 4);
    ASSERT_TRUE(m_resources.Textures().Load(path).IsValid());
    ASSERT_EQ(m_renderer.m_uploaded.size(), 1u);
    EXPECT_NEAR(m_renderer.m_uploaded[0].pixels[0], 188, 1);

    SaveSettings(path, false, false, asset::TextureCompression::Auto, 4);
    ASSERT_TRUE(m_resources.Textures().Reload(path).IsValid());
    ASSERT_EQ(m_renderer.m_uploaded.size(), 1u);
    EXPECT_NEAR(m_renderer.m_uploaded[0].pixels[0], 127, 1);
}

/// @brief ミップを自動生成しない TGA も、半分でない倍率で最大辺に収める。ファイルが持つミップ列には触れない。
TEST_F(TextureMipmapTest, ShrinksTgaToOneLevelAndLeavesStoredMipChains)
{
    // 圧縮していない 32 ビットの 16x16 の TGA。全ての画素が同じ値。
    std::vector<uint8_t> tga{0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 16, 0, 32, 0x28};
    tga.resize(tga.size() + 16 * 16 * 4, 90);
    const auto path = WriteImage("flat.tga", tga);
    renderer::TextureMipSettings settings;
    settings.maxSize = 6;
    renderer::DecodedTextureMips image;
    ASSERT_TRUE(renderer::DecodeTextureFileRGBA8(path, image));

    ASSERT_TRUE(renderer::PrepareTextureMipmaps(path, image, settings));

    ASSERT_EQ(image.mips.size(), 1u);
    EXPECT_EQ(image.mips[0].width, 4u);
    EXPECT_EQ(image.mips[0].height, 4u);
    EXPECT_EQ(image.sourceWidth, 16u);
    ASSERT_EQ(image.mips[0].pixels.size(), 64u);
    for (const uint8_t value : image.mips[0].pixels) {
        EXPECT_NEAR(value, 90, 1) << "単色は縮めても変わらない";
    }

    settings.maxSize = 1;
    image.mips.push_back(renderer::DownsampleRGBA8Box2x(image.mips[0]));
    ASSERT_TRUE(renderer::PrepareTextureMipmaps(path, image, settings));
    ASSERT_EQ(image.mips.size(), 2u);
    EXPECT_EQ(image.mips[0].width, 4u);
}

/// @brief 大きさを焼き込んだ DDS には最大辺を渡さず、ほかの画像には設定どおり渡す。
TEST_F(TextureMipmapTest, AppliesMaxSizeToEveryImageExceptDds)
{
    asset::TextureImportSettings settings;
    settings.maxSize = 512;

    EXPECT_EQ(asset::ToTextureMipSettings(settings, "Assets/a.png").maxSize, 512u);
    EXPECT_EQ(asset::ToTextureMipSettings(settings, "Assets/a.tga").maxSize, 512u);
    EXPECT_EQ(asset::ToTextureMipSettings(settings, "Assets/Lightmap.DDS").maxSize, 0u);
}

/// @brief 最大辺を変えて大きさが変わる画像は、作り済みのキャッシュを使わずに読み直す。
TEST_F(TextureMipmapTest, RebuildsTheStreamCacheWhenMaxSizeChangesTheImage)
{
    const auto path = WriteImage("limited.png", PNG_BYTES);
    DecodeAndUpload(path);
    ASSERT_EQ(m_renderer.m_uploaded[0].width, 8u);

    SaveMaxSize(path, 4);
    DecodeAndUpload(path);
    ASSERT_EQ(m_renderer.m_uploaded.size(), 3u);
    EXPECT_EQ(m_renderer.m_uploaded[0].width, 4u);
    DecodeAndUpload(path, 1);
    ASSERT_EQ(m_renderer.m_uploaded.size(), 2u);
    EXPECT_EQ(m_renderer.m_uploaded[0].width, 2u) << "品質段は縮めた画像から数える";

    SaveMaxSize(path, 8);
    DecodeAndUpload(path);
    ASSERT_EQ(m_renderer.m_uploaded.size(), 4u);
    EXPECT_EQ(m_renderer.m_uploaded[0].width, 8u);
}

/// @brief 最大辺を変えても大きさが変わらない画像のキャッシュは残し、上限を超えたまま作られたキャッシュだけを拒む。
TEST_F(TextureMipmapTest, KeepsCachesThatAlreadyFitMaxSize)
{
    const auto path = WriteImage("kept.png", PNG_BYTES);
    DecodeAndUpload(path);
    const auto cachePath = asset::AssetManager::StreamCacheDir() + "/" + asset::texturecache::CacheFileName(path);
    const auto stamp = SourceStamp(path, {});

    renderer::DecodedTextureMips cached;
    EXPECT_TRUE(asset::texturecache::ReadQuality(cachePath, stamp, 0, cached, nullptr, 4096));
    EXPECT_TRUE(asset::texturecache::ReadQuality(cachePath, stamp, 0, cached, nullptr, 8));
    EXPECT_FALSE(asset::texturecache::ReadQuality(cachePath, stamp, 0, cached, nullptr, 4));
}

/// @brief 画面上の大きさから選ぶ品質段は、最大辺で縮めた後の大きさを基準にする。
TEST_F(TextureMipmapTest, ChoosesStreamedQualityFromTheLimitedSize)
{
    const auto path = WriteImage("limited_distance.png", PNG_BYTES);
    SaveMaxSize(path, 4);

    const auto texture = RenderFrames(path, 1.0f);

    ASSERT_NE(m_resources.Get(texture), nullptr);
    EXPECT_EQ(m_resources.Get(texture)->GetWidth(), 2u) << "元画像の 8 px から選ぶと、縮めた分をもう一度落として 1 px になる";
}

/// @brief 縮めて載せた画像でも、Sprite の換算に使う大きさは元画像のまま。同期ロードした実体を借りても変わらない。
TEST_F(TextureMipmapTest, ReportsTheSourceSizeOfShrunkTexturesToSprites)
{
    const auto path = WriteImage("sheet.png", PNG_BYTES);
    SaveMaxSize(path, 4);
    const auto loaded = m_resources.Textures().Load(path);
    ASSERT_NE(m_resources.Get(loaded), nullptr);
    ASSERT_EQ(m_resources.Get(loaded)->GetWidth(), 4u);
    ASSERT_EQ(RenderFrames(path, 0.0f), loaded);

    uint32_t width = 0;
    uint32_t height = 0;
    const auto resolved = asset::StreamedTextureResolver::Engine().ResolveGpuWithSourceSize(m_resources, path, width, height);

    EXPECT_EQ(resolved, loaded);
    EXPECT_EQ(width, 8u);
    EXPECT_EQ(height, 4u);
}

/// @brief 設定を保存した後の読み直しは、載っている版だけをハンドルを変えずに作り直す。
TEST_F(TextureMipmapTest, ReloadsOnlyTheLoadedVariantAfterSettingsAreSaved)
{
    const auto path = WriteImage("applied.png", PNG_BYTES);
    const auto flipped = m_resources.Textures().Load(path, true);
    ASSERT_NE(m_resources.Get(flipped), nullptr);
    ASSERT_EQ(m_resources.Get(flipped)->GetWidth(), 8u);
    SaveMaxSize(path, 4);

    m_resources.Textures().ReloadLoaded(path);

    ASSERT_NE(m_resources.Get(flipped), nullptr);
    EXPECT_EQ(m_resources.Get(flipped)->GetWidth(), 4u);
    EXPECT_FALSE(m_resources.Textures().FindCached(path).IsValid()) << "読み込んでいない版は読まない";
}

} /// @note namespace
} /// @note namespace fbzz::tests
