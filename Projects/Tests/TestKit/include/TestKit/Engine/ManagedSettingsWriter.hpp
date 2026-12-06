/// @file    ManagedSettingsWriter.hpp
/// @brief   テストが C# 設定を本番と同じ prepare / commit 経路で書き込むための補助。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace fbzz::scene { class ManagedScriptAdapter; }

namespace fbzz::testkit {

/// @brief 設定の差分 JSON を、Editor の Configure 操作と同じ手順で 1 個体へ書き込む。
/// @param[in,out] adapter 書き込み先の C# スクリプト個体。
/// @param[in] fieldsJson 変更するキーだけを含む JSON オブジェクト。
/// @param[in] rebindReferences ピッカーで選び直した参照の RFC 6901 パス。
/// @return 候補の検証と公開が成功したとき true。失敗時は個体の設定を変えず、理由は ManagedScriptRuntime::LastDiagnostic に残る。
/// @note 現在のリビジョンを読み、PREPARE_SETTINGS を DispatchPreparedSettings へ渡し、COMMIT_SETTINGS で公開する。
/// @note Undo へは渡さないので、公開後の候補は DISCARD_SETTINGS で捨てる。
/// @note 候補の検証は本番と同じため、必須参照の生存は書き込み時には求めない。
bool WriteManagedSettings(scene::ManagedScriptAdapter& adapter, std::string_view fieldsJson,
    const std::vector<std::string>& rebindReferences = {});

} // namespace fbzz::testkit
