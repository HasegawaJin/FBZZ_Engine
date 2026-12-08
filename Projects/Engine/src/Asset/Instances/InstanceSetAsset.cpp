/// @file    InstanceSetAsset.cpp
/// @brief   共有インスタンスの編集データを検証し、不変の配置スナップショットを公開する。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <Engine/Asset/Instances/InstanceSetAsset.hpp>
#include <Engine/Asset/Data/DataAssetFactory.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <cmath>
#include <bit>
#include <limits>
#include <unordered_set>
#include <atomic>

namespace fbzz::asset {
void InstanceSetAsset::Reflect(scene::IReflector& reflector)
{
    reflector.ListField("meshPaths", m_meshPaths);
    reflector.ListField("materialPaths", m_materialPaths);
    reflector.ListField("partLods", m_partLods);
    reflector.ListField("lodHeights", m_lodHeights);
    reflector.ListField("ids", m_ids);
    reflector.ListField("positions", m_positions);
    reflector.ListField("rotations", m_rotations);
    reflector.ListField("scales", m_scales);
    if (!Rebuild()) {
        FBZZ_LOG_WARN("InstanceSetAsset: invalid parts, LODs, IDs or placement columns");
    }
}
bool InstanceSetAsset::Replace(std::span<const InstanceMeshPart> parts, std::span<const float> lodHeights,
    std::span<const renderer::InstancePlacement> placements)
{
    InstanceSetAsset staged;
    staged.m_lodHeights.assign(lodHeights.begin(), lodHeights.end());
    for (const auto& part : parts) {
        staged.m_meshPaths.push_back(part.meshPath);
        staged.m_materialPaths.push_back(part.materialPath);
        if (part.lod > 3) {
            return false;
        }
        staged.m_partLods.push_back(static_cast<int>(part.lod));
    }
    for (const auto& value : placements) {
        if (!value.active || value.id > static_cast<uint32_t>(std::numeric_limits<int>::max())) {
            return false;
        }
        staged.m_ids.push_back(static_cast<int>(value.id));
        staged.m_positions.push_back(value.position);
        staged.m_rotations.push_back(value.eulerRadians);
        staged.m_scales.push_back(value.scale);
    }
    staged.m_revision = m_revision;
    if (!staged.Rebuild()) {
        return false;
    }
    *this = std::move(staged);
    return true;
}
bool InstanceSetAsset::Rebuild()
{
    const size_t count = m_positions.size();
    const auto invalid = [&] { m_snapshot.reset(); m_parts.clear(); return false; };
    // 個体データの並列配列と、描画部品の並列配列を別々に照合する。
    if (count > 1048576 || m_ids.size() != count || m_rotations.size() != count || m_scales.size() != count) {
        return invalid();
    }
    if (m_meshPaths.empty() || m_meshPaths.size() > 64 || m_materialPaths.size() != m_meshPaths.size()
        || m_partLods.size() != m_meshPaths.size()) {
        return invalid();
    }
    if (m_lodHeights.empty() || m_lodHeights.size() > 4) {
        return invalid();
    }

    float previous = 2.0f;
    for (float value : m_lodHeights) {
        if (!std::isfinite(value) || value<0 || value>=previous || value>1) {
            return invalid();
        }
        previous=value;
    }
    uint64_t hash=::fbzz::util::FBZZ_STABLE_HASH_BASIS;
    const auto add = [&](uint64_t value) { hash = (hash ^ value) * ::fbzz::util::FNV1A_64_PRIME; };
    const auto vector = [&](math::Vector3 value) { add(std::bit_cast<uint32_t>(value.x)); add(std::bit_cast<uint32_t>(value.y)); add(std::bit_cast<uint32_t>(value.z)); };
    std::unordered_set<int> ids;
    for (size_t i=0; i<count; ++i) {
        if (m_ids[i]<=0 || !ids.insert(m_ids[i]).second || !math::IsFinite(m_positions[i]) || !math::IsFinite(m_rotations[i])
            || !math::IsFinite(m_scales[i]) || std::abs(m_scales[i].x)<0.00001f || std::abs(m_scales[i].y)<0.00001f || std::abs(m_scales[i].z)<0.00001f) {
            return invalid();
        }
        add(static_cast<uint32_t>(m_ids[i]));
        vector(m_positions[i]);
        vector(m_rotations[i]);
        vector(m_scales[i]);
    }
    std::array<bool,4> hasLod{};
    for (size_t i=0; i<m_meshPaths.size(); ++i) {
        if (m_meshPaths[i].empty() || m_materialPaths[i].empty() || m_partLods[i]<0
            || static_cast<size_t>(m_partLods[i])>=m_lodHeights.size()) {
            return invalid();
        }
        hasLod[m_partLods[i]]=true;
        for (unsigned char c : m_meshPaths[i]) add(c); add(0);
        for (unsigned char c : m_materialPaths[i]) add(c); add(0);
        add(static_cast<uint32_t>(m_partLods[i]));
    }
    for (size_t i = 0; i < m_lodHeights.size(); ++i) {
        if (!hasLod[i]) {
            return invalid();
        }
        add(std::bit_cast<uint32_t>(m_lodHeights[i]));
    }
    add(count);
    if (m_snapshot && hash==m_signature) {
        return true;
    }
    // Importer の再読込で別実体になっても、描画側へ渡す世代は過去の値と衝突させない。
    static std::atomic<uint64_t> nextRevision{1};
    auto snapshot = std::make_shared<renderer::InstanceSetData>();
    snapshot->revision = m_revision = nextRevision.fetch_add(1, std::memory_order_relaxed);
    snapshot->placements.reserve(count);
    for (size_t i=0; i<count; ++i) {
        snapshot->placements.push_back({static_cast<uint32_t>(m_ids[i]),m_positions[i],m_rotations[i],m_scales[i],true});
    }
    m_parts.clear();
    for (size_t i=0; i<m_meshPaths.size(); ++i) {
        m_parts.push_back({m_meshPaths[i],m_materialPaths[i],static_cast<uint32_t>(m_partLods[i])});
    }
    m_signature = hash;
    m_snapshot = std::move(snapshot);
    return true;
}
} // namespace fbzz::asset
FBZZ_REGISTER_BUILTIN_DATA_ASSET(::fbzz::asset::InstanceSetAsset);
