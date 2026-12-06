/// @file    SceneScriptCodec.hpp
/// @brief   シーンの保存形式から Script コンポーネントを復元し、保存形式の検証と初期化を行うコーデック。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <string>
#include <toml++/toml.hpp>
#include <unordered_map>
#include <vector>

namespace fbzz::scene {

class Scene;
class GameObject;
class Script;

namespace scene_codec {

/// @brief ReadSavedScriptComponents に渡す、読込経路ごとの設定。
struct ScriptRestoreOptions {
    const char* logSource; ///< 診断ログに出す呼び出し元の名前。
    bool passive = false; ///< true のとき Script の実体を作らず、保存値だけを保持する。
    std::vector<std::string>* unresolvedTypes = nullptr; ///< 非 null のとき、未登録の型名をここへ集める。
};

/// @note 全 owner を構築前に検査し、重複 ID で append の既存 Scene や user constructor を変更しない。
bool ValidateSavedScriptIds(const toml::array& objects);

/// @brief 保存データ saved と fields の内容 fieldsTbl から、保存形式の Script 1 件分のテーブルを作る。
toml::table MakeScriptEntryTable(const SerializedScriptData& saved, toml::table fieldsTbl);

/// @note 先に保存データを保持する。型が未登録、設定が不正、または passive の場合も保存値は失われない。
void ReadSavedScriptComponents(Scene& scene, GameObject& owner, const toml::table& object,
                               std::vector<Script*>& pending, const ScriptRestoreOptions& options);

/// @brief 読込済みの全 Script へ、所属する Scene と GameObject の文脈を結び直す。
void RebindScriptContexts(Scene& scene);

/// @note 所有先の登録 → 保存参照の接続 → 検証とコールバック。後から生成した Script も最初のコールバックから参照できる。
void FinalizeDeserializedScripts(const std::vector<Script*>& scripts, void (*pump)() = nullptr);

/// @brief 保存する全 Script の内容を、外部資産の書き出しより前にまとめて取得して保持する。
/// @note 取得中に GameObject や Script の集合が変わったら失敗にする。途中で失敗しても、旧設定やディスクは変更しない。
/// @note 各関数は失敗時に false を返し、理由を diagnostic へ書く。
class ScriptSaveSnapshots {
public:
    /// @param[in] objects 保存対象の個体。ScriptSaveSnapshots より長く生きていること。
    /// @param[in] subtree objects が部分木の指定か。false のときは Scene 全体（実行時生成物を除く）と照合する。
    ScriptSaveSnapshots(Scene& scene, const std::vector<EntityID>& objects, bool subtree);

    /// @brief 各個体の Script の識別子を検査して登録する。保存 ID が不正・重複・不一致なら失敗。
    bool Collect(std::string& diagnostic);

    /// @brief 登録した全 Script の保存内容を取得する。passiveClone のときは Script のコールバックと保存用キャッシュの更新を行わない。
    bool Capture(bool passiveClone, std::string& diagnostic);

    /// @brief go の ScriptComponents を取得済みの内容から goTbl へ書く。go が登録時と食い違えば失敗。
    bool WriteScriptComponents(GameObject& go, toml::table& goTbl, std::string& diagnostic);

    /// @brief 集合が変わっていないことを確かめ、passiveClone でなければ取得した内容を各 Script の保存用キャッシュへ反映する。
    bool Commit(bool passiveClone, std::string& diagnostic);

private:
    /// @brief 1 個の Script について、登録時の持ち主・識別子と、取得した保存内容。
    struct ScriptSnapshot {
        EntityID owner; ///< 持ち主の GameObject。
        std::string ownerGuid; ///< 持ち主の instanceId。
        std::string entryId; ///< ScriptEntry の inspectionId。
        std::string savedScriptId; ///< 保存 ID。
        Script* expected = nullptr; ///< 登録時の Script 実体。実体のない保存だけの Script では null。
        toml::table fields; ///< Reflect で書き出したフィールド。
        SerializedScriptData saved; ///< 保存する型名・有効状態・フィールド文字列。
    };

    ScriptEntry* ResolveEntry(const ScriptSnapshot& snapshot) const;
    bool CollectionUnchanged() const;
    static bool ReportChangedCollection(std::string& diagnostic);

    Scene& m_scene; ///< 保存対象の Scene。
    const std::vector<EntityID>& m_objects; ///< 保存対象の個体。
    bool m_subtree; ///< m_objects が部分木の指定か。
    std::unordered_map<std::string, ScriptSnapshot> m_snapshots; ///< inspectionId から引く取得結果。
    std::vector<std::string> m_order; ///< m_snapshots を取得する順番。
    std::unordered_map<std::string, EntityID> m_identities; ///< instanceId から引く登録時の個体。
};

} // namespace scene_codec
} // namespace fbzz::scene
