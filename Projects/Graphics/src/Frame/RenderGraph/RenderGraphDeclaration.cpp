/// @file    RenderGraphDeclaration.cpp
/// @brief   RenderGraphDeclaration の実装 (パス・出力・資源の登録)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp>

#include <utility>

namespace fbzz::renderer {

void RenderGraphDeclaration::Clear()
{
    m_passes.clear();
    m_outputs.clear();
    m_resources.clear();
}

void RenderGraphDeclaration::AddPass(std::string_view name,
                                     std::initializer_list<std::string_view> reads,
                                     std::initializer_list<std::string_view> writes,
                                     RenderGraphExecuteFn execute)
{
    AddPass(name, reads, writes, std::move(execute), true);
}

void RenderGraphDeclaration::AddPass(std::string_view name,
                                     std::initializer_list<std::string_view> reads,
                                     std::initializer_list<std::string_view> writes,
                                     RenderGraphExecuteFn execute,
                                     bool allowCulling)
{
    std::vector<RenderResourceAccess> accesses;
    accesses.reserve(reads.size() + writes.size());
    for (std::string_view read : reads) {
        accesses.push_back({ std::string(read), RenderResourceUsage::Read });
    }
    for (std::string_view write : writes) {
        accesses.push_back({ std::string(write), RenderResourceUsage::Write });
    }
    AddPass(name, std::move(accesses), std::move(execute), allowCulling);
}

void RenderGraphDeclaration::AddPass(std::string_view name,
                                     std::initializer_list<RenderResourceAccess> accesses,
                                     RenderGraphExecuteFn execute,
                                     bool allowCulling)
{
    AddPass(name, std::vector<RenderResourceAccess>(accesses.begin(), accesses.end()),
            std::move(execute), allowCulling);
}

void RenderGraphDeclaration::AddPass(std::string_view name,
                                     std::vector<RenderResourceAccess> accesses,
                                     RenderGraphExecuteFn execute,
                                     bool allowCulling)
{
    RenderGraphPass pass;
    pass.name = name;
    pass.accesses = std::move(accesses);
    pass.execute = std::move(execute);
    pass.allowCulling = allowCulling;
    m_passes.push_back(std::move(pass));
}

void RenderGraphDeclaration::DeclareResource(std::string_view name, const RenderGraphResourceDesc& desc)
{
    RenderGraphResourceDesc stored = desc;
    if (stored.kind == RenderGraphResourceKind::AccelerationStructure) {
        stored.allowAliasing = false;
    }
    m_resources[std::string(name)] = stored;
}

void RenderGraphDeclaration::SetOutputs(std::initializer_list<std::string_view> outputs)
{
    m_outputs.clear();
    m_outputs.reserve(outputs.size());
    for (std::string_view output : outputs) {
        m_outputs.push_back(std::string(output));
    }
}

void RenderGraphDeclaration::AddOutput(std::string_view name)
{
    m_outputs.emplace_back(name);
}

bool RenderGraphDeclaration::IsImportedResource(const std::string& name) const
{
    auto it = m_resources.find(name);
    return it != m_resources.end() && (it->second.external || !it->second.transient);
}

} // namespace fbzz::renderer
