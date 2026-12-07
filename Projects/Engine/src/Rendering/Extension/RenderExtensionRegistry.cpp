/// @file    RenderExtensionRegistry.cpp
/// @brief   描画の拡張の一覧を持つ登録簿の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Engine/Rendering/Extension/RenderExtensionRegistry.hpp>
#include <utility>

namespace fbzz::scene {
namespace {

/// @param[in] set 拡張の組。
/// @return 組の名前。Graphics 側があればその名前、なければ抽出側の名前。両方 null なら空。
std::string_view NameOf(const RenderExtensionSet& set)
{
    if (set.graphics) {
        return set.graphics->Name();
    }
    if (set.extraction) {
        return set.extraction->Name();
    }
    return {};
}

} // namespace

RenderExtensionRegistry& RenderExtensionRegistry::Instance()
{
    static RenderExtensionRegistry registry;
    return registry;
}

void RenderExtensionRegistry::Register(RenderExtensionSet set)
{
    if (!set.graphics && !set.extraction) {
        return;
    }
    std::vector<RenderExtensionSet> sets;
    {
        const std::lock_guard lock(m_mutex);
        sets = m_snapshot->sets;
    }
    for (const auto& existing : sets) {
        if (NameOf(existing) == NameOf(set)) {
            return;
        }
    }
    sets.push_back(std::move(set));
    Rebuild(std::move(sets));
}

std::vector<RenderExtensionSet> RenderExtensionRegistry::Replace(std::vector<RenderExtensionSet> sets)
{
    std::vector<RenderExtensionSet> previous;
    {
        const std::lock_guard lock(m_mutex);
        previous = m_snapshot->sets;
    }
    Rebuild(std::move(sets));
    return previous;
}

std::shared_ptr<const RenderExtensionSnapshot> RenderExtensionRegistry::Acquire() const
{
    const std::lock_guard lock(m_mutex);
    return m_snapshot;
}

bool RenderExtensionRegistry::NeedsSceneInputs(const renderer::RenderPassContext& context) const
{
    const auto snapshot = Acquire();
    for (const auto& extension : snapshot->extraction) {
        if (extension->NeedsSceneInputs(context)) {
            return true;
        }
    }
    return false;
}

void RenderExtensionRegistry::ExtractMaterial(const MaterialExtractionSource& source, renderer::RenderMaterial& material) const
{
    const auto snapshot = Acquire();
    for (const auto& extension : snapshot->extraction) {
        extension->ExtractMaterial(source, material);
    }
}

void RenderExtensionRegistry::ExtractMeshView(const ExtractionExtensionContext& context,
    std::span<const UnresolvedLodSource> unresolvedLodSources, renderer::RenderExtensionPayloads& payloads) const
{
    const auto snapshot = Acquire();
    for (const auto& extension : snapshot->extraction) {
        extension->ExtractMeshView(context, unresolvedLodSources, payloads);
    }
}

void RenderExtensionRegistry::ExtractLights(const ExtractionExtensionContext& context,
    renderer::RenderExtensionPayloads& payloads) const
{
    const auto snapshot = Acquire();
    for (const auto& extension : snapshot->extraction) {
        extension->ExtractLights(context, payloads);
    }
}

void RenderExtensionRegistry::ExtractEnvironment(const ExtractionExtensionContext& context,
    renderer::RenderExtensionPayloads& payloads) const
{
    const auto snapshot = Acquire();
    for (const auto& extension : snapshot->extraction) {
        extension->ExtractEnvironment(context, payloads);
    }
}

void RenderExtensionRegistry::ExtractEffects(const ExtractionExtensionContext& context,
    const renderer::EffectRenderInputs& extracted, renderer::RenderExtensionPayloads& payloads) const
{
    const auto snapshot = Acquire();
    for (const auto& extension : snapshot->extraction) {
        extension->ExtractEffects(context, extracted, payloads);
    }
}

void RenderExtensionRegistry::Rebuild(std::vector<RenderExtensionSet> sets)
{
    auto snapshot = std::make_shared<RenderExtensionSnapshot>();
    for (const auto& set : sets) {
        if (set.graphics) {
            snapshot->graphics.push_back(set.graphics);
        }
        if (set.extraction) {
            snapshot->extraction.push_back(set.extraction);
        }
    }
    snapshot->sets = std::move(sets);
    const std::lock_guard lock(m_mutex);
    m_snapshot = std::move(snapshot);
}

ScopedRenderExtensions::ScopedRenderExtensions(std::vector<RenderExtensionSet> sets)
    : m_previous(RenderExtensionRegistry::Instance().Replace(std::move(sets)))
{
}

ScopedRenderExtensions::~ScopedRenderExtensions()
{
    (void)RenderExtensionRegistry::Instance().Replace(std::move(m_previous));
}

} // namespace fbzz::scene
