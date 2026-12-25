/// @file    EditorOperator.hpp
/// @brief   エディターの「操作」を第一級オブジェクトとして表す型と、その登録簿。
/// @author  Hasegawa Jin
/// @date    2026-08-22
///
/// @note 同じ操作がメニュー・ホットキー・コマンドパレット・AI バスの 4 箇所へ独立して書かれ、特に「実行可能条件」が面ごとに別々の式になっていた (New Scene はメニューだけが Prefab 編集中を禁じ、Ctrl+N とパレットは素通りしていた)。操作の実体・条件・表示名・引数を 1 箇所へ集め、4 つの面を「登録簿を読んで描く / 呼ぶ」だけの投影にする。
/// @see Docs/design/editor-operator-model.md
#pragma once

#include <Editor/Op/OpData.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace fbzz::editor {

struct EditorContext;

/// @note Step 1 で登録する操作 (New Scene / Undo / Play 等) はすべて引数を持たないが、後から引数概念を足すと既に 4 面へ配線した呼び出し規約を全部書き直すことになるため型だけ最初から用意する。
enum class OpParamType {
    Bool,
    Int,
    Float,
    String,
    Vec3,
    /// GameObject.instanceId (UUID 文字列)。EntityID ではなく instanceId を使うのは、
    /// リネームや再ロードを跨いでも同じ対象を指せる安定 ID がこちらだから。
    NodeId,
    Data,
};

using OpValue = std::variant<std::monostate, bool, int, float, std::string, math::Vector3, OpData>;

struct OpParam {
    std::string name;
    OpParamType type = OpParamType::String;
    std::string desc;
    bool        required = true;
    OpValue     defaultValue;   ///< required == false のときに使う既定値

    /// 取りうる値がこれだけに限られる文字列引数の宣言 (空なら制約なし)。
    /// @note これが無いと legal な値は desc の文章にしか書けず、AI は綴りを推測するしかない (実際 render.set_view_mode は exec 内で 4 つの文字列と比較し独自のエラー文を返していた)。宣言にすれば op.list が候補をそのまま返し、検問はレジストリ 1 箇所で済む。
    std::vector<std::string> enumValues;

    /// 数値引数の許容範囲 (hasRange == false なら制約なし)。
    /// @note 範囲外を各 exec が個別にクランプすると「受理されたのに指定値と違う」黙った食い違いになるため、宣言しておき入口で BAD_ARG として弾く。
    bool  hasRange = false;
    float minValue = 0.0f;
    float maxValue = 0.0f;
};

/// 実行時に渡される引数の入れ物。
/// @note JSON へ直接依存させない。AI バス側 (Editor/Ai/Serialization/Json.hpp) は Op を知っていてよいが、Op が AI 層を知ると AI を外した構成でエディターが組めなくなる。
class OpArgs {
public:
    void Set(std::string name, OpValue value) { m_values[std::move(name)] = std::move(value); }
    [[nodiscard]] bool Has(std::string_view name) const;

    /// 見つからない / 型が違う場合は fallback を返す (呼び出し側で毎回 has 判定を書かせない)。
    [[nodiscard]] bool          GetBool  (std::string_view name, bool fallback = false) const;
    [[nodiscard]] int           GetInt   (std::string_view name, int fallback = 0) const;
    [[nodiscard]] float         GetFloat (std::string_view name, float fallback = 0.0f) const;
    [[nodiscard]] std::string   GetString(std::string_view name, std::string fallback = {}) const;
    [[nodiscard]] math::Vector3 GetVec3  (std::string_view name, math::Vector3 fallback = {}) const;
    [[nodiscard]] const OpData* GetData(std::string_view name) const;

    [[nodiscard]] bool Empty() const { return m_values.empty(); }

private:
    [[nodiscard]] const OpValue* Find(std::string_view name) const;

    std::unordered_map<std::string, OpValue> m_values;
};

/// @note Save や Play を Undo 履歴へ載せると「Undo でファイル保存が巻き戻る」事故になるため Action と Mutation を分ける。現行の AI バスが scene_open / scene_save / build_run を個別の但し書きで Undo 対象外にしていたのと同じ線引きを型に持たせる。
enum class OpKind {
    Query,      ///< 状態を読むだけ。AI の read 権限で許可される
    Action,     ///< エディター UI 状態やファイル I/O を変える。Undo には載らない
    Mutation,   ///< シーンの中身を変える。Undo 必須
};

/// @note EditorApp そのものは渡さない。渡すと Op 層が EditorApp の全公開面へ依存し、循環と「何でもできる引数」になる。EditorApp 固有の処理が要る操作は登録時のラムダが this を捕捉する (ホットキー登録が既に取っている形と同じ)。
/// @brief 呼び出し元はホストが指定し、シリアライズされた Operator 引数からは決まらない。
enum class OpInvocationSource { INTERACTIVE, AUTOMATION };

/// @brief 操作の完了に選択ダイアログや確認が必要になる条件。
enum class OpDialog { UNSPECIFIED, NONE, POSSIBLE, REQUIRED };

