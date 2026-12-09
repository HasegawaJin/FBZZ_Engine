/// @file    ControlPointReferenceProbe.hpp
/// @brief   制御点マーカーの削除前に、ほかの部品やスクリプトがそのオブジェクトを参照していないか調べる反射の走査。
/// @author  Hasegawa Jin
/// @date    2026-12-09
/// @note ControlPointOperators.cpp と AdditionalControlPointOperators.cpp が共有する Op 層の内部ヘッダー。
#pragma once

#include <Engine/Reflection/Reflection.hpp>
#include <Engine/Scene/Scene.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace fbzz::editor {

/// @note typed reference だけを拾う。未実体化 Script は保存 GUID を含む場合に削除を保守的に拒否する。
class ControlPointReferenceProbe final : public scene::NullReflector {
public:
    using scene::IReflector::Field;
    using scene::IReflector::ListField;

    /// @brief 調べる対象のオブジェクト群から、GUID とエンティティの集合を作る。
    /// @param[in] objects guid と stamp.entity を持つオブジェクトの列。
    /// @param[in] matchEntityRefGuid true なら EntityRef の列は guid があれば guid で照合する。false なら id だけで照合する。
    template <typename Object>
    ControlPointReferenceProbe(const std::vector<Object>& objects, bool matchEntityRefGuid)
        : m_matchEntityRefGuid(matchEntityRefGuid)
    {
        m_guids.reserve(objects.size());
        m_entities.reserve(objects.size());
        for (const auto& object : objects) {
            m_guids.insert(object.guid);
            if (object.stamp.entity.IsValid()) {
                m_entities.insert(EntityKey(object.stamp.entity));
            }
        }
    }

    void Field(const char*, scene::EntityID& id) override
    {
        found |= id.IsValid() && m_entities.contains(EntityKey(id));
    }
    void ListField(const char* name, std::vector<scene::EntityRef>& values) override
    {
        for (auto& value : values) {
            if (m_matchEntityRefGuid && !value.guid.empty()) {
                found |= m_guids.contains(value.guid);
            } else {
                Field(name, value.id);
            }
        }
    }
    void ObjectReferenceField(const char*, scene::ObjectReference& reference) override
    {
        found |= m_guids.contains(reference.guid);
    }
    void ObjectReferenceListField(const char* name, std::vector<scene::ObjectReference>& values) override
    {
        for (auto& value : values) {
            ObjectReferenceField(name, value);
        }
    }

    /// @brief 保存済みの TOML 文字列に、対象の GUID が含まれうるか。
    bool SavedMayReference(const std::string& fields) const
    {
        return std::any_of(m_guids.begin(), m_guids.end(), [&fields](const auto& guid) {
            return !guid.empty() && fields.find(guid) != std::string::npos;
        });
    }

    bool found = false; ///< 参照が見つかったか。

private:
    static std::uint64_t EntityKey(scene::EntityID id)
    {
        return static_cast<std::uint64_t>(id.generation) << 32 | id.index;
    }

    bool m_matchEntityRefGuid; ///< EntityRef を guid でも照合するか。
    std::unordered_set<std::string> m_guids; ///< 対象の GUID の集合。
    std::unordered_set<std::uint64_t> m_entities; ///< 対象のエンティティの集合。
};

} // namespace fbzz::editor
