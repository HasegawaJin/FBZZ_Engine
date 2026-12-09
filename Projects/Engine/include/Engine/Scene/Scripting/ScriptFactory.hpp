/// @file    ScriptFactory.hpp
/// @brief   スクリプト型名から生成関数を引くレジストリ。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note SceneSerializer が保存名から Script を復元する。未登録型は生成失敗として扱う。
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Scene/Scripting/Script.hpp>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::scene {

/// @brief Script の型名から実体を作る登録表。管理された (C#) Script の catalog と移行用 alias を保持する。
/// @note スレッド制約: 登録と生成は Scene を操作するスレッドで行う。
class ScriptFactory {
public:
    using IdentityFactory = std::function<std::unique_ptr<Script>(const std::string& savedScriptId)>;

    /// @note ManagedScriptRuntime の catalog だけを登録する。
    FBZZ_ENGINE_API static bool RegisterManaged(const std::string& typeName, IdentityFactory factory);
    /// @note managed binding より前に保存 ID を渡す。新規追加以外は既存 ID を明示する。
    FBZZ_ENGINE_API static std::unique_ptr<Script> Create(const std::string& typeName, const std::string& savedScriptId);
    /// @brief 型名または alias の生成関数が登録済みか調べる。
    /// @note factory は呼ばず、Clone の typed-field schema preflight に使う。
    [[nodiscard]] FBZZ_ENGINE_API static bool CanCreate(std::string_view typeName);
    /// @brief 保存 ID の形式が正しいか調べる。
    /// @param[in] savedScriptId 調べる保存 ID。
    [[nodiscard]] FBZZ_ENGINE_API static bool IsValidSavedScriptId(std::string_view savedScriptId);
    /// @brief 登録済みの型名を返す。
    /// @return 登録順に依らない型名の一覧。
    FBZZ_ENGINE_API static std::vector<std::string> RegisteredTypeNames();
    /// @brief 型の表示名を設定する。
    /// @param[in] typeName 登録済みの型名。
    /// @param[in] displayName 表示名。
    /// @return 型が登録済みで設定できたら true。
    FBZZ_ENGINE_API static bool SetDisplayName(const std::string& typeName, std::string displayName);
    /// @brief 型の表示名を返す。
    /// @param[in] typeName 型名。
    /// @return 設定済みの表示名。無ければ型名から決めた名前。
    [[nodiscard]] FBZZ_ENGINE_API static std::string DisplayName(const std::string& typeName);
    /// @return 完全名または単純名の一致が一件だけなら保存キーを返す。曖昧/未登録は false。
    FBZZ_ENGINE_API static bool ResolveTypeName(std::string_view name, std::string& typeKey);
    /// @note 移行 alias は catalog へ列挙せず、登録済み型だけを指す。
    FBZZ_ENGINE_API static bool RegisterAlias(const std::string& alias, const std::string& typeKey);

    /// @brief 管理された (C#) Script の登録をすべて解除する。
    FBZZ_ENGINE_API static void UnregisterManaged();
};

} // namespace fbzz::scene