struct OpContext {
    EditorContext& ctx;
    UndoStack&     undo;
    OpInvocationSource source = OpInvocationSource::INTERACTIVE;
};

/// @brief 履歴に出す名前。自動実行 (AI) のときだけ "AI: " を付け、editor.undoHistory で経路を見分けられるようにする。
/// @note Undo 可能な Operator はすべてここを通す。接頭辞の書式を領域ごとに持たない。
[[nodiscard]] inline std::string HistoryLabel(const OpContext& context, std::string_view label)
{
    return context.source == OpInvocationSource::AUTOMATION ? "AI: " + std::string(label) : std::string(label);
}

struct OpResult {
    bool        ok = true;
    std::string errorCode;   ///< "NO_SCENE" 等。AI へはこの文字列がそのまま渡る
    std::string message;

    /// 非 null ならレジストリが UndoStack へ積む。
    /// @note Undo の積み忘れを各操作の実装ではなくレジストリ 1 箇所で検問できるようにする。
    /// @see Docs/design/editor-operator-model.md §3.3
    std::unique_ptr<ICommand> command;

    /// command が既に適用済みか。false なら呼び出し側 (レジストリの Invoke か AI バスの builder) が UndoStack::Execute で適用する。
    /// @note 従来の Operator は編集を適用してから command を返し、レジストリが Push で履歴へ載せていた。AI バスは transaction で複数の編集を 1 つの履歴にまとめる (適用前の command を束ねる) ため、適用前の command を返せる口が要る。EditorOperator::deferredApply を宣言した操作だけが false を返す。
    bool commandApplied = true;

    /// 「成功したが何も変わらなかった」。履歴へ残すものが無いのが正常な状態。
    /// @note これが無いと、同じ名前でリネームしたような正当な no-op まで「Mutation なのに Undo を残していない」として検問に引っかかる。失敗 (ok=false) にして黙らせるのは呼び出し側から見て嘘になる。
    bool noChange = false;

    /// 操作が返す構造化データ。Query はここへ読み取り結果を載せる。
    /// @note Query 以外も使ってよい。node.create のように「作った対象の id」を返せないと、AI は直後に scene_find で探し直すことになり名前が重複していると別のノードを掴む。
    OpData data;

    static OpResult Ok() { return {}; }
    static OpResult Data(OpData value)
    {
        OpResult r;
        r.data = std::move(value);
        return r;
    }
    static OpResult Err(std::string code, std::string msg)
    {
        OpResult r;
        r.ok        = false;
        r.errorCode = std::move(code);
        r.message   = std::move(msg);
        return r;
    }
};

/// 実行可能条件。文脈と**引数の両方**を見る。
/// @note 対象を引数で指定する呼び出し (AI) と文脈から暗黙に決まる呼び出し (メニュー・パレット・ホットキー) があり、文脈しか見られないと引数付きの正当な要求を弾き、シーン有無だけでは「押せるのに何も起きない」が残るため両方を見せる。
using OpPoll = std::function<bool(const OpContext&, const OpArgs&)>;
using OpExec = std::function<OpResult(OpContext&, const OpArgs&)>;

/// トグル操作の現在状態 (メニューのチェックマークになる値)。null なら状態を持たない操作。
/// @note 移行前は Debug メニューがフラグを直接指し、同じフラグを切り替える operator が別経路で存在したため、表示と operator の条件が食い違いうる上 AI からは今どちらか読む手段が無かった。状態を宣言にすれば、メニューのチェックと op.list の checked が同じ式から出る。
/// @note 排他選択の操作 (render.set_view_mode の 4 つ) は「今どれが選ばれているか」が引数ごとに変わるため、poll と同じ (context, args) を渡す。
using OpCheck = std::function<bool(const OpContext&, const OpArgs&)>;

struct EditorOperator {
    /// 安定識別子 ("scene.new")。表示名を変えても変わらない。
    /// @note キーバインドの保存・AI からの呼び出し・マクロ記録の鍵になる。HotkeyManager::Rebind が表示名で対象を引いていたため、ラベルを変えると保存済みリバインドが行方不明になっていた。
    std::string id;
    std::string label;      ///< UI 表示名 ("New Scene")
    std::string category;   ///< メニュー / パレットの分類 ("File")
    std::string desc;       ///< 1 行説明。ツールチップと AI が共有する
    std::string caution;    ///< 「実行すると失われるもの」。AI の事故防止に使う

    std::vector<OpParam> params;
    OpKind      kind = OpKind::Action;
    /// Mutation のとき履歴へ出る名前。実際の文言はコマンド自身が持つので、
    /// ここは AI とドキュメントが実行前に「何が履歴へ残るか」を知るための宣言。
    std::string undoLabel;

    /// true なら exec は編集を適用せず、適用前の command を OpResult::command に載せて返す (commandApplied = false)。
    /// @note OperatorRegistry::Build (AI バスの transaction・dryRun) を受けられる条件。exec が適用済みの編集を返す操作に Build を許すと、dryRun が実際に書き換えてしまう。
    bool deferredApply = false;

    OpPoll  poll;      ///< null なら常に実行可能
    OpCheck checked;   ///< null なら状態を持たない (トグルではない) 操作
    OpExec  exec;
    OpDialog dialog = OpDialog::UNSPECIFIED;
};

