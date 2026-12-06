/// @file    ManagedInspectorEdit.cpp
/// @brief   テスト用の Inspector 設定編集を ApplyManagedInspectorBatch へ接続する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/Editor/ManagedInspectorEdit.hpp>

#include <utility>

namespace fbzz::testkit {

editor::OpResult ApplyManagedInspectorEdit(editor::EditorContext& context, const editor::ManagedSettingsTarget& target,
    const editor::OpData& fields, const std::vector<std::string>& rebindReferences,
    const editor::OpData& referenceMoves, std::string_view expectedRevision,
    const editor::OpData& patches, uint64_t editSession)
{
    editor::ManagedSettingsEdit edit;
    edit.target = target;
    edit.fields = fields;
    if (!patches.IsNull()) {
        edit.patches = patches;
    }
    if (!referenceMoves.IsNull()) {
        edit.referenceMoves = referenceMoves;
    }
    edit.rebindReferences = rebindReferences;
    edit.expectedRevision = std::string(expectedRevision);
    edit.editSession = editSession;
    return editor::ApplyManagedInspectorBatch(context, {std::move(edit)});
}

} // namespace fbzz::testkit
