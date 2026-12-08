/// @file    Blackboard.hpp
/// @brief   エージェントが「知っていること」を型付きで保持する共有データ領域。
/// @author  Hasegawa Jin
/// @date    2026-08-12

/// @note BT のノード同士は直接値を渡し合わない (木の形を変えると配線が壊れる)。Blackboard を介した間接的なやり取りにすることで、木の構造とデータの流れを独立に変更できる。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/AI/BehaviorTreeTypes.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::ai {

/// @brief 1 キーの定義。アセット側が持ち、ランタイムはこの配列の添字をキーとして使う。
struct BlackboardDef {
    std::string    name; ///< キー名。
    BlackboardType type = BlackboardType::Bool; ///< 値の型。

    bool          defaultBool    = false; ///< 既定値。type に応じて 1 つだけ意味を持つ。TOML へ素直に書き出すため variant は使わず、BTNodeDef と同じ平置き方式で揃える。
    int           defaultInt     = 0; ///< Int の既定値。
    float         defaultFloat   = 0.0f; ///< Float の既定値。
    math::Vector3 defaultVector3 = math::Vector3::ZERO; ///< Vector3 の既定値。
    std::string   defaultString; ///< String の既定値。

    bool reserved = false; ///< PerceptionSystem / BehaviorTreeSystem が自動で書き込む予約キーか。エディタは名前変更と削除を禁止する。
};

/// @brief 予約キーの固定添字。
/// @note PerceptionSystem がこれらを毎 tick 書くため、名前検索を挟むとエージェント数×キー数の文字列比較が毎フレーム走る。CompileBehaviorTree() が EnsureReservedBlackboardKeys() で先頭へ強制的に並べ、添字を固定する。
namespace bb {
inline constexpr BlackboardKey Self              = 0;
inline constexpr BlackboardKey TargetEntity      = 1;
inline constexpr BlackboardKey TargetPosition    = 2;
inline constexpr BlackboardKey LastKnownPosition = 3;
inline constexpr BlackboardKey HasTarget         = 4;
inline constexpr BlackboardKey HomePosition      = 5;
inline constexpr BlackboardKey Health01          = 6;
inline constexpr BlackboardKey Awareness         = 7;
inline constexpr BlackboardKey NoisePosition     = 8;
inline constexpr std::uint16_t ReservedCount     = 9;
} // namespace bb

/// @brief 予約キーの定義列を返す (name / type / reserved が埋まったもの)。
[[nodiscard]] FBZZ_ENGINE_API const std::vector<BlackboardDef>& ReservedBlackboardDefs();

class Blackboard {
public:
    /// @brief 定義列に合わせて領域を作り直し、全キーを既定値で初期化する。
    FBZZ_ENGINE_API void Reset(const std::vector<BlackboardDef>& defs);

    /// @name 書き込み
    /// @note 型が一致しない場合は false を返し値を書き換えない。型不一致はアセットとスクリプトが別々に編集された結果のオーサリングミスでありプログラムのバグではないため assert しない (`Docs/conventions/error_handling.md`)。
    /// @{
    FBZZ_ENGINE_API bool SetBool   (BlackboardKey key, bool value);
    FBZZ_ENGINE_API bool SetInt    (BlackboardKey key, int value);
    FBZZ_ENGINE_API bool SetFloat  (BlackboardKey key, float value);
    FBZZ_ENGINE_API bool SetVector3(BlackboardKey key, const math::Vector3& value);
    FBZZ_ENGINE_API bool SetEntity (BlackboardKey key, scene::EntityID value);
    FBZZ_ENGINE_API bool SetString (BlackboardKey key, std::string_view value);
    /// @}

    /// @name 読み出し
    /// @note 型不一致 / 範囲外なら false を返し、out を書き換えない。
    /// @{
    [[nodiscard]] FBZZ_ENGINE_API bool GetBool   (BlackboardKey key, bool& out) const;
    [[nodiscard]] FBZZ_ENGINE_API bool GetInt    (BlackboardKey key, int& out) const;
    [[nodiscard]] FBZZ_ENGINE_API bool GetFloat  (BlackboardKey key, float& out) const;
    [[nodiscard]] FBZZ_ENGINE_API bool GetVector3(BlackboardKey key, math::Vector3& out) const;
    [[nodiscard]] FBZZ_ENGINE_API bool GetEntity (BlackboardKey key, scene::EntityID& out) const;
    [[nodiscard]] FBZZ_ENGINE_API bool GetString (BlackboardKey key, std::string& out) const;
    /// @}