/// 宣言された制約 (required / enumValues / range) を検証する。
/// @param[in] op 引数の宣言を持つ操作。
/// @param[in] args 検証する引数。
/// @param[in] checkRequired false なら必須引数の有無を見ない (実行時に文脈から補われる引数を持つ操作の、部分的な引数集合を検証するとき)。
/// @note AI バスは実行前 (dryRun) にも同じ判定を返す必要があり、別式にすると「dry-run では通ったのに実行すると BAD_ARG」が起きるため公開する。
[[nodiscard]] OpResult ValidateArgs(const EditorOperator& op, const OpArgs& args, bool checkRequired = true);

/// 操作の引数宣言から名前で 1 つ引く。
/// @param[in] op 引数の宣言を持つ操作。
/// @param[in] name 引数名。
/// @return 宣言が無ければ nullptr。
[[nodiscard]] const OpParam* FindOpParam(const EditorOperator& op, std::string_view name);

/// 宣言された型に従って 1 つの値を検査し、OpArgs へ入れる。
/// @param[in] param 引数の宣言。
/// @param[in] value 入れる値。Int の宣言には Int、Float の宣言には Int か Float、Vec3 の宣言には Vec3 の OpData だけを受ける。
/// @param[in,out] out 検査を通った値を param.name で追加する先。失敗時は変更しない。
/// @param[out] error 失敗の理由。成功時は変更しない。
/// @return 型が合い、数値が有限で範囲に収まれば true。
/// @note JSON の wire 形式 (OperatorBridge) とレシピ等の OpData の値が、同じ型検査を通るようにここへ 1 つだけ置く。範囲・列挙は ValidateArgs が見る。
[[nodiscard]] bool ReadOpArg(const OpParam& param, const OpData& value, OpArgs& out, std::string& error);

class OperatorRegistry {
public:
    /// 同じ id が既にあれば置き換える。
    /// @note ホットリロードや再初期化で二重登録されたとき、静かに 2 回実行される方が危険なため。
    void Register(EditorOperator op);

    [[nodiscard]] const EditorOperator* Find(std::string_view id) const;
    [[nodiscard]] const std::vector<EditorOperator>& All() const { return m_operators; }

    /// poll を評価する。id が無い場合は false (存在しない操作は実行できない)。
    /// args は poll へそのまま渡す (引数付きの呼び出しと引数なしの呼び出しで
    /// 実行可否が変わる操作があるため)。
    [[nodiscard]] bool CanInvoke(std::string_view id, const OpContext& context,
                                 const OpArgs& args = {}) const;

    /// 実行する。poll を満たさない場合は exec を呼ばずに拒否する。
    /// @note 条件判定を exec の先頭へ書くと UI 側が「押せるのに何も起きない」を作れてしまうため、判定は必ず poll に置き入口で 1 度だけ評価する。
    OpResult Invoke(std::string_view id, OpContext& context, const OpArgs& args = {});

    /// 検問 (Play 中の変更禁止・引数・poll) を通して exec を呼び、未適用の command を履歴へ積まずに返す。
    /// @param[in] id deferredApply を宣言した操作の ID。
    /// @param[in,out] context 実行文脈。
    /// @param[in] args 引数。
    /// @return 成功時の command は未適用 (commandApplied == false)。deferredApply でない操作は exec を呼ばずに UNSUPPORTED を返す。
    /// @note AI バスの Undo 可能な Command は、この結果の command を transaction へ束ねるか dryRun で捨てる。適用と履歴は呼び出し側が持つ。
    [[nodiscard]] OpResult Build(std::string_view id, OpContext& context, const OpArgs& args = {}) const;

    void Clear() { m_operators.clear(); }

private:
    /// 検問 (Play 中の変更禁止・引数・poll) を通して exec を呼ぶ。履歴への記録は呼び出し側が行う。
    [[nodiscard]] OpResult Run(const EditorOperator& op, OpContext& context, const OpArgs& args) const;

    std::vector<EditorOperator> m_operators;
};

/// @note パネルは EditorApp を知らず EditorContext だけを受け取る。レジストリと UndoStack はどちらも EditorContext から辿れるため、OpContext の組み立てをここへ 1 つ置けば、どのパネルからでも「メニューやホットキーが呼ぶのと同じ実体」を呼べる (無いとパネルはヘルパー関数を直接叩き続け poll による一元化から外れる)。
/// レジストリまたは UndoStack が未結線なら CanInvokeOperator は false、
/// InvokeOperator は NO_REGISTRY を返す (EditorApp::Init の途中でも落ちない)。
[[nodiscard]] bool CanInvokeOperator(EditorContext& ctx, std::string_view id,
                                     const OpArgs& args = {});
/// @note 結果を捨てると、失敗したことが誰にも伝わらない。画面の操作で結果を使わないときは RunOperator (Editor/UI/OperatorFeedback.hpp) を呼ぶ。
[[nodiscard]] OpResult InvokeOperator(EditorContext& ctx, std::string_view id, const OpArgs& args = {});

} // namespace fbzz::editor
