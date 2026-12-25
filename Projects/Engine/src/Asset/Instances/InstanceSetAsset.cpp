/// @file    InstanceSetAsset.cpp
/// @brief   共有インスタンスの編集データを検証し、不変の配置スナップショットを公開する。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <Engine/Asset/Instances/InstanceSetAsset.hpp>
#include <Engine/Asset/Data/DataAssetFactory.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <algorithm>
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
    reflector.ListField("partTints", m_partTints);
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
        staged.m_partTints.push_back(part.tint);
    }
    if (std::all_of(parts.begin(), parts.end(), [](const InstanceMeshPart& part) { return part.tint == math::Vector3::ONE; })) {
        staged.m_partTints.clear();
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
namespace {

/// @brief 内容ハッシュへ 64 ビット値を加える (FNV-1a の 1 ステップ)。
/// @param[in,out] hash 内容ハッシュ。
/// @param[in] value 加える値。
void HashAdd(uint64_t& hash, uint64_t value)
{
    hash = (hash ^ value) * ::fbzz::util::FNV1A_64_PRIME;
}

/// @brief 内容ハッシュへベクトルの 3 成分のビット列を加える。
/// @param[in,out] hash 内容ハッシュ。
/// @param[in] value 加えるベクトル。
void HashAddVector(uint64_t& hash, math::Vector3 value)
{
    HashAdd(hash, std::bit_cast<uint32_t>(value.x));
    HashAdd(hash, std::bit_cast<uint32_t>(value.y));
    HashAdd(hash, std::bit_cast<uint32_t>(value.z));
}

} // namespace

bool InstanceSetAsset::HasValidLayout() const
{
    const size_t count = m_positions.size();
    // 個体データの並列配列と、描画部品の並列配列を別々に照合する。
    if (count > 1048576 || m_ids.size() != count || m_rotations.size() != count || m_scales.size() != count) {
        return false;
    }
    if (m_meshPaths.empty() || m_meshPaths.size() > 64 || m_materialPaths.size() != m_meshPaths.size()
        || m_partLods.size() != m_meshPaths.size()) {
        return false;
    }
    if (!m_partTints.empty() && m_partTints.size() != m_meshPaths.size()) {
        return false;
    }
    if (m_lodHeights.empty() || m_lodHeights.size() > 4) {
        return false;
    }

    float previous = 2.0f;
    for (float value : m_lodHeights) {
        if (!std::isfinite(value) || value<0 || value>=previous || value>1) {
            return false;
        }
        previous=value;
    }
    return true;
}

bool InstanceSetAsset::HashPlacements(uint64_t& hash) const
{
    std::unordered_set<int> ids;
    for (size_t i=0; i<m_positions.size(); ++i) {
        if (m_ids[i]<=0 || !ids.insert(m_ids[i]).second || !math::IsFinite(m_positions[i]) || !math::IsFinite(m_rotations[i])
            || !math::IsFinite(m_scales[i]) || std::abs(m_scales[i].x)<0.00001f || std::abs(m_scales[i].y)<0.00001f || std::abs(m_scales[i].z)<0.00001f) {
            return false;
        }
        HashAdd(hash, static_cast<uint32_t>(m_ids[i]));
        HashAddVector(hash, m_positions[i]);
        HashAddVector(hash, m_rotations[i]);
        HashAddVector(hash, m_scales[i]);
    }
    return true;
}

bool InstanceSetAsset::HashParts(uint64_t& hash) const
{
    std::array<bool,4> hasLod{};
    for (size_t i=0; i<m_meshPaths.size(); ++i) {
        if (m_meshPaths[i].empty() || m_materialPaths[i].empty() || m_partLods[i]<0
            || static_cast<size_t>(m_partLods[i])>=m_lodHeights.size()) {
            return false;
        }
        hasLod[m_partLods[i]]=true;
        for (unsigned char c : m_meshPaths[i]) HashAdd(hash, c);
        HashAdd(hash, 0);
        for (unsigned char c : m_materialPaths[i]) HashAdd(hash, c);
        HashAdd(hash, 0);
        HashAdd(hash, static_cast<uint32_t>(m_partLods[i]));
        if (m_partTints.empty()) {
            continue;
        }
        const math::Vector3& tint = m_partTints[i];
        if (!math::IsFinite(tint) || tint.x < 0.0f || tint.y < 0.0f || tint.z < 0.0f) {
            return false;
        }
        HashAddVector(hash, tint);
    }
    for (size_t i = 0; i < m_lodHeights.size(); ++i) {
        if (!hasLod[i]) {
            return false;
        }
        HashAdd(hash, std::bit_cast<uint32_t>(m_lodHeights[i]));
    }
    HashAdd(hash, m_positions.size());
    return true;
}

bool InstanceSetAsset::Rebuild()
{
    const size_t count = m_positions.size();
    const auto invalid = [&] { m_snapshot.reset(); m_parts.clear(); return false; };
    uint64_t hash=::fbzz::util::FBZZ_STABLE_HASH_BASIS;
    if (!HasValidLayout() || !HashPlacements(hash) || !HashParts(hash)) {
        return invalid();
    }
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
        m_parts.push_back({m_meshPaths[i],m_materialPaths[i],static_cast<uint32_t>(m_partLods[i]),
            m_partTints.empty() ? math::Vector3::ONE : m_partTints[i]});
    }
    m_signature = hash;
    m_snapshot = std::move(snapshot);
    return true;
}
} // namespace fbzz::asset
FBZZ_REGISTER_BUILTIN_DATA_ASSET(::fbzz::asset::InstanceSetAsset);
