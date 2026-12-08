/// @file    ManagedSettingsReflector.hpp
/// @brief   C# 設定の ImGui 編集を非公開 draft に集める。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#pragma once
#include <Editor/Inspector/ImGuiReflector.hpp>
#include <Editor/Script/Managed/ManagedSettingsCodec.hpp>
#include <Editor/Script/Managed/ManagedScriptSettings.hpp>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace fbzz::scene { class ManagedScriptAdapter; }
namespace fbzz::editor {
/// @brief 診断メッセージを Inspector に描く。
/// @param[in] title 見出し。
/// @param[in] message 常設で見せる短い状態。
/// @param[in] secondary 長い診断。コピー操作と共に、明示的に展開したときだけ描く。
void DrawManagedDiagnostic(const char* title, std::string_view message, std::string_view secondary = {});
/// @brief C# 設定の未適用の編集内容と、描画のキャッシュを選択対象ごとに保持する下書き。
/// @note 破棄時に開いたままの編集セッションを閉じる。
struct ManagedSettingsDraft {
    ~ManagedSettingsDraft();
    ManagedSettingsTarget target; ///< 主の対象 (targets の先頭)。
    std::vector<ManagedSettingsTarget> targets; ///< 編集対象の Script 個体。複数選択では全員を含む。
    std::vector<std::string> targetRevisions; ///< 下書きの作成時に固定した、対象ごとの設定リビジョン。空なら未固定。
    std::vector<uint64_t> targetCounters; ///< 対象ごとに今フレーム読んだ設定の世代カウンター。
    std::unordered_set<std::string> mixedPaths; ///< 複数選択で対象間の値が食い違うパス。
    std::unordered_set<std::string> adoptionPaths; ///< Play 中の値を編集時の設定へ取り込む (保持する) ために選んだパス。
    std::unordered_map<std::string, OpData> values; ///< パスごとの未適用の入力値。
    std::unordered_set<std::string> rebindReferences; ///< 参照を張り直す対象として選んだパス。
    OpData createPatches = OpData::MakeArray(); ///< 適用待ちの編集パッチ (create / remove / move / text_replace) の配列。同じパスの古いパッチは置き換える。
    unsigned int activeId = 0; ///< 入力中のウィジェットの ImGui ID。0 なら入力中ではない。
    std::string diagnostic; ///< 表示中の診断メッセージ。空なら無し。
    std::string staleReason; ///< この下書きが古い下書きとして退避された理由。
    std::string revision; ///< 主の対象で編集を開いたときの設定リビジョン。
    OpData catalog; ///< 型のスキーマ一覧とアクション定義 (操作ボタンの元)。
    std::uint64_t settingsRevision = 0; ///< 主の対象で最後に読んだ設定の世代カウンター。
    std::uint64_t lastUsed = 0; ///< 最後に使った順序番号。キャッシュから追い出す下書きの選択に使う。
    uint64_t editSession = 0; ///< C# 側の設定編集セッションの ID。0 なら開いていない。
    std::string registryKey; ///< 下書きキャッシュ内での識別キー。
    std::string projectRoot; ///< 下書きを作ったプロジェクトのルート。
    std::unordered_map<std::string, OpData> pages; ///< 読み込み済みの設定ページ。キーは パス#開始位置:件数。毎フレーム捨てる。
    std::unordered_map<std::string, OpData> schemas; ///< 型名ごとのスキーマ。
    std::unordered_map<std::string, ManagedSettingsPageCursor> pageCursors; ///< 配列などのページ送りのカーソル。パスごとに持つ。
    std::unordered_map<std::string, float> fieldHeights; ///< パスごとに描画した高さ。画面外の項目を同じ高さの空白で置き換えるために使う。
    std::string activeFieldPath; ///< 入力中のフィールドのパス。
    unsigned int layoutActiveId = 0; ///< activeFieldPath を設定したときの ImGui ID。
    float layoutWidth = 0.0f; ///< fieldHeights を測ったときの描画幅 [px]。変わると高さを測り直す。
    float layoutFontSize = 0.0f; ///< fieldHeights を測ったときのフォントサイズ [px]。
    bool layoutAdoption = false; ///< fieldHeights を測ったときの selectAdoptionPaths。
    std::unordered_set<std::string> invalidatedPagePaths; ///< 要素の作成・削除・移動・文字列置換でページ送りを無効にしたパス。
    std::vector<std::shared_ptr<ManagedSettingsDraft>> staleDrafts; ///< 古いシーンまたは Managed 世代から退避した、未適用の入力を持つ下書き。
    mutable std::string staleReviewJson; ///< 退避した入力を JSON にした結果のキャッシュ。
    mutable bool staleReviewAttempted = false; ///< staleReviewJson を作ろうとしたか。失敗時に毎フレーム繰り返さないために持つ。
    bool revisionConflict = false; ///< 下書きの作成後に設定が変わった。破棄して再取得するまで適用しない。
    bool commitAttempted = false; ///< 編集の適用を試みた。入力が変わるまで再試行しない。
    bool selectAdoptionPaths = false; ///< 取り込み (adoptionPaths) の選択モードか。
};
/// @brief C# 設定のスキーマと JSON のスナップショットを描画し、編集を共通の Configure Op へ渡す Inspector 用リフレクター。
/// @note 保存用 IReflector のスカラー分岐は使わない。編集の終了時に対象インスタンスと変更したキーを Configure Op へ渡す。
class ManagedSettingsReflector final : public ImGuiReflector {
public:
    /// @brief 1 つの Script 個体を編集するリフレクターを作る。
    /// @param[in] context Editor の文脈。
    /// @param[in] owner Script を持つオブジェクト。
    /// @param[in] entry 編集する Script。
    ManagedSettingsReflector(EditorContext& context, scene::GameObject& owner, const scene::ScriptEntry& entry);
    /// @brief 複数選択した Script 個体をまとめて編集するリフレクターを作る。
    /// @param[in] context Editor の文脈。
    /// @param[in] selection 選択したオブジェクトと Script の組。
    /// @pre 選択が空ではなく、同じスキーマの型・世代の正確なインスタンスだけを含むこと。
    ManagedSettingsReflector(EditorContext& context, const std::vector<std::pair<scene::GameObject*, const scene::ScriptEntry*>>& selection);
    /// @brief 設定のフィールドを描き、入力を下書きへ溜める。
    void Draw();
    /// @brief 入力中のウィジェットが無くなったら、積んだ編集パッチを Configure Op へ渡して適用する。
    void Finish();
    /// @brief 型が公開する操作ボタンを描く。単一選択のときだけ描く。
    void DrawActions();
    /// @brief 古いシーンまたは Managed 世代から保持していた入力を、明示的に破棄する。
    void DiscardStaleDrafts();
    /// @return 保持している古い入力をコピー用にまとめた JSON。直列化に失敗したときは空文字列。
    [[nodiscard]] std::string CopyStaleDrafts() const;
private:
    /// @brief 設定のフィールド、または実行時の状態 (読み取り専用の観測値) を描く。
    /// @param[in] settings true なら設定 (setting) のフィールド、false なら実行時の状態。
    void DrawFields(bool settings);
    /// @brief 参照先コンポーネントの表示名を作る。
    /// @param[in] schema 参照型のスキーマ。
    /// @param[in] address 参照先のアドレス。
    std::string ComponentReferenceLabel(const OpData& schema, const OpData& address) const;
    /// @brief 設定のページを読む。同じフレームでは読み込み済みのページを返す。
    /// @param[in] path 設定のパス。
    /// @param[in] start 先頭の要素位置。
    /// @param[in] count 要素数。
    /// @return ページ。読めなければ nullptr で、診断を下書きへ残す。
    const OpData* ReadPage(std::string_view path, uint64_t start, uint32_t count);
    /// @brief パスのフィールドを描く必要があるかを判定し、不要なら同じ高さの空白を置く。
    /// @param[in] path 設定のパス。
    /// @return 描くなら true。
    /// @note 非表示の値は取得せず実測高さだけ進める。編集中の入力とフォーカス先は保持する。
    bool BeginVisiblePath(const std::string& path);
    /// @brief フィールドを描いた高さと入力中の状態を記録する。
    /// @param[in] path 設定のパス。
    /// @param[in] startY 描き始めのカーソル Y 位置。
    /// @param[in] activeBefore 描く前の ImGui のアクティブ ID。
    void EndVisiblePath(const std::string& path, float startY, unsigned int activeBefore);
    /// @brief 設定 1 項目を、スキーマに従って再帰的に描く。
    /// @param[in] path 設定のパス。
    /// @param[in] label 表示名。
    /// @param[in] schema 項目のスキーマ。
    /// @param[in] summary 項目の現在値の要約。
    /// @param[in] setting true なら設定 (setting) の項目。
    /// @param[in] depth 入れ子の深さ。
    void DrawPath(std::string_view path, const char* label, const OpData& schema, const OpData& summary, bool setting, size_t depth = 0);
    /// @brief 全対象の編集セッションを開き、下書きの作成時のリビジョンと照合する。
    /// @return 開けたら true。リビジョンが変わっていたら revisionConflict を立てて false。
    bool BeginEdit();
    /// @brief コンポーネント参照を選ぶコンボを描く。
    /// @param[in] ui 描画に使うリフレクター。
    /// @param[in] name 表示名。
    /// @param[in] schema 参照型のスキーマ。
    /// @param[in,out] value 現在の参照。変えたら更新する。
    /// @return 値を変えたら true。
    bool DrawComponentReference(ImGuiReflector& ui, const char* name, const OpData& schema, OpData& value);
    /// @brief 型付きアセット参照を選ぶ欄を描く。
    /// @param[in] ui 描画に使うリフレクター。
    /// @param[in] name 表示名。
    /// @param[in] assetKind アセットの種類 (0 = マテリアル、1 = テクスチャ、2 = モデル)。
    /// @param[in,out] value 現在の参照。変えたら更新する。
    /// @return 値を変えたら true。
    bool DrawTypedAssetReference(ImGuiReflector& ui, const char* name, int assetKind, OpData& value);
    /// @brief 編集セッションを開いたうえで、編集パッチを createPatches へ積み、適用待ちにする。リビジョンが衝突している間は何もしない。
    /// @param[in] patch 追加するパッチ。
    void QueuePatch(OpData patch);
    EditorContext& m_context;
    std::shared_ptr<ManagedSettingsDraft> m_draft;
    std::unordered_set<std::string> m_settingKeys;
    std::string m_group;
    scene::ManagedScriptAdapter* m_adapter = nullptr;
    std::vector<scene::ManagedScriptAdapter*> m_adapters;
};
} // namespace fbzz::editor
