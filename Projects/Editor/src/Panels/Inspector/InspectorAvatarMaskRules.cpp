/// @file    InspectorAvatarMaskRules.cpp
/// @brief   Avatar Mask のルール操作 (追加・削除・プリセット・左右反転) と純粋ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InspectorAvatarMaskEditor.hpp"
#include <Engine/Asset/AssetManager.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Core/Util/StringUtils.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fbzz::editor::inspector_mask {

std::string MirrorBonePath(std::string path)
{
    const auto replaceAll = [](std::string& value, std::string_view from, std::string_view to) {
        size_t position = 0;
        while ((position = value.find(from, position)) != std::string::npos) {
            value.replace(position, from.size(), to);
            position += to.size();
        }
    };
    replaceAll(path, "Left", "__FBZZ_RIGHT__");
    replaceAll(path, "Right", "Left");
    replaceAll(path, "__FBZZ_RIGHT__", "Right");
    replaceAll(path, "left", "__fbzz_right__");
    replaceAll(path, "right", "left");
    replaceAll(path, "__fbzz_right__", "right");
    replaceAll(path, "_L", "__FBZZ_R__");
    replaceAll(path, "_R", "_L");
    replaceAll(path, "__FBZZ_R__", "_R");
    replaceAll(path, "_l", "__fbzz_r__");
    replaceAll(path, "_r", "_l");
    replaceAll(path, "__fbzz_r__", "_r");
    replaceAll(path, "L_", "__FBZZ_R_PREFIX__");
    replaceAll(path, "R_", "L_");
    replaceAll(path, "__FBZZ_R_PREFIX__", "R_");
    replaceAll(path, "l_", "__fbzz_r_prefix__");
    replaceAll(path, "r_", "l_");
    replaceAll(path, "__fbzz_r_prefix__", "r_");
    return path;
}

std::string BuildSourceSignature(const std::string& sourcePath)
{
    if (sourcePath.empty()) {
        return std::string{};
    }
    const std::string resolved = asset::AssetManager::ResolveAssetPath(sourcePath);
    if (resolved.empty()) {
        return std::string{};
    }
    std::error_code error;
    const std::filesystem::path path = util::FileSystem::PathFromUtf8(resolved);
    if (!std::filesystem::exists(path, error) || error) {
        return std::string{};
    }
    const auto writeTime = std::filesystem::last_write_time(path, error);
    if (error) {
        return std::string{};
    }
    const uintmax_t fileSize = std::filesystem::file_size(path, error);
    if (error) {
        return std::string{};
    }
    return std::to_string(writeTime.time_since_epoch().count()) +
           ":" + std::to_string(fileSize);
}

MaskRuleState CycleRuleState(MaskRuleState state)
{
    switch (state) {
    case MaskRuleState::Inherit:
        return MaskRuleState::Include;
    case MaskRuleState::Include:
        return MaskRuleState::Exclude;
    case MaskRuleState::Exclude:
        return MaskRuleState::Inherit;
    case MaskRuleState::Mixed:
        return MaskRuleState::Include;
    }
    return MaskRuleState::Inherit;
}

asset::AvatarMaskEntry* AvatarMaskEditor::FindEntry(std::string_view path)
{
    for (auto& entry : m_mask.entries) {
        if (entry.bonePath == path) {
            return &entry;
        }
    }
    return nullptr;
}

int AvatarMaskEditor::FindEntryIndex(std::string_view path) const
{
    for (int i = 0; i < static_cast<int>(m_mask.entries.size()); ++i) {
        if (m_mask.entries[static_cast<size_t>(i)].bonePath == path) {
            return i;
        }
    }
    return -1;
}

MaskRuleState AvatarMaskEditor::RuleState(std::string_view path)
{
    const auto* entry = FindEntry(path);
    if (!entry) {
        return MaskRuleState::Inherit;
    }
    return entry->weight > 0.001f ? MaskRuleState::Include : MaskRuleState::Exclude;
}

void AvatarMaskEditor::SetRule(std::string path, MaskRuleState state, float weight)
{
    const int index = FindEntryIndex(path);
    if (state == MaskRuleState::Inherit) {
        if (index >= 0) {
            m_mask.entries.erase(m_mask.entries.begin() + index);
        }
        return;
    }
    weight = std::isfinite(weight) ? std::clamp(weight, 0.0f, 1.0f) : 0.0f;
    if (index < 0) {
        asset::AvatarMaskEntry entry;
        entry.bonePath = std::move(path);
        entry.weight = weight;
        entry.includeChildren = true;
        m_mask.entries.push_back(std::move(entry));
        return;
    }
    auto& entry = m_mask.entries[static_cast<size_t>(index)];
    entry.weight = weight;
    entry.includeChildren = true;
}

std::string AvatarMaskEditor::NodePath(int nodeIndex) const
{
    return asset::BuildSkeletonNodePath(*m_skeleton, nodeIndex);
}

void AvatarMaskEditor::SetNodeRule(int nodeIndex, MaskRuleState state)
{
    if (!m_skeleton) {
        return;
    }
    const std::string path = NodePath(nodeIndex);
    if (path.empty()) {
        return;
    }
    SetRule(path, state);
}

