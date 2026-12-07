/// @file    RenderGraphTypes.cpp
/// @brief   RenderGraphPass の読み書き一覧の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>

namespace fbzz::renderer {

std::vector<std::string> RenderGraphPass::Reads() const
{
    std::vector<std::string> result;
    for (const auto& access : accesses) {
        if (access.usage == RenderResourceUsage::Read || access.usage == RenderResourceUsage::ReadWrite) {
            result.push_back(access.name);
        }
    }
    return result;
}

std::vector<std::string> RenderGraphPass::Writes() const
{
    std::vector<std::string> result;
    for (const auto& access : accesses) {
        if (access.usage == RenderResourceUsage::Write || access.usage == RenderResourceUsage::ReadWrite) {
            result.push_back(access.name);
        }
    }
    return result;
}

} // namespace fbzz::renderer
