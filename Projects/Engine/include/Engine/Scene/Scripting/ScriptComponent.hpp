/// @file    ScriptComponent.hpp
/// @brief   GameObject に紐付く Script インスタンス群の所有者。
/// @author  Hasegawa Jin
/// @date    2026-05-21
///
/// @note std::unique_ptr の配列で複数 Script を保持し、owner を注入する。
/// @note 実行順とライフサイクル呼び出しは ScriptSystem が担う。
#pragma once

#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Util/Types/Uuid.hpp>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::scene {

/// @brief 保存された Script の型名とフィールド値。managed catalog が未ロードでも内容を失わないために保持する。
struct SerializedScriptData {
    std::string type; ///< 保存された Script の型名。
    std::string fieldsToml; ///< 実体化や再読み込みに渡すフィールド値の TOML。
    bool enabled = true; ///< 保存した Script の有効状態。
    std::string savedScriptId; ///< 同じ GameObject 上で保存済み Script 個体を識別する ID。
};

/// @brief GameObject に取り付けた Script 1 つ分。実体・保存形・生存状態を持つ。
struct ScriptEntry {
    /// @brief 空のエントリーを作る。
    ScriptEntry() = default;
    /// @brief コピーは禁止する。Script の実体が一意でなくなるため。
    ScriptEntry(const ScriptEntry&) = delete;
    /// @brief コピー代入は禁止する。Script の実体が一意でなくなるため。
    ScriptEntry& operator=(const ScriptEntry&) = delete;
    /// @brief 実体と状態を引き取る。
    ScriptEntry(ScriptEntry&&) noexcept = default;
    /// @brief 実体と状態を引き取る。
    ScriptEntry& operator=(ScriptEntry&&) noexcept = default;

    std::string inspectionId = util::GenerateUUID(); ///< 保存しない。vector の移動では保持し、削除・複製・Scene 復元で再発行する。
    std::string savedScriptId = util::GenerateUUID(); ///< owner GUID と組み合わせる保存 ID。複製先 owner と保存・Undo・Play 復元でも保持する。
    std::unique_ptr<Script> script; ///< このエントリーに対応する Script の実体を所有する。
    std::unique_ptr<SerializedScriptData> serialized; ///< managed catalog が未ロードのときも `.fbzz` 内の Script 情報を失わないよう、元の type/fields を保持する。
    bool m_awoken = false; ///< この実体の Awake を呼び出したか。
    bool m_started = false; ///< この実体の Start を呼び出したか。
    bool m_lifecyclePlayMode = false; ///< OnAwake を通したとき Play 中だったか (managed ExecuteAlways 用)。Play の開始・停止では Script インスタンスが作り直されないため編集中に立てた m_awoken/m_started がそのまま残り OnStart が呼ばれなくなる。初期化したモードを覚えておき、食い違ったら張り直す。
    bool m_pendingRemoval = false; ///< callback 中に個体を解放せず、Cleanup の安全点まで enabled=false のまま保持する。
};

/// @brief GameObject 1 つの Script をまとめて持つコンポーネント。
struct ScriptComponent {
    /// @brief 空のコンポーネントを作る。
    ScriptComponent() = default;
    /// @brief コピーは禁止する。複製は Scene の複製関数を使う。
    ScriptComponent(const ScriptComponent&) = delete;
    /// @brief コピー代入は禁止する。複製は Scene の複製関数を使う。
    ScriptComponent& operator=(const ScriptComponent&) = delete;
    /// @brief Script の所有を引き取る。
    ScriptComponent(ScriptComponent&&) noexcept = default;
    /// @brief Script の所有を引き取る。
    ScriptComponent& operator=(ScriptComponent&&) noexcept = default;

    std::vector<ScriptEntry> scripts; ///< 1 GameObject に複数 Script をアタッチするための実体配列。ComponentArray は型ごとに 1 Component の dense 配列なので ScriptComponent 内部で多重化する。
};

} // namespace fbzz::scene