void AvatarMaskEditor::ClearBranchEntries(int nodeIndex)
{
    if (!m_skeleton) {
        return;
    }
    const std::string rootPath = NodePath(nodeIndex);
    if (rootPath.empty()) {
        return;
    }
    m_mask.entries.erase(
        std::remove_if(m_mask.entries.begin(), m_mask.entries.end(),
            [&rootPath](const asset::AvatarMaskEntry& entry) {
                if (entry.bonePath == rootPath) {
                    return true;
                }
                return entry.bonePath.size() > rootPath.size()
                    && entry.bonePath.compare(0, rootPath.size(), rootPath) == 0
                    && entry.bonePath[rootPath.size()] == '/';
            }),
        m_mask.entries.end());
}

void AvatarMaskEditor::ApplyBranchRule(int nodeIndex, MaskRuleState state)
{
    // いったん配下の明示ルールを消してから親へ設定する。Include 済みの親に子の Exclude が
    // 残ると表示が Mixed のままになり、Include → Exclude → Inherit の循環が成立しない。
    ClearBranchEntries(nodeIndex);
    if (state != MaskRuleState::Inherit) {
        SetNodeRule(nodeIndex, state);
    }
}

void AvatarMaskEditor::AddNameRule(const std::string& name)
{
    if (!m_skeleton) {
        SetRule(name, MaskRuleState::Include);
        return;
    }
    for (int i = 0; i < static_cast<int>(m_skeleton->nodes.size()); ++i) {
        const auto& node = m_skeleton->nodes[static_cast<size_t>(i)];
        if (util::StringUtils::ToLower(node.name) == util::StringUtils::ToLower(name)) {
            SetNodeRule(i, MaskRuleState::Include);
            return;
        }
    }
    SetRule(name, MaskRuleState::Include);
}

void AvatarMaskEditor::AddBodyPartRules(asset::HumanoidBodyPart part)
{
    bool added = false;
    if (m_skeleton) {
        for (int i = 0; i < static_cast<int>(m_skeleton->nodes.size()); ++i) {
            const auto& node = m_skeleton->nodes[static_cast<size_t>(i)];
            if (!asset::BoneNameMatchesBodyPart(node.name, part)) {
                continue;
            }
            SetNodeRule(i, MaskRuleState::Include);
            added = true;
        }
    }
    if (!added) {
        const auto& patterns = asset::HumanoidBonePatterns(part);
        SetRule(patterns.empty() ? asset::HumanoidBodyPartName(part) : patterns.front(),
                MaskRuleState::Include);
    }
}

void AvatarMaskEditor::ReplaceWithPreset(const char* preset)
{
    m_mask.entries.clear();
    m_mask.defaultInclude = false;
    if (std::strcmp(preset, "Upper Body") == 0) {
        AddNameRule("Spine");
        AddBodyPartRules(asset::HumanoidBodyPart::Head);
        AddBodyPartRules(asset::HumanoidBodyPart::LeftArm);
        AddBodyPartRules(asset::HumanoidBodyPart::RightArm);
        AddBodyPartRules(asset::HumanoidBodyPart::LeftHand);
        AddBodyPartRules(asset::HumanoidBodyPart::RightHand);
    } else if (std::strcmp(preset, "Lower Body") == 0) {
        AddNameRule("Hips");
        AddBodyPartRules(asset::HumanoidBodyPart::LeftLeg);
        AddBodyPartRules(asset::HumanoidBodyPart::RightLeg);
    } else if (std::strcmp(preset, "Arms Only") == 0) {
        AddBodyPartRules(asset::HumanoidBodyPart::LeftArm);
        AddBodyPartRules(asset::HumanoidBodyPart::RightArm);
    } else if (std::strcmp(preset, "Hands Only") == 0) {
        AddBodyPartRules(asset::HumanoidBodyPart::LeftHand);
        AddBodyPartRules(asset::HumanoidBodyPart::RightHand);
    } else if (std::strcmp(preset, "Facial") == 0) {
        AddBodyPartRules(asset::HumanoidBodyPart::Head);
    } else if (std::strcmp(preset, "Root Motion Only") == 0) {
        AddBodyPartRules(asset::HumanoidBodyPart::Root);
    }
    asset::CompressAvatarMaskEntries(m_mask);
    m_dirty = true;
}

void AvatarMaskEditor::MirrorMask()
{
    std::vector<asset::AvatarMaskEntry> mirrored;
    mirrored.reserve(m_mask.entries.size());
    for (const auto& entry : m_mask.entries) {
        auto copy = entry;
        copy.bonePath = MirrorBonePath(copy.bonePath);
        mirrored.push_back(std::move(copy));
    }
    m_mask.entries = std::move(mirrored);
    asset::CompressAvatarMaskEntries(m_mask);
    m_dirty = true;
}

void AvatarMaskEditor::PrepareForSave()
{
    // UI で skeletonSourcePath 自体が変更された場合も、描画開始時の古い署名を
    // 保存しないように、その時点のパスから再計算する。
    // 重複した Bone パスは Advanced Rules の直接編集で発生し得るため、保存前に
    // 正規化して「削除したのに同じルールが残る」状態も防ぐ。
    asset::CompressAvatarMaskEntries(m_mask);
    m_mask.skeletonSourceSignature = BuildSourceSignature(m_mask.skeletonSourcePath);
}

} // namespace fbzz::editor::inspector_mask
