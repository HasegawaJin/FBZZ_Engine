/// @file    ImGuiWidgets.hpp
/// @brief   パネル間で共有する ImGui カスタムウィジェット集。
/// @author  Hasegawa Jin
/// @date    2026-05-21

#pragma once
#include <imgui.h>
#include <algorithm>
#include <Editor/UI/Localization.hpp>
#include <Engine/Reflection/References/ScriptAssetRef.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <functional>
#include <unordered_set>

namespace fbzz::renderer {
class ResourceManager;
class IImGuiRenderer;
}

namespace fbzz::editor::widgets {

enum class AssetPickerHost { INSPECTOR, FLUID_EDITOR, WORLD_PCG };

/// @note 画像パス選択欄で共通利用する、ImageImporter 対応拡張子の検索フィルター。
/// @note 呼び出し側ごとの列挙漏れで、読み込める画像がピッカーに表示されない状態を防ぐ。
inline constexpr const char* kTextureAssetFilter =
    ".fztex,.png,.jpg,.jpeg,.tga,.dds,.bmp,.hdr,.exr";

/// @note 上に «Sprite サブアセット参照 (`<画像>::sprite::<ID>`) も受ける» を足したもの。
/// @note 中身は kTextureAssetFilter と揃えること (片方だけ増やすと欄によって候補が変わる)。
/// @note フィルター文字列に ".sprite" を足すだけで、ピッカーがコマを並べるか・D&D を受けるかが
/// @note 同じ 1 か所で決まる。無いと、読めない欄がドロップを黙って受け取りアトラス全面が出る。
inline constexpr const char* kSpriteAssetFilter =
    ".sprite,.fztex,.png,.jpg,.jpeg,.tga,.dds,.bmp,.hdr,.exr";

/// @note 音声クリップ選択欄の共通フィルター。
/// @note 正本は Engine 側 (scene::kAudioClipExtensions) — 音声フィールドの SetFileExtensions と
/// @note Editor のピッカーが同じ集合を指す必要があるため、Editor 側では別定義せず参照する。
inline constexpr const char* kAudioClipAssetFilter = scene::kAudioClipExtensions;

/// @brief 決まった言葉の一覧から選ぶ欄。項目は表示言語に合わせて訳す。
/// @param[in] label 欄のラベル。訳は呼び出し側で LOC を通す。
/// @param[in,out] current 選んでいる項目の番号。
/// @param[in] items 項目の原文 (英語)。
/// @param[in] count items の個数。
/// @return 選び直したら true。
/// @note 利用者が付けた名前の一覧には使わない。たまたま辞書にある名前が訳されてしまう。その場合は ImGui::Combo を使う。
bool ItemCombo(const char* label, int* current, const char* const items[], int count);
/// @brief "項目\0項目\0" の形で渡す ItemCombo。
bool ItemCombo(const char* label, int* current, const char* zeroSeparatedItems);

/// @note std::string を直接編集する InputText。
/// @return 値が変わったとき true。
bool InputString(const char* label, std::string& value, std::size_t capacity = 512);

/// @note Vector3 の DragFloat3 (ラベル幅を統一)
bool DragVec3(const char* label, math::Vector3& v, float speed = 0.1f,
              float min = 0.0f, float max = 0.0f);

/// @note RGB カラーピッカー (Vector3 を [0,1] で扱う)
bool ColorEdit3(const char* label, math::Vector3& color);
bool CheckboxMixed(const char* label, bool& value, bool mixed);

/// @note RGBA カラーピッカー (Vector4 を [0,1] で扱う)
bool ColorEdit4(const char* label, math::Vector4& color);

/// @note 流れのチャンネル (32bit マスク) の編集欄。FlowField と ParticleEmitter が共有する。
/// @return 値が変わったら true。
/// @note 既定は全ビット ON で大半のエミッターは触らない。32 個のチェックボックスを常時並べると、
/// @note 他のモジュールを画面外へ押し出すためポップアップに畳む。
inline bool FlowFieldChannelMask(const char* label, std::uint32_t& mask)
{
    bool changed = false;
    char preview[16];
    if (mask == 0xFFFFFFFFu) {
        std::snprintf(preview, sizeof(preview), "%s", LOCT("All"));
    } else if (mask == 0u) {
        std::snprintf(preview, sizeof(preview), "%s", LOCT("None"));
    } else {
        std::snprintf(preview, sizeof(preview), "0x%08X", mask);
    }

    ImGui::PushID(label);
    if (ImGui::Button(preview, ImVec2(ImGui::CalcItemWidth(), 0.0f))) {
        ImGui::OpenPopup("##channels");
    }
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::TextUnformatted(LOCT(label));
    if (ImGui::BeginPopup("##channels")) {
        if (ImGui::SmallButton(LOC("All"))) {
            mask = 0xFFFFFFFFu;
            changed = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(LOC("None"))) {
            mask = 0u;
            changed = true;
        }
        ImGui::Separator();
        for (int bit = 0; bit < 32; ++bit) {
            if (bit % 8 != 0) {
                ImGui::SameLine();
            }
            ImGui::PushID(bit);
            bool on = (mask & (1u << bit)) != 0u;
            char name[4];
            std::snprintf(name, sizeof(name), "%d", bit);
            if (ImGui::Checkbox(name, &on)) {
                mask = on ? (mask | (1u << bit)) : (mask & ~(1u << bit));
                changed = true;
            }
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

/// @note このプロジェクトの ImGui は ImTextureID を ImU64 として扱う。void* からの変換を 1 か所に置く。
[[nodiscard]] ImTextureID ToImTextureID(void* ptr);

/// @note セクションヘッダー (太字テキスト + 区切り線)
/// @note text を maxWidth [px] に収まるところまで縮め、切ったときだけ ellipsis を足す。
/// @note UTF-8 は 1 文字が 1〜4 バイトなので、バイト単位で切ると日本語の途中で壊れた列 («□...») が残る。
[[nodiscard]] std::string ElideToWidth(const char* text, float maxWidth,
                                       const char* ellipsis = "...");

void SectionHeader(const char* label);

/// @note 見出し用の太い書体で 1 行だけ組む (読めない環境では本文のまま組む)。
/// @note 対で EndHeadingFont() を呼ぶこと。
void BeginHeadingFont(float scale = 1.0f);
void EndHeadingFont();

/// @note 何も無いパネルの中身。アイコン・見出し・一言・(あれば) 次の一手のボタンを中央へ置く。
/// @note 「何も無い」は全パネルに必ず現れる状態。灰色の 1 行だけでは次に何をすればよいか分からず
/// @note 初めて開いた人がそこで止まるため、形を 1 つにして言葉だけ各パネルが決める。
/// @param[in] icon EditorIcons の字 (icons::Or 済み)。nullptr なら絵を出さない
/// @param[in] title 状態の名前 (「まだ何も無い」)。必須
/// @param[in] hint 次に何をすればよいか。nullptr なら出さない
/// @param[in] actionLabel 押せる次の一手。nullptr ならボタンを出さない
/// @return actionLabel のボタンが押された
bool EmptyState(const char* icon, const char* title,
                const char* hint = nullptr, const char* actionLabel = nullptr);

/// @note id ごとに保持した値を target へ寄せて返す (0〜1 の進捗に使う)。
/// @note ImGui の ImGuiStorage に id をキーとして float を置くことで前回値を持つ。ウィジェットと
/// @note 同じ寿命なので、パネル側にアニメーション用のメンバーを生やさずに済む。
/// @param[in] id ImGui::GetID() などで作った一意な ID
/// @param[in] target 目標値
/// @param[in] speed 1 秒あたりに詰める割合 (既定はおよそ 100ms で到達する速さ)
[[nodiscard]] float Animate(ImGuiID id, float target, float speed = 12.0f);

/// @note 色付きテキスト
void ColoredText(const char* text, ImVec4 color);

/// @brief 項目の下に添える補足を、控えめな色で描く。幅に収まらないときは折り返す。
/// @param[in] text 表示する文。書式文字列としては扱わない。
void NoteText(const char* text);

/// @brief 項目の下に添える警告などを、指定した色で描く。幅に収まらないときは折り返す。
/// @param[in] text 表示する文。書式文字列としては扱わない。
/// @param[in] color 文字の色。
void NoteText(const char* text, const ImVec4& color);

/// @brief 今の文字の色で、幅に合わせて折り返した文を描く。
/// @param[in] text 表示する文。書式文字列としては扱わない。
/// @param[in] width 折り返す幅 [px]。0 以下なら、残りの幅を使う。
/// @see Editor/UI/Widgets/LineBreaking.hpp
void WrappedText(const char* text, float width = 0.0f);

/// @brief ImGui::TextWrapped の代わり。日本語を文字の間で折り返す。
/// @param[in] format printf と同じ書式。
void TextWrapped(const char* format, ...) IM_FMTARGS(1);

/// @note 読み取り専用テキストフィールド
void ReadOnlyText(const char* label, const char* text);

/// @note レンジ付き数値フィールド: スライダー (ゲージ) + 編集可能な数値入力ボックスを 1 行に並べる。
/// @note ゲージで量感とドラッグを、右の入力ボックスで正確なタイプ入力を同時に満たす。
/// @note ImGui::SliderFloat の差し替え先として使えるよう、ラベルは右側に描く ("##" 始まりで非表示)。
/// @param[in] tooltip 非 nullptr なら、ゲージ / 入力ボックス / ラベルのどこをホバーしても表示する
/// @note (呼び出し側の IsItemHovered() では最後のアイテムしか拾えないため)。
/// @return 値が変わったとき true。
/// @note 整数版のレンジ入力。float 版と同じ「ゲージ + 数値ボックス」の見た目で描く。
bool RangeField(const char* label, int& value, int min, int max,
                const char* fmt = "%d", const char* tooltip = nullptr);

bool RangeField(const char* label, float& value, float min, float max,
                const char* fmt = "%.3f", const char* tooltip = nullptr);

/// @note 四則と括弧だけの式を評価する ("1920/2"・"45*2"・"-(3+1)*0.5")。数値だけでも通る。
/// @note 座標合わせ・角度・タイル配置での暗算 («画面幅の半分» 等) を数値欄でそのまま打てるようにする。
/// @note 暗算した時点で「何をしたかったのか」が数値に埋もれ、あとから直せなくなるため。
/// @return 読めたら true (out へ書く)。読めなければ false で out は触らない。
[[nodiscard]] bool EvaluateExpression(const char* text, float& out);

/// @note ImGui::DragFloat の置き換え。ドラッグの挙動は同じで、
/// @note Ctrl+Click / ダブルクリックのタイプ入力だけ EvaluateExpression を通す。
/// @note ImGui 側のタイプ入力 (ImGuiSliderFlags_NoInput) は切る。式を読むのはこちらの役目。
bool DragFloatExpr(const char* id, float& value, float speed,
                   float min = 0.0f, float max = 0.0f, const char* fmt = "%.3f",
                   ImGuiSliderFlags flags = 0);

/// @note 整数版。式の結果は四捨五入してから範囲へ収める。
bool DragIntExpr(const char* id, int& value, float speed,
                 int min = 0, int max = 0, const char* fmt = "%d",
                 ImGuiSliderFlags flags = 0);

/// @note 掴みやすさ (どの成分か即座に分かる) と刻みの妥当さをウィジェット側で担保する。

/// @note 値の大きさに応じたドラッグ刻みを返す。現在値の 1% を目安に、下限 0.01 / 上限 1.0 で挟む。
/// @note 固定刻みだと 0〜1 のブレンド率では粗すぎ、数百 m の距離では細かすぎる。
[[nodiscard]] inline float AdaptiveDragSpeed(float value)
{
    const float magnitude = std::abs(value) * 0.01f;
    return (std::min)(1.0f, (std::max)(0.01f, magnitude));
}

/// @note 軸ごとに色分けした多成分ドラッグ入力 (X [1.234] Y [0.000] Z [-2.500])。
/// @note 成分ごとに独立した DragFloat のため Ctrl+Click/Alt/Shift はそのまま使える。BeginGroup で
/// @note 囲んであるので IsItemActivated()/IsItemDeactivatedAfterEdit() は全成分まとめて機能する。
/// @param[in] id "##" 始まりならラベル非表示。それ以外は共通のプロパティ行に置く。
/// @param[in] count 成分数 (1..4 / それぞれ X Y Z W として描く)
/// @param[in] speed <= 0 を渡すと成分ごとに AdaptiveDragSpeed() を使う
/// @param[in] flags 各成分のドラッグと数値の揃え方に適用するフラグ。
/// @return いずれかの成分が変わったとき true。
bool DragAxes(const char* id, float* values, int count,
              float speed = 0.1f, float min = 0.0f, float max = 0.0f,
              const char* fmt = "%.3f", unsigned mixedAxes = 0,
              unsigned* changedAxes = nullptr, unsigned disabledAxes = 0, ImGuiSliderFlags flags = 0);

inline bool DragAxes(const char* id, math::Vector3& v, float speed = 0.1f,
                     float min = 0.0f, float max = 0.0f, const char* fmt = "%.3f",
                     ImGuiSliderFlags flags = 0)
{
    float arr[3] = { v.x, v.y, v.z };
    if (!DragAxes(id, arr, 3, speed, min, max, fmt, 0, nullptr, 0, flags)) {
        return false;
    }
    v = { arr[0], arr[1], arr[2] };
    return true;
}

/// @note 等比リンク付きのスケール入力。[▌X] [▌Y] [▌Z] [鍵]
/// @note 鍵を閉じている間は、掴んだ成分の変化率を他成分へそのまま掛けて比率を保つ。
/// @param[in,out] uniform リンク状態 (呼び出し側が保持する。ボタン押下でトグルされる)
/// @return ベクトルが変わったとき true。
bool DragScaleAxes(const char* id, math::Vector3& scale, bool& uniform,
                   float speed = 0.01f);

/// @note ラベルが列幅に収まらない場合だけ末尾を "..." に省略し、ホバーで全文を出す。
/// @note Inspector のラベル列は幅が固定で、長いフィールド名は値ウィジェットへ食い込み行のレイアウトを崩す。
/// @note 省略 + ツールチップなら情報は失われない。
void LabelEllipsis(const char* text, float maxWidth);

/// @note プロパティ 1 行ぶんのホバー地色を、行の中身より先に敷くためのスコープ。
/// @note 縞模様 (ゼブラ) は採らない ─ Reflector 生成の行と手書きの行が混在しており、
/// @note 片方だけに恒久的な縞が付くと不具合のように見えるため。
/// @note ImGui は「これから描く行の高さ」を事前に知らないので、前フレームの実測高さを
/// @note ImGuiStorage に覚えて背景を先に描く (初回だけ既定高さで代用する)。
struct PropertyRowScope {
    ImGuiID key = 0;      ///< 行高を覚える ImGuiStorage のキー
    float   top = 0.0f;   ///< 行の開始 Y (スクリーン座標)
};
[[nodiscard]] PropertyRowScope BeginPropertyRow();
void EndPropertyRow(const PropertyRowScope& row);

/// @note プロパティ行で値ウィジェットを開始する X (= ラベル列の幅、ウィンドウローカル)。
/// @note 自動生成の行と手書きの行で列位置がずれないよう、1 か所で決める。
/// @note 割合だけだと狭いドックで数値が欠け、広げると余白だけ伸びるので上下でクランプする。
/// @note ラベル列の幅。font (1em) 基準で、狭い窓では値の入力欄を潰さないよう頭打ちにする。
/// @note 上限は font 基準の em 数。CJK は 1 文字 1em、欧文は約 0.5em なので、同じ em 数では
/// @note CJK の方が入る文字数が少なくラベルがすぐ «...» になる。言語ごとに上限と割合を変える理由。
/// @note 日本語は幅 420px の Inspector で 10 文字まで入る。項目名の訳はこの長さに収める。
/// @see Docs/design/editor-ui-text.md
[[nodiscard]] inline float PropertyLabelColumnWidth()
{
    const float font    = ImGui::GetFontSize();
    const bool  english = loc::GetLanguage() == loc::Language::English;
    const float maxEm   = english ? 9.0f : 14.0f;
    const float ratio   = ImGui::GetWindowWidth() * (english ? 0.34f : 0.40f);
    return (std::min)((std::max)(ratio, font * 5.0f), font * maxEm);
}

/// @note 余白が無ければラベルを上に置く。戻り値の 0 は値が次行にあることを示す。
[[nodiscard]] float DrawPropertyLabel(const char* label);
void PlacePropertyValue(float column, float trailingWidth = 0.0f);

/// @note 手書きパネル用のプロパティ行。「地色 + 省略付きラベル + 列合わせ済みの値」を 1 回で用意する。
/// @note 直後に値ウィジェットを 1 つ描き、必ず EndPropertyField() で閉じる。
/// @note (ImGuiReflector は永続キーで PushID する必要があるため、同じ構成を自前で組んでいる)
[[nodiscard]] PropertyRowScope BeginPropertyField(const char* label);
void EndPropertyField(const PropertyRowScope& row);

/// @note ヘッダーと本文を 1 枚のカードとして囲い、左端にカテゴリ色の帯を通す。
/// @note 10 枚以上積まれる画面で、スクロール中でも色と塊で目的地を拾えるようにする。

struct ComponentHeaderResult {
    bool   open           = false;  ///< 本文を描くか (折り畳み状態)
    bool   enabledChanged = false;  ///< 有効チェックが操作された
    bool   menuClicked    = false;  ///< ⋯ を押した / ヘッダーを右クリックした
    ImVec2 rectMin{};               ///< ヘッダー矩形 (呼び出し側の追加描画用)
    ImVec2 rectMax{};
};

/// @note ドロップを受けたときの通知。
/// @param[in] draggedKey 掴まれた側の識別子 (ComponentReorderTarget::dragKey、既定は label)
/// @param[in] insertAfter true = このカードの直後へ、false = 直前へ挿入する
using ComponentReorderCallback =
    std::function<void(std::string_view draggedKey, bool insertAfter)>;

/// @note カードをマウスで並び替えられるようにする指定。
/// @note scope ごとにペイロード名を分け、同じリストの中でしかドロップが成立しないようにする
/// @note (Inspector には Component の表示順・Script の実行順・PostProcess の適用順が同時に並ぶ)。
/// @note dragKey は、同じ表示名が複数並びうるリストで要素を一意に指すための任意キー。
struct ComponentReorderTarget {
    const char*              scope   = nullptr; ///< 並び替えグループ ID (英数字・18 文字以内)
    const char*              dragKey = nullptr; ///< ペイロードに載せる識別子。null なら label
    ComponentReorderCallback onDrop{};

    /// @note scope と onDrop の両方が揃って初めて並び替え可能とみなす。
    explicit operator bool() const { return scope != nullptr && static_cast<bool>(onDrop); }
};

/// @note 理由の文字列は ComponentHeader の呼び出し中だけ有効であればよい。
struct ComponentToggleOptions {
    bool editable = true;
    bool mixed = false;
    const char* unavailableReason = nullptr;
};

/// @brief コンポーネントカードのヘッダー。
/// @note [帯] [▼] [✓] Name ................................... [⋯]
/// @param[in] label 表示名 (ImGui ID もこの文字列から作るので、同じ親の中で一意にすること)
/// @param[in] accent 左帯の色 (カテゴリ色)
/// @param[in,out] enabled 有効チェックを出す場合の参照先。nullptr ならチェックを描かない
/// @note (BoneComponent のように常に有効な補助コンポーネント用)
/// @param[in] reorder マウスでの並び替え指定。既定 (空) ならドラッグ元にもドロップ先にもならない
ComponentHeaderResult ComponentHeader(const char* label, ImU32 accent,
                                      bool* enabled, bool defaultOpen = true,
                                      const ComponentReorderTarget& reorder = {},
                                      const ComponentToggleOptions& toggle = {});

/// @note カード本文のスコープ。淡い地色とヘッダーから続く左帯を敷き、中身を一段字下げする。
/// @note PropertyRowScope と同じく前フレームの実測高さを ImGuiStorage に覚えて地色を先に描く。
/// @note 横位置はヘッダーの実測矩形から取る (独自計算だとスクロールバーの有無でずれる)。
struct ComponentBodyScope {
    ImGuiID key    = 0;
    float   top    = 0.0f;
    float   left   = 0.0f;
    float   right  = 0.0f;
    float   indent = 0.0f;
    bool    active = false;
};
[[nodiscard]] ComponentBodyScope BeginComponentBody(const ComponentHeaderResult& header, ImU32 accent);
void EndComponentBody(const ComponentBodyScope& body);

/// @note このセッションで ComponentHeader が使った折り畳み状態の ImGuiID 一覧。
/// @note ImGui の StateStorage には折り畳み以外の値も同居している (カード本文の高さ = float 等)。
/// @note 保存側が区別できないと全エントリを int として書き戻し、float が潰れて復元される。
const std::unordered_set<ImGuiID>& ComponentHeaderStateIds();

/// @note 汎用カード (GameObject ヘッダーなど、コンポーネント以外のまとまりを囲う)。
/// @note 中身を描く前に呼び、必ず EndCard() で閉じる。
[[nodiscard]] ComponentBodyScope BeginCard();
void EndCard(const ComponentBodyScope& card);

/// @note 「今なにが入っているか」「ここへ落とせるか」「型が合っているか」を枠と色で同時に見せる。

enum class ReferenceSlotState {
    Empty,     ///< 未割り当て
    Assigned,  ///< 割り当て済み
    Invalid,   ///< 割り当て済みだが型が合わない / 参照先が見つからない
};

/// @note スロット本体を描く。呼び出し後は「直前のアイテム」が本体なので、
/// @note 続けて BeginDragDropTarget() / SetTooltip() をそのまま付けられる。
/// @param[in] dropActive 受理できるペイロードをドラッグ中なら true (枠をアクセント色で光らせる)
/// @param[in] trailing 本体の右に並べるボタン数 (幅の予約に使う)
/// @return 本体がクリックされたか
bool BeginReferenceSlot(const char* id, const char* text, ReferenceSlotState state,
                        bool dropActive, int trailing);

struct ReferenceSlotButtons {
    bool pick  = false;  ///< ◎ 一覧から選ぶ
    bool clear = false;  ///< × 参照を外す
};
/// @note 本体の右へ ◎ と × を並べる。グリフはフォントに依存しないよう自前描画。
ReferenceSlotButtons EndReferenceSlot(bool showPick = true, bool showClear = true);

/// @note 参照スロットの ◎ / × と同じ「自前グリフ + テーマ色 + ツールチップ + 無効化」へ揃える。
/// @note 文字ボタン (SmallButton("^") 等) は太さと中心が行ごとにばらつき、アイコンとして読めない。

struct ListRowButtons {
    bool moveUp   = false;
    bool moveDown = false;
    bool remove   = false;
};

/// @brief ListRowToolbar の表示条件。呼び出し側は指定初期化子で名前を付けて渡す。
struct ListRowToolbarOptions {
    bool removable = true; ///< false なら ✕ を出さない (FBZZ_FIXED_LIST)。
    bool sameLine = true;  ///< false なら先頭の SameLine を省き、呼び出し側が置いたカーソル位置から描く。
};

/// @note リスト要素 1 行の右端に並べる操作ボタン (▲ ▼ ✕)。直前のアイテムへ SameLine で続ける。
/// @note 端の要素では対応するボタンを無効表示にする (押せるのに動かないボタンを作らない)。
/// @param[in] options ✕ の有無と SameLine の要否。
/// @note 構造体配列の見出し行の右端へ寄せたいとき、SameLine だと打ち消されるため。
ListRowButtons ListRowToolbar(int index, int count, const ListRowToolbarOptions& options = {});

/// @note ListRowToolbar が占める横幅。値ウィジェットの幅を決めるのに使う。
[[nodiscard]] float ListRowToolbarWidth(bool removable);

/// @note リスト全体を指す ID。並び替えのドロップ先を同じリスト内へ限定するために使う。
/// @note リスト用の PushID 直後・要素ごとの PushID より前に 1 回だけ取得すること。
[[nodiscard]] ImGuiID ListScopeId();

/// @note 行頭のドラッグつまみ。ここを掴んで行を並び替える。
/// @note 行の本体は値ウィジェットで、そこを掴むのは「値を動かす」操作。掴みどころを分けないと
/// @note 2 つの操作が同じドラッグに重なる。
/// @param[in] listId ListScopeId() の値
/// @param[in] index この行の index
/// @param[out] outInsertAfter ドロップ位置がこの行の前か後ろか
/// @return ドロップされた要素の元 index。ドロップが無ければ -1
int ListRowDragHandle(ImGuiID listId, int index, bool& outInsertAfter);

/// @note リスト見出し行の右側に置く「N item(s)」表示と + ボタン。
/// @return + が押されたら true
bool ListAddButton(std::size_t count, bool addable);

/// @note 行の右端に reserve だけ余白を空けたまま値ウィジェットを描くためのスコープ。
/// @note BeginReferenceSlot / AssetPathField / DragAxes は幅を GetContentRegionAvail() から決める
/// @note 複合ウィジェットで SetNextItemWidth を見ない。作業領域の右端そのものを詰める。
struct RightReserveScope {
    float previousWorkRight = 0.0f;
    bool  active            = false;
};
[[nodiscard]] RightReserveScope BeginRightReserve(float reserve);
void EndRightReserve(const RightReserveScope& scope);

/// @note アセット参照欄 → AssetBrowser への「この参照先を一覧で見せろ」要求。
/// @note widgets 層は EditorContext を知らないので one-shot の静的チャネルに積み、
/// @note EditorApp が毎フレーム 1 回だけ取り出してパネル間リクエストへ移す。
struct AssetRevealRequest {
    std::string path;                      ///< 欄に入っている値 (Assets 起点の相対パス)
    bool        selectInInspector = false; ///< true = Inspector の表示対象もこのアセットへ移す
};
void RequestAssetReveal(std::string assetPath, bool selectInInspector);
/// @note 保留中の要求を取り出して消す。要求が無ければ false (out は変更しない)。
[[nodiscard]] bool ConsumeAssetRevealRequest(AssetRevealRequest& out);

/// @note アセットパス入力フィールド。"..." ボタンで projectRoot/ 以下を検索できるモーダルを開く。
/// @note filterExts: カンマ区切り拡張子 ".mat,.hlsl" (空 = すべてのファイル)。
/// @note ".sprite" を含む欄だけが Sprite サブアセット参照を受ける (kSpriteAssetFilter)。
/// @note 操作: シングルクリック = AssetBrowser で Ping / ダブルクリック = 選択して Inspector を切替 /
/// @note 右クリック = パス直接編集・コピー・クリア / D&D と "..." は従来どおり。
/// @note ピッカーの結果は次の同一 ImGui ID の呼び出しで反映する。path は呼び出し中だけ生存すればよい。
/// @note 編集対象を切り替える呼び手は、その対象の識別子も PushID に含めること。
/// @return true if path was changed (InputText 編集 / drag-drop / picker 選択のいずれか)
bool AssetPathField(const char* label, std::string& path,
                    const char* filterExts,
                    const std::string& projectRoot,
                    AssetPickerHost host = AssetPickerHost::INSPECTOR);

/// @note AssetPathField + ロードコールバック付き版。パス変更時に必ず再ロードが要るパターン
/// @note (MeshRenderer / SkinnedMesh 等) のボイラープレートを排除する。
/// @return true if path was changed (AssetPathField と同じ)
template<typename Fn>
inline bool AssetPathFieldWithLoad(const char* label, std::string& path,
                                   const char* filterExts,
                                   const std::string& projectRoot,
                                   Fn&& onLoad)
{
    if (AssetPathField(label, path, filterExts, projectRoot)) {
        std::forward<Fn>(onLoad)();
        return true;
    }
    return false;
}

/// @brief テクスチャ欄に添えるサムネイルの一辺 [px] (行の高さから決まる既定値)。
[[nodiscard]] float TextureThumbnailSize();

/// @brief 割り当て済みテクスチャの正方形サムネイルを 1 枚描く。D&D の受け皿も兼ねる。
/// @param[in] size 一辺 [px]。0 以下なら TextureThumbnailSize()。
/// @param[in] filterExts nullptr ならドロップを受けない (AssetPathField と同じ書式)。
/// @return ドロップで path が変わったら true。
/// @pre  サムネイルの解決には DrawAssetPickerModal() へ渡した ResourceManager /
/// @note IImGuiRenderer を使う。渡していない場合は枠だけを描く。
/// @pre  同じウィンドウに 2 枚以上並べる呼び手は PushID で区別すること (ID が衝突する)。
/// @note 透明を «黒い絵» と区別するため市松模様の上に載せ、縦横比を保って内接させる。
bool TextureThumbnail(std::string& path, float size = 0.0f, const char* filterExts = nullptr);

/// @brief サムネイル付きのテクスチャパス欄。
/// @return path が変わったら true (サムネイルへのドロップを含む)。
/// @see TextureThumbnail / AssetPathField
bool TextureSlotField(const char* label, std::string& path,
                      const char* filterExts,
                      const std::string& projectRoot,
                      float thumbSize = 0.0f);

/// @brief Inspector と Fluid Editor の各パネルから毎フレーム呼ぶ。開いた欄の host だけが一覧を描く。
/// @note resources / imgui を渡すとピッカーに Unity 風のサムネイル可視化が有効になる
/// @note (画像はテクスチャプレビュー、.mat はアルベドのテクスチャ/色スウォッチ)。null でもリスト表示は動く。
void DrawAssetPickerModal(renderer::ResourceManager* resources = nullptr,
                           renderer::IImGuiRenderer* imgui = nullptr,
                          AssetPickerHost host = AssetPickerHost::INSPECTOR);

/// @note アセット検索ピッカーを任意の文字列ターゲットに対して開く (AssetPathField の "..." と同じ実体)。
/// @note 独自描画のアセットスロット (参照ボタン形式) からも「パス検索」を使えるようにする公開口。
/// @note 選択時に target へ正規化済み相対パスが書き込まれ、描画は DrawAssetPickerModal() が担う。
/// @note filterExts: カンマ区切り拡張子 (".prefab" / ".fzdata" 等、空ですべて)
/// @note anchorPos : ポップアップを出す画面座標 (通常は呼び出し元ボタンの直下)
/// @note target は選択完了まで生存すること。一時コピーの編集には AssetPathField を使う。
void OpenAssetPicker(std::string& target, const char* filterExts,
                     const std::string& projectRoot, ImVec2 anchorPos);

/// @note 直前のアイテムを ASSET_PATH ドラッグ＆ドロップの受け皿にする共通ヘルパー。
/// @note BeginDragDropTarget/AcceptDragDropPayload/Normalize/End の定型がパス欄やリスト行に
/// @note 散在していたため集約する。ドロップ後の処理は呼び出し側に委ねるので既存挙動は変えない。
/// @note filterExts が指定された場合は手入力欄と同じ拡張子制約をドロップにも適用する。
/// @note Sprite サブアセットのドロップは filterExts に ".sprite" がある欄だけが受け取る
/// @note (受けない欄はドラッグ中に理由を出して弾く)。
/// @return true if an asset path was dropped (outPath に正規化済みパスを格納)
bool AcceptAssetPathDrop(std::string& outPath, const char* filterExts = nullptr);

/// @note ドラッグ中にスクロール領域の上下端へカーソルを置くと、自動で縦スクロールする設定。
/// @note 各パネルが個別に実装すると端からの距離・速度・DeltaTime の扱いがばらつき、
/// @note ドラッグ操作の感触が揃わないため 1 つに集約する。
struct DragAutoScrollOptions {
    float edgeSize = 48.0f;  ///< 上下端からこの距離以内をスクロール帯にする (px)
    float maxSpeed = 720.0f; ///< スクロール帯の最端での最大速度 (px / 秒)
};

/// @note 現在の ImGui ウィンドウを、ドラッグ中の自動スクロール対象にする。
/// @return 今フレームに自動スクロールを試みた場合 true
bool UpdateDragAutoScroll(const DragAutoScrollOptions& options = {});

/// @note 任意の画面座標矩形をドラッグ中の自動スクロール対象にする。
/// @note Child ウィンドウや分割ペインなど、現在のウィンドウ全体とは異なる領域で使う。
/// @return 今フレームに自動スクロールを試みた場合 true
bool UpdateDragAutoScroll(const ImVec2& regionMin, const ImVec2& regionMax,
                          const DragAutoScrollOptions& options = {});

/// @note Quaternion → オイラー角 (度, YXZ 順)。InspectorPanel と ImGuiReflector で共用
/// @note YXZ 内因順: X(Pitch) が中間角で ±90° 制約、Y(Yaw) は ±180° 任意範囲。
inline math::Vector3 QuatToEulerDeg(const math::Quaternion& q)
{
    constexpr float DEG = 180.0f / 3.14159265f;
    const math::Matrix4 m = math::Matrix4::Rotate(q);

    // R = Ry * Rx * Rz: R[1][2] = -sin(X)
    float x = std::asin((std::max)(-1.0f, (std::min)(1.0f, -m.m[1][2])));
    float y = 0.0f;
    float z = 0.0f;

    if (std::abs(std::cos(x)) > 1e-6f) {
        // R[0][2] = sin(Y)*cos(X), R[2][2] = cos(Y)*cos(X)
        y = std::atan2(m.m[0][2], m.m[2][2]);
        // R[1][0] = cos(X)*sin(Z), R[1][1] = cos(X)*cos(Z)
        z = std::atan2(m.m[1][0], m.m[1][1]);
    } else {
        // ジンバルロック (X ≈ ±90°): Z=0 とし Y を復元
        y = std::atan2(-m.m[2][0], m.m[0][0]);
    }

    return { x * DEG, y * DEG, z * DEG };
}

/// @note オイラー角 (度, YXZ 順) → Quaternion
inline math::Quaternion EulerDegToQuat(const math::Vector3& deg)
{
    constexpr float RAD = 3.14159265f / 180.0f;
    return math::Quaternion::FromEuler({ deg.x * RAD, deg.y * RAD, deg.z * RAD });
}

inline float SanitizeEulerDeg(float value)
{
    if (std::abs(value) < 0.0001f) {
        return 0.0f;
    }
    return value;
}

inline bool DragQuatEuler3(const char* label, math::Quaternion& q, float speed = 0.5f,
                          ImGuiSliderFlags flags = 0)
{
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID id = ImGui::GetID(label);
    const ImGuiID initKey = id + 1;
    const ImGuiID eulerXKey = id + 2;
    const ImGuiID eulerYKey = id + 3;
    const ImGuiID eulerZKey = id + 4;
    const ImGuiID quatXKey = id + 5;
    const ImGuiID quatYKey = id + 6;
    const ImGuiID quatZKey = id + 7;
    const ImGuiID quatWKey = id + 8;

    const bool initialized = storage->GetBool(initKey, false);
    const math::Quaternion normalized = q.Normalized();
    const float prevX = storage->GetFloat(quatXKey, normalized.x);
    const float prevY = storage->GetFloat(quatYKey, normalized.y);
    const float prevZ = storage->GetFloat(quatZKey, normalized.z);
    const float prevW = storage->GetFloat(quatWKey, normalized.w);
    const bool quaternionChanged = !initialized ||
        std::abs(prevX - normalized.x) > 0.0001f ||
        std::abs(prevY - normalized.y) > 0.0001f ||
        std::abs(prevZ - normalized.z) > 0.0001f ||
        std::abs(prevW - normalized.w) > 0.0001f;

    if (quaternionChanged) {
        const math::Vector3 euler = QuatToEulerDeg(normalized);
        storage->SetFloat(eulerXKey, SanitizeEulerDeg(euler.x));
        storage->SetFloat(eulerYKey, SanitizeEulerDeg(euler.y));
        storage->SetFloat(eulerZKey, SanitizeEulerDeg(euler.z));
        storage->SetFloat(quatXKey, normalized.x);
        storage->SetFloat(quatYKey, normalized.y);
        storage->SetFloat(quatZKey, normalized.z);
        storage->SetFloat(quatWKey, normalized.w);
        storage->SetBool(initKey, true);
    }

    float values[3] = {
        storage->GetFloat(eulerXKey, 0.0f),
        storage->GetFloat(eulerYKey, 0.0f),
        storage->GetFloat(eulerZKey, 0.0f)
    };

    // 軸色付きの成分入力を使う。回転はどの軸を触っているかの誤認が最も痛い値なので、
    // Pitch(X) / Yaw(Y) / Roll(Z) を色で区別できるようにしておく。
    if (!DragAxes(label, values, 3, speed, 0.0f, 0.0f, "%.1f", 0, nullptr, 0, flags)) {
        return false;
    }

    values[0] = SanitizeEulerDeg(values[0]);
    values[1] = SanitizeEulerDeg(values[1]);
    values[2] = SanitizeEulerDeg(values[2]);
    q = EulerDegToQuat({ values[0], values[1], values[2] }).Normalized();

    storage->SetFloat(eulerXKey, values[0]);
    storage->SetFloat(eulerYKey, values[1]);
    storage->SetFloat(eulerZKey, values[2]);
    storage->SetFloat(quatXKey, q.x);
    storage->SetFloat(quatYKey, q.y);
    storage->SetFloat(quatZKey, q.z);
    storage->SetFloat(quatWKey, q.w);
    storage->SetBool(initKey, true);
    return true;
}

}
