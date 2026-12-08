/// @file    FluidDocument.hpp
/// @brief   Fluid Editor が編集している 1 つの .fluid (レシピ・保存状態・Undo・外からの書き換えの検知)
/// @author  Hasegawa Jin
/// @date    2026-09-12

/// @note レシピの持ち主は 1 つ (Fluid Editor)。他の書き手 (AI の fluid.set・Baker パネル) の
/// @note 変更はディスクの更新時刻で拾う。Undo は «前後のスナップショット» を UndoStack へ積み、
/// @note 同じ .fluid が開いていればメモリへ戻し、開いていなければファイルへ書く。
#pragma once

#include <Fluid/Recipe/FluidRecipe.hpp>

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <utility>

namespace fbzz::editor {

struct EditorContext;

enum class FluidSelectionKind : std::uint8_t { None, Simulation, Look, Output, Bake, Source, Force, Collider };

/// @return Source / Force / Collider の実際の要素数。それ以外の kind は 0。
[[nodiscard]] int CountFluidParts(const fluid::FluidRecipe& recipe, FluidSelectionKind list);

/// @note Fluid Editor で選んでいるもの。Source / Force / Collider のときだけ index が意味を持つ (リスト内の添字)。
struct FluidSelection {
    FluidSelectionKind kind = FluidSelectionKind::None; ///< 選択している部品の種別。
    int index = -1; ///< 種別内の添字。部品でなければ -1。

    [[nodiscard]] bool IsPart() const
    {
        return kind == FluidSelectionKind::Source || kind == FluidSelectionKind::Force
            || kind == FluidSelectionKind::Collider;
    }
    [[nodiscard]] bool operator==(const FluidSelection& other) const
    {
        return kind == other.kind && index == other.index;
    }
};

class FluidDocument {
public:
    FluidDocument() = default;
    /// @brief 文書を閉じて破棄する。
    ~FluidDocument();
    FluidDocument(const FluidDocument&) = delete;
    FluidDocument& operator=(const FluidDocument&) = delete;

    /// @note .fluid を開く (実パス)。今の文書は閉じる (未保存の変更は捨てる — 確認は呼び手の仕事)。
    [[nodiscard]] bool Open(const std::string& absPath, std::string& outError);
    void Close();
    [[nodiscard]] bool IsOpen() const { return m_open; }
    /// @note 実パス。
    [[nodiscard]] const std::string& Path() const { return m_path; }
    [[nodiscard]] const fluid::FluidRecipe& Recipe() const { return m_recipe; }
    /// @note 変更のたびに増える通番 (プレビューの解き直しの鍵)。Open / 読み直しでも増える。
    [[nodiscard]] std::uint64_t Revision() const { return m_revision; }
    [[nodiscard]] bool IsDirty() const { return m_dirty; }

    /// @note 1 回で終わる変更 (部品の追加・削除・並べ替え・プリセット適用・キーを打つ)。
    /// @note fn がレシピを書き換え、変わっていれば Undo を 1 つ積む。変わったら true。
    bool Edit(EditorContext& ctx, const char* label, const std::function<void(fluid::FluidRecipe&)>& fn);

    /// @note 即時モード UI 用。working は Recipe() のコピーを UI が書き換えたもの。changed なら取り込む。
    /// @note 操作中 (ImGui::IsAnyItemActive() — ドラッグやテキスト入力) の変更は 1 つの Undo にまとめ、
    /// @note 手を離したフレームで積む。操作中でない変更 (チェックボックス・コンボ) はその場で 1 つ積む。
    /// @note 毎フレーム、UI を描いた後に 1 回呼ぶこと (changed = false でも呼ぶ — 手を離したのを検知するため)。
    void Commit(EditorContext& ctx, const char* label, const fluid::FluidRecipe& working, bool changed);

    /// @note ビューポートのギズモ用。Begin で操作前を覚え、Apply で値だけ変え (Undo は積まない)、End で 1 つ積む。
    void BeginInteractiveEdit();
    /// @brief 操作中の値をレシピへ反映する。Undo は積まない。
    /// @param[in] working 操作中のレシピ。
    void ApplyInteractive(const fluid::FluidRecipe& working);
    /// @brief 操作を終え、BeginInteractiveEdit の時点からの変更を 1 つの Undo として積む。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] label Undo に表示する名前。
    void EndInteractiveEdit(EditorContext& ctx, const char* label);
    [[nodiscard]] bool InInteractiveEdit() const { return m_interactive; }

    /// @note .fluid へ書く。成功したら dirty を下ろし、更新時刻を覚え直し、AssetManager へ読み直しを知らせる。
    [[nodiscard]] bool Save(EditorContext& ctx, std::string& outError);

