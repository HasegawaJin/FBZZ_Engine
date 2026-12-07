/// @file    SizedRenderTarget.cpp
/// @brief   寸法に合わせて作り直すレンダーターゲットの保持者の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Renderer/Resources/Textures/SizedRenderTarget.hpp>

namespace fbzz::renderer {

bool SizedRenderTarget::Ensure(ResourceManager& resources,
                               uint32_t width, uint32_t height, uint32_t colorCount,
                               Where where)
{
    RenderTargetDesc desc{};
    desc.colorCount = colorCount;
    return Ensure(resources, width, height, desc, where);
}

bool SizedRenderTarget::Ensure(ResourceManager& resources,
                               uint32_t width, uint32_t height, const RenderTargetDesc& desc,
                               Where where)
{
    // 世代は見ない。Reset をまたぐ作り直しは、持ち主が ReleaseResources から Release(resources) を呼んで済ませる。
    // 別の Manager で作ったハンドルは、その Manager のものとして使い続けない (作り直す)。
    const bool sameDesc = m_desc.colorCount == desc.colorCount && m_desc.format == desc.format
        && m_desc.withDepth == desc.withDepth && m_desc.reversedZ == desc.reversedZ;
    const bool sameManager = m_handle.owner == resources.GetInstanceId();
    if (m_handle.IsValid() && sameManager && m_width == width && m_height == height && sameDesc) {
        return false;
    }

    if (m_handle.IsValid()) {
        resources.Release(m_handle);
    }
    m_handle = resources.RenderTargets().Create(width, height, desc, where);
    m_width  = width;
    m_height = height;
    m_desc   = desc;
    return true;
}

void SizedRenderTarget::Release(ResourceManager& resources)
{
    if (m_handle.IsValid()) {
        resources.Release(m_handle);
    }
    m_handle = {};
    m_width = m_height = 0;
}

} // namespace fbzz::renderer
