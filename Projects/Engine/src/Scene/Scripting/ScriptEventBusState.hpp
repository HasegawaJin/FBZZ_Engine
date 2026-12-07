/// @file    ScriptEventBusState.hpp
/// @brief   スクリプト間イベントバスの購読表・ID 払い出し・配信深さを 1 つのオブジェクトにまとめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ScriptEventBus の static 関数は「現在の ScriptEventBusState」へ転送する薄い入口で、状態そのものはここに置く。
/// @note 既定ではプロセスに 1 つの既定インスタンスが現在になる。テストは ScopedScriptEventBusState で独立した状態に切り替えられる。
/// @note 購読は登録時の状態にだけ属する。状態を差し替えている間は、差し替え前の状態の購読は配信も解除もされない。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/Scripting/ScriptEvent.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::scene::script_event_detail {

/// @brief 購読 1 件。
struct Subscription {
    uint64_t id = 0;                                     ///< 購読の識別子。Clear 後も再利用しない
    Script* owner = nullptr;                             ///< 購読した Script。nullptr なら自動解除されない
    std::shared_ptr<ScriptEventBus::RawHandler> handler; ///< 購読と進行中の配信が同じ callback を所有し、再確保や解除で状態を複製・破棄しない
    bool canceled = false;                               ///< 解除済み。実体は配信が抜けたときに取り除く
};

/// @brief ScriptEventBus が保持する全ての可変状態。
struct ScriptEventBusState final {
    /// @note チャンネル名 → 購読リスト。
    /// @note 配信はフレームごとに走る一方、購読/解除は開始時と破棄時に偏るため、連続領域を順に舐める
    /// @note 配信コストを優先し、解除は canceled フラグ + 後片付けで行う。
    std::unordered_map<std::string, std::vector<Subscription>> channels; ///< チャンネルごとの購読リスト
    uint64_t nextId = 1;   ///< 次に払い出す購読の識別子。0 は使い切りを表す
    int publishDepth = 0;  ///< 配信中は購読の物理削除を遅延し、ネストした Publish の深さを保持する
};

/// @brief 現在の ScriptEventBusState を返す。
/// @return SetCurrentScriptEventBusState で差し替えていなければプロセス既定のインスタンス。
FBZZ_ENGINE_API ScriptEventBusState& CurrentScriptEventBusState();

/// @brief 現在の ScriptEventBusState を差し替える。
/// @param[in] state 新しく現在にする状態。nullptr ならプロセス既定のインスタンスへ戻す。
/// @return 差し替え前の状態。
FBZZ_ENGINE_API ScriptEventBusState* SetCurrentScriptEventBusState(ScriptEventBusState* state);

/// @brief スコープの間だけ現在の ScriptEventBusState を差し替える。テストで状態を独立させる用途。
class ScopedScriptEventBusState final {
public:
    explicit ScopedScriptEventBusState(ScriptEventBusState& state) : m_previous(SetCurrentScriptEventBusState(&state)) {}
    ~ScopedScriptEventBusState() { SetCurrentScriptEventBusState(m_previous); }
    ScopedScriptEventBusState(const ScopedScriptEventBusState&) = delete;
    ScopedScriptEventBusState& operator=(const ScopedScriptEventBusState&) = delete;

private:
    ScriptEventBusState* m_previous = nullptr; ///< 差し替え前の現在状態
};

} // namespace fbzz::scene::script_event_detail