    /// @note 毎フレーム呼ぶ。外 (AI・Baker パネル) からファイルが書き換わっていたら:
    /// @note 未保存の変更が無ければ黙って読み直し (Revision が進む)、あれば HasExternalConflict() を立てる。
    void PollExternalChange();
    [[nodiscard]] bool HasExternalConflict() const { return m_conflict; }
    /// @note 衝突の解決: ディスクの内容で置き換える / 手元を残す (次の Save でディスクを上書きする)。
    void ReloadFromDisk();
    /// @brief 外部変更の衝突を、手元の内容を残す側で解決する。
    void KeepLocal();

    /// @note その .fluid を Fluid Editor が «未保存の変更を抱えたまま» 開いているか (実パスで問い合わせる)。
    /// @note AI が .fluid へ書いても、人が未保存で開いていれば次の保存で消える。
    /// @note 書いた側が «消えるかもしれない» と言えるようにする。
    [[nodiscard]] static bool HasUnsavedChanges(const std::string& absPath);

    /// @name プレビューだけの表示切り替え (保存しない・焼きには効かない)
    /// @{
    [[nodiscard]] bool IsHidden(FluidSelectionKind list, int index) const;
    void SetHidden(FluidSelectionKind list, int index, bool hidden);
    /// @note ソロにした部品だけを残す (同じリストの他は隠す)。もう一度同じものを渡すと解除。
    void ToggleSolo(FluidSelectionKind list, int index);
    /// @brief 部品がソロ表示になっているかを返す。
    /// @param[in] list 部品の種別。
    /// @param[in] index 部品の添字。
    [[nodiscard]] bool IsSolo(FluidSelectionKind list, int index) const;
    /// @note 隠した部品を enabled = false にしたプレビュー用のコピー。
    [[nodiscard]] fluid::FluidRecipe PreviewRecipe() const;

    /// @note 部品の増減・並べ替えで添字がずれたときに hide / solo を部品へ付いて回らせる。
    /// @note hide / solo は «リスト内の添字» で覚えるため vector が動いても追従しない。
    /// @note どう動いたかを知るのは操作した側 (Outliner) だけなので、Edit の直後に教えてもらう。
    void RemapVisibilityAfterInsert(FluidSelectionKind list, int insertedIndex);
    /// @brief 部品の削除に合わせて hide / solo の添字を付け替える。
    /// @param[in] list 部品の種別。
    /// @param[in] removedIndex 削除した添字。
    void RemapVisibilityAfterRemove(FluidSelectionKind list, int removedIndex);
    /// @brief 部品の並べ替えに合わせて hide / solo の添字を付け替える。
    /// @param[in] list 部品の種別。
    /// @param[in] from 移動元の添字。
    /// @param[in] to 移動先の添字。
    void RemapVisibilityAfterMove(FluidSelectionKind list, int from, int to);

    /// @note UI の選択 (保存しない)。部品の削除・並べ替えで添字がずれたら Edit の中で呼び手が直す。
    FluidSelection selection;
    /// @}

private:
    friend struct FluidDocumentAccess;
    /// @note 旧添字 → 新添字 (負を返したら «消えた» として落とす)。list 以外の印は触らない。
    void RemapVisibility(FluidSelectionKind list, const std::function<int(int)>& map);
    /// @brief レシピを置き換え、Revision を進める。
    /// @param[in] recipe 新しいレシピ。
    /// @param[in] markDirty true なら未保存の変更として扱う。
    void ReplaceRecipe(const fluid::FluidRecipe& recipe, bool markDirty);
    void PushUndo(EditorContext& ctx, const char* label, const fluid::FluidRecipe& before,
                  const fluid::FluidRecipe& after);

    fluid::FluidRecipe m_recipe; ///< 編集中のレシピ。
    fluid::FluidRecipe m_interactiveBefore; ///< BeginInteractiveEdit 時点のレシピ。Undo の元値。
    std::string m_path; ///< 開いている .fluid の実パス。
    std::int64_t m_diskStamp = 0; ///< 最後に読み書きしたときのファイル更新時刻。外部変更の検知に使う。
    std::uint64_t m_revision = 0; ///< 変更のたびに増える通番。
    bool m_open = false; ///< 文書を開いていれば true。
    bool m_dirty = false; ///< 未保存の変更があれば true。
    bool m_conflict = false; ///< 未保存の変更があるまま外部で書き換えられたなら true。
    bool m_interactive = false; ///< InteractiveEdit の最中なら true。
    bool m_commitActive = false; ///< Commit による操作中の変更をまとめている最中なら true。
    fluid::FluidRecipe m_commitBefore; ///< Commit の操作を始める前のレシピ。Undo の元値。
    std::string m_commitLabel; ///< Commit の操作の Undo 名。
    std::set<std::pair<int, int>> m_hidden; ///< 隠した部品の (種別, 添字) の集合。保存しない。
    std::pair<int, int> m_solo{ -1, -1 };
};

} ///< namespace fbzz::editor
