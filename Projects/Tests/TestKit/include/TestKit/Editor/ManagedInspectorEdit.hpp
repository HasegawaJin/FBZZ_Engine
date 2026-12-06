/// @file    ManagedInspectorEdit.hpp
/// @brief   テストが C# 設定の Inspector 編集を本番と同じ ApplyManagedInspectorBatch 経路で行うための補助。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include <Editor/Script/Managed/ManagedScriptSettings.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::testkit {

/// @brief 1 個体への設定編集を、Inspector と同じ ApplyManagedInspectorBatch へ 1 件の編集として渡す。
/// @param[in,out] context 編集対象のシーンと Undo を持つ Editor 文脈。
/// @param[in] target 編集内容を採取した時点の Script 個体の識別情報。
/// @param[in] fields 変更した設定キーだけを含む JSON オブジェクト。
/// @param[in] rebindReferences ピッカーで選び直した参照の RFC 6901 パス。
/// @param[in] referenceMoves 配列の移動後も参照値を維持するための移動情報。null なら指定なし。
/// @param[in] expectedRevision 設定を表示した時点のリビジョン。空なら照合しない。
/// @param[in] patches 設定の葉の差し替えや配列操作の配列。null なら指定なし。
/// @param[in] editSession 同じ Inspector 操作を関連付けるセッション ID。0 は未指定。
/// @return ApplyManagedInspectorBatch の結果。
editor::OpResult ApplyManagedInspectorEdit(editor::EditorContext& context, const editor::ManagedSettingsTarget& target,
    const editor::OpData& fields, const std::vector<std::string>& rebindReferences = {},
    const editor::OpData& referenceMoves = {}, std::string_view expectedRevision = {},
    const editor::OpData& patches = {}, uint64_t editSession = 0);

} // namespace fbzz::testkit
