/// @file    RenderTargetStore.cpp
/// @brief   RenderTargetStore の実装: 描画先・キューブマップ・計算テクスチャ・動的テクスチャの生成と、色・深度のテクスチャの引き当て。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 色・深度の SRV ラッパーはテクスチャのプールへ登録し、登録簿の色・深度の表 (Key(描画先) で引く) へ控える。
#include <Graphics/Renderer/Resources/RenderTargetStore.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Resources/TextureStore.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <Core/Logger/Logger.hpp>
#include <cstdint>
#include <utility>
#include <vector>

namespace fbzz::renderer {

RenderTargetStore::RenderTargetStore(ResourceManager& manager)
    : m_registry(manager)
{
}

ResourceHandle<RenderTargetTag> RenderTargetStore::Create(uint32_t width, uint32_t height, uint32_t colorCount,
                                                                    Where where)
{
    return Create(width, height, RenderTargetDesc{ colorCount, Format::RGBA16F, true }, where);
}

ResourceHandle<RenderTargetTag> RenderTargetStore::Create(uint32_t width, uint32_t height,
                                                                    const RenderTargetDesc& desc,
                                                                    Where where)
{
    const uint32_t colorCount = desc.colorCount;
    auto rt = m_registry.m_renderer.CreateNativeRenderTarget(width, height, desc);
    if (!rt) {
        return ResourceHandle<RenderTargetTag>::Null();
    }

    std::vector<ResourceHandle<TextureTag>> colors;
    colors.reserve(colorCount);
    for (uint32_t i = 0; i < colorCount; ++i) {
        auto colorTexture = m_registry.m_renderer.CreateNativeTextureFromRenderTarget(
            *rt,
            i,
            RenderTargetTextureKind::Color);
        const std::size_t colorBytes = colorTexture ? TextureStore::EstimateBytes(*colorTexture) : 0;
        colors.push_back(m_registry.m_textures.Insert(std::move(colorTexture), colorBytes,
                                           "RenderTargetColorTexture", where.file_name(), static_cast<int>(where.line())));
    }

    // 深度を持たない RT では SRV も作らない。GetDepthTexture は無効ハンドルを返し、
    // 束縛しようとした側で «読めない» ことが分かる。
    ResourceHandle<TextureTag> depth = ResourceHandle<TextureTag>::Null();
    if (desc.withDepth) {
        auto depthTexture = m_registry.m_renderer.CreateNativeTextureFromRenderTarget(
            *rt,
            0,
            RenderTargetTextureKind::Depth);
        const std::size_t depthBytes = depthTexture ? TextureStore::EstimateBytes(*depthTexture) : 0;
        depth = m_registry.m_textures.Insert(std::move(depthTexture), depthBytes,
                                  "RenderTargetDepthTexture", where.file_name(), static_cast<int>(where.line()));
    }

    // 0 バイトとして登録: RT のメモリは上で登録した色/深度テクスチャ側に計上済みで、
    // ここでも数えると同じ実体を二重に積む。
    ResourceHandle<RenderTargetTag> handle =
        m_registry.m_renderTargets.Insert(std::move(rt), 0, "RenderTarget", where.file_name(), static_cast<int>(where.line()));
    const uint64_t key = ResourceRegistry::Key(handle);
    m_registry.m_renderTargetColors[key] = std::move(colors);
    m_registry.m_renderTargetDepths[key] = depth;
    return handle;
}

ResourceHandle<RenderTargetTag> RenderTargetStore::CreateCubemap(uint32_t size, uint32_t mipCount,
                                                                           Where where)
{
    auto rt = m_registry.m_renderer.CreateNativeCubemapRenderTarget(size, mipCount);
    if (!rt) {
        return ResourceHandle<RenderTargetTag>::Null();
    }

    // Cube の色 SRV は通常 RT と同じ解放経路で管理し、face 描画用の内部 depth は backend が所有する。
    // 内部 depth は公開 SRV として登録しないため、GetDepthTexture は無効ハンドルを返す。
    std::vector<ResourceHandle<TextureTag>> colors;
    if (auto cubeTex = m_registry.m_renderer.CreateNativeCubeTextureFromRenderTarget(*rt)) {
        // 6 面ぶん。GetWidth/GetHeight は 1 面の寸法しか返さない。
        const std::size_t cubeBytes = TextureStore::EstimateBytes(*cubeTex) * 6u;
        colors.push_back(m_registry.m_textures.Insert(std::move(cubeTex), cubeBytes,
                                           "CubemapRenderTargetTexture", where.file_name(), static_cast<int>(where.line())));
    }

    ResourceHandle<RenderTargetTag> handle =
        m_registry.m_renderTargets.Insert(std::move(rt), 0, "CubemapRenderTarget", where.file_name(), static_cast<int>(where.line()));
    m_registry.m_renderTargetColors[ResourceRegistry::Key(handle)] = std::move(colors);
    return handle;
}

ResourceHandle<TextureTag> RenderTargetStore::CreateComputeTexture(uint32_t width, uint32_t height, Where where)
{
    return m_registry.m_textures.Insert(m_registry.m_renderer.CreateNativeComputeTexture(width, height),
                             // RGBA16F
                             static_cast<std::size_t>(width) * height * 8u,
                             "ComputeTexture", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<TextureTag> RenderTargetStore::CreateComputeTexture3D(
    uint32_t width, uint32_t height, uint32_t depth, Where where)
{
    auto texture = m_registry.m_renderer.CreateNativeComputeTexture3D(width, height, depth);
    if (!texture) {
        FBZZ_LOG_WARN("CreateComputeTexture3D: backend does not support 3D compute textures (%ux%ux%u)",
                      width, height, depth);
        return ResourceHandle<TextureTag>::Null();
    }
    // RGBA16F
    const std::size_t bytes = TextureStore::EstimateBytes(*texture, 8u);
    return m_registry.m_textures.Insert(std::move(texture), bytes, "ComputeTexture3D", where.file_name(), static_cast<int>(where.line()));
}

ResourceHandle<TextureTag> RenderTargetStore::CreateDynamicTexture(
    uint32_t width, uint32_t height, DynamicTextureFormat format, Where where)
{
    ResourceHandle<TextureTag> result;
    // Initial clearing records a transfer, so creation obeys the same synchronous render-thread boundary as updates.
    m_registry.m_renderer.ExecuteResourceOperation([&] {
        auto texture = m_registry.m_renderer.CreateNativeDynamicTexture(width, height, format);
        if (!texture) {
            FBZZ_LOG_WARN("CreateDynamicTexture: backend does not support dynamic textures (%ux%u)", width, height);
            return;
        }
        const std::size_t bytes = TextureStore::EstimateBytes(*texture, format == DynamicTextureFormat::R8 ? 1u : 4u);
        result = m_registry.m_textures.Insert(std::move(texture), bytes, "DynamicTexture", where.file_name(), static_cast<int>(where.line()));
    });
    return result;
}

ResourceHandle<TextureTag> RenderTargetStore::GetColorTexture(ResourceHandle<RenderTargetTag> rt, uint32_t index) const
{
    auto it = m_registry.m_renderTargetColors.find(ResourceRegistry::Key(rt));
    if (it == m_registry.m_renderTargetColors.end()) {
        return ResourceHandle<TextureTag>::Null();
    }
    if (index >= it->second.size()) {
        return ResourceHandle<TextureTag>::Null();
    }
    return it->second[index];
}

ResourceHandle<TextureTag> RenderTargetStore::GetDepthTexture(ResourceHandle<RenderTargetTag> rt) const
{
    auto it = m_registry.m_renderTargetDepths.find(ResourceRegistry::Key(rt));
    if (it == m_registry.m_renderTargetDepths.end()) {
        return ResourceHandle<TextureTag>::Null();
    }
    return it->second;
}

ResourceHandle<TextureTag> RenderTargetStore::GetCubemapTexture(ResourceHandle<RenderTargetTag> rt) const
{
    // キューブ SRV は index 0 のカラーテクスチャとして登録してある。
    return GetColorTexture(rt, 0);
}

} // namespace fbzz::renderer
