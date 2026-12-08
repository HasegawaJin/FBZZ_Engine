/// @file    ManagedReloadTransaction.hpp
/// @brief   マネージドスクリプトの世代交換 (Reload) を段階ごとの関数として持つ取引。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::scene {

class GameObject;

/// @brief Edit/Play 中のスクリプト世代を、候補の準備が全件成功したときだけ切り替える取引。
/// @note 段階は Run に並べた順に進む。確定 (PublishCandidate) より前の失敗は RollBack が候補を捨て、旧世代と旧個体は変更しない。
///       Editor のメインスレッドだけが使う。ManagedScriptRuntime の private 実装として、同じ作業の間だけ生存する。
class ManagedScriptRuntime::ReloadTransaction {
public:
    /// @param[in,out] runtime 世代交換の対象。
    /// @param[in,out] scene 個体を差し替える Scene。
    /// @param[in] internalMode 内部用 (cs-internal) として候補を読み込むか。
    ReloadTransaction(ManagedScriptRuntime& runtime, Scene& scene, bool internalMode);

    /// @brief 世代交換を最後まで実行する。
    /// @param[in] gameAssemblyPath 候補のゲームアセンブリ。
    /// @return 確定できたら true。false のとき旧世代と旧個体は未変更。
    bool Run(const std::filesystem::path& gameAssemblyPath);

private:
    /// @brief Scene の 1 つの Script 欄について、確定までに必要な準備結果。
    struct PreparedEntry {
        EntityID entity{}; ///< 持ち主の Entity。
        std::string inspectionId; ///< 欄の識別。利用者の callback で配列が伸びても欄を引き直せるよう、ポインターの代わりに持つ。
        std::string savedScriptId; ///< 欄の保存 ID。
        ManagedScriptAdapter* existing = nullptr; ///< 置き換え前の個体。新規の欄は nullptr。
        std::unique_ptr<ManagedScriptAdapter> candidate; ///< 新世代で作った候補の個体。型が消えた欄は nullptr。
        std::unique_ptr<SerializedScriptData> missing; ///< 新世代に型が無いとき、欄へ戻す保存データ。
        std::unique_ptr<SerializedScriptData> saved; ///< 旧個体の現在値を書き出した保存データ。確定後に欄へ戻す。
        std::string reloadState; ///< Host が旧個体から取り出した reload 用の状態。
    };

    /// @brief 取引の前提として、callback の途中でないことを確認する。
    bool RequireIdleBoundary();
    /// @brief Scene 内の保存 ID が妥当で、重複せず、既存の個体と一致することを確認する。
    bool ValidateSavedScriptIds();
    /// @brief 候補アセンブリを読み込み、型カタログを候補として保持する。
    bool LoadCandidateAssembly(const std::filesystem::path& gameAssemblyPath);
    /// @brief Scene 内の managed Script 欄すべてについて、候補の個体を作って設定値を復元する。
    bool PrepareEntries();
    /// @brief 1 つの Script 欄を準備する。managed でない欄は何もせず true を返す。
    bool PrepareEntry(EntityID entity, GameObject& object, ScriptEntry& entry);
    /// @brief 旧個体の型キーが新世代に無いとき、旧名 (cs-internal:) から新しい型キーを探す。
    [[nodiscard]] std::string ResolveCandidateType(const std::string& key) const;
    /// @brief 旧個体の現在値・reload 状態・保存データを取り出す。
    /// @param[out] fields 旧個体の現在値。
    bool CaptureExisting(PreparedEntry& item, const ScriptEntry& entry, const std::string& type, std::vector<ManagedFieldValue>& fields);
    /// @brief 新世代で候補の個体を作り、型情報を設定して Scene の文脈へ接続する。作った候補は m_prepared へ移す。
    bool CreateCandidate(PreparedEntry& item, ScriptEntry& entry, GameObject& object, const std::string& type);
    /// @brief 候補の初期化、保存値の読み出し、設定値の復元を行う。
    /// @note 旧個体がある欄は旧個体の現在値を使い、旧個体が知らない (新世代で増えた) 設定欄だけを保存値から読む。
    bool RestoreCandidateFields(const PreparedEntry& item, const ScriptEntry& entry, std::vector<ManagedFieldValue>& fields);
    /// @brief 全候補が出そろった後に、reload 状態の復元・参照の解決・AfterDeserialize を行う。
    bool RestoreCandidateState();
    /// @brief 準備中に利用者の callback が欄を消していないことを確認する。
    bool VerifyTargets();
    /// @brief 候補を新しい世代として確定する。ここから先は失敗しない。
    bool PublishCandidate();
    /// @brief 確定した世代へ、旧個体の差し替え・新個体の登録・型が消えた欄の退避を行う。
    void CommitEntries();
    /// @brief 旧個体を新世代へ載せ替える。欄が消えていたら false。
    bool ReplaceExistingInstance(PreparedEntry& item, ScriptEntry*& entry);
    /// @brief Play 中の旧個体へ AfterReload と Connect を通知する。
    void NotifyReloaded();
    /// @brief 旧世代を退役する。参照する個体が残る間は退役を遅らせる。
    void RetireOldGeneration();
    /// @brief 準備した候補の個体を解放し、候補の世代を退役する。診断文は失敗理由のまま残す。
    void RollBack();
    /// @brief 準備結果に対応する欄を、いまの Scene から引き直す。
    [[nodiscard]] ScriptEntry* ResolveEntry(const PreparedEntry& item) const;

    ManagedScriptRuntime& m_runtime; ///< 世代交換の対象。
    Impl& m_impl; ///< 対象の非公開状態。
    Scene& m_scene; ///< 個体を差し替える Scene。
    bool m_internalMode; ///< 内部用 (cs-internal) として読み込むか。
    bool m_inPlay; ///< 取引の開始時に Play 中だったか。
    uint64_t m_generation = 0; ///< 候補の世代。
    uint64_t m_oldGeneration = 0; ///< 確定前に有効だった世代。
    std::vector<std::string> m_types; ///< 候補が宣言する型キー。
    std::vector<PreparedEntry> m_prepared; ///< 準備した欄。
};

}