    /// @name 書き込み履歴
    /// @{
    /// @brief 最後に書かれた tick 番号。一度も書かれていなければ 0。
    /// @note 「最後にプレイヤーを見てから 5 秒経ったら警戒を解く」記憶の減衰は AI の頻出要件。各ノードが自前タイマーを持つ重複を避け Blackboard 側で書き込み時刻を持つ。
    [[nodiscard]] FBZZ_ENGINE_API std::uint32_t GetLastWriteTick(BlackboardKey key) const;
    /// @brief 最後に書かれた時刻 [s]。一度も書かれていなければ 0。
    [[nodiscard]] FBZZ_ENGINE_API float         GetLastWriteTime(BlackboardKey key) const;
    [[nodiscard]] FBZZ_ENGINE_API bool          IsSet(BlackboardKey key) const;
    /// @brief Reset、初回書き込み、値の変更を識別する世代。未初期化は 0。
    /// @note 同値の再書き込みは世代を変えず履歴だけ更新する。Reset でも世代を戻さない。
    /// @note float / Vector3 は通常の完全比較を使う。NaN は再書き込みでも変更とみなす。
    /// @note 時刻条件の再評価には定期 tick または明示的な評価要求を併用する。
    [[nodiscard]] std::uint64_t GetRevision() const { return m_revision; }
    /// @}

    /// @brief 現在の tick 番号と経過時刻を設定する。書き込み履歴の基準になる。
    /// @note 「5 秒以内に更新された値か」は tickRate が可変で tick 数から秒を復元できないため、時刻も System から渡す。
    void SetTick(std::uint32_t tick) { m_tick = tick; }
    /// @brief 現在の時刻を設定する。値の書き込み時刻の記録に使う。
    /// @param[in] seconds 時刻 [s]。
    void SetTime(float seconds) { m_time = seconds; }
    /// @brief 現在のティック番号を返す。
    [[nodiscard]] std::uint32_t GetTick() const { return m_tick; }
    /// @brief 現在の時刻 [s] を返す。
    [[nodiscard]] float         GetTime() const { return m_time; }

    /// @brief キーの数を返す。
    [[nodiscard]] std::size_t Size() const { return m_entries.size(); }
    /// @brief キーの値の型を返す。
    /// @param[in] key 対象のキー。
    [[nodiscard]] FBZZ_ENGINE_API BlackboardType TypeOf(BlackboardKey key) const;

private:
    struct Entry {
        BlackboardType type = BlackboardType::Bool; ///< 値の型。
        bool           written = false; ///< 一度でも書き込まれたか。
        std::uint32_t  lastWriteTick = 0; ///< 最後に書き込んだ tick。
        float          lastWriteTime = 0.0f; ///< 最後に書き込んだ時刻 [s]。

        bool            b = false; ///< Bool の値。
        int             i = 0; ///< Int の値。
        float           f = 0.0f; ///< Float の値。
        math::Vector3   v = math::Vector3::ZERO; ///< Vector3 の値。
        scene::EntityID e = scene::EntityID::INVALID; ///< Entity の値。
        std::string     s; ///< String の値。
    };

    /// @brief 型が一致する Entry を返す。書き込み記録はまだ更新しない。
    /// @return 不一致なら nullptr。
    FBZZ_ENGINE_API Entry* Acquire(BlackboardKey key, BlackboardType expected);
    FBZZ_ENGINE_API void RecordWrite(Entry& entry, bool valueChanged);
    FBZZ_ENGINE_API void AdvanceRevision();
    [[nodiscard]] FBZZ_ENGINE_API const Entry* Peek(BlackboardKey key, BlackboardType expected) const;

    std::vector<Entry> m_entries; ///< キー添字で引く値の表。
    std::uint32_t      m_tick = 0; ///< 現在の tick。
    float              m_time = 0.0f; ///< 現在の時刻 [s]。
    std::uint64_t      m_revision = 0; ///< 書き込みのたびに増える版番号。変化の検出に使う。
};

} // namespace fbzz::ai
