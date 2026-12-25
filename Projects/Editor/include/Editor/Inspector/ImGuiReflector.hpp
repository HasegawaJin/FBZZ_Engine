/// @file    ImGuiReflector.hpp
/// @brief   シーンのスクリプト Reflection 項目を ImGui で描く実装。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once

#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Localization.hpp>
/// @note ParticleEditWidgets はカーブ / グラデーションのキャンバス編集を提供する。
#include <Editor/VFX/ParticleEditWidgets.hpp>
#include <Engine/Audio/AudioManager.hpp>
#include <Engine/Application.hpp>
#include <Engine/Input/KeyCode.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Core/Util/PathUtil.hpp>
#include <imgui.h>
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

struct ImGuiReflector : scene::IReflector {
    bool BeginObservation(const char*, const char*) override { return FieldVisible(); }
    /// @note  GO 名解決コールバック。InspectorCore から activeScene を渡して設定する。
    std::function<std::string(scene::EntityID)> m_goNameResolver;
    std::function<std::string(scene::EntityID)> m_goGuidResolver; ///< EntityID から GameObject の GUID を引く関数。空なら解決しない。

    /// @note  オブジェクトピッカー◎用の候補 (EntityID, 表示名) 一覧プロバイダ。InspectorCore から activeScene の全 GameObject を列挙して設定する。
    /// @note D&D だけだと Hierarchy が深い/多いシーンで参照アサインが辛いため、一覧から検索して選べる代替手段を提供する。
    std::function<std::vector<std::pair<scene::EntityID, std::string>>()> m_goListProvider;

    /// @note  型付き参照 (RefField) の型チェック。指定 EntityID の GameObject が typeName の Script を
    /// @note  持つかを返す。空 typeName (任意 GameObject) や未設定時は型不問。InspectorCore が配線する。
    std::function<bool(scene::EntityID, const char* typeName)> m_refTypeValidator;

    /// @note  アセットスロットの "..." パス検索ピッカー用。プロジェクトルート (絶対パス)。
    /// @note  InspectorCore から ctx.projectRoot を渡す。空なら検索ボタンを出さない。
    std::string m_projectRoot; ///< プロジェクトルートの絶対パス。空なら検索ボタンを出さない。

    /// @note  Group の折りたたみ状態。Group() が CollapsingHeader の開閉で更新し、
    /// @note  各 Field はこれが false (閉) の間は描画をスキップする。グループ前の項目は true (既定)。
    bool m_groupOpen = true; ///< 現在の Group が開いているか。閉じている間は各 Field の描画を飛ばす。
    bool m_rowDisabled = false; ///< 現在の行を BeginDisabled で無効化して描いているか。EndRow で戻す。
    /// @note 既定は false。マネージドスクリプトの設定など、別の宣言経路が同じ範囲・名前を持つ呼び出し元の見た目を変えないため、Component の Reflect() を描く入口だけが true にする。
    bool m_honorFieldSpec = false; ///< true のとき、Reflect() が宣言した表示名・範囲・単位・区切り見出しを描画へ反映する。
    /// @note 呼び出し側が自分で描く項目の保存キー。BeginRow はこれらの行を描かずに false を返す。Reflect() の宣言を残したまま、専用ウィジェットへ差し替えるために使う。
    std::vector<std::string> m_selfDrawnKeys; ///< 汎用の描画を飛ばす保存キーの一覧。
    /// @note 行を 1 つ描き終えるたびに保存キーを渡して呼ぶ。宣言の途中へ専用の部品 (解決済みの値の表示・プリセットなど) を差し込むために使う。
    std::function<void(const char* key)> m_afterRow; ///< 各行の直後に呼ぶ関数。空なら何もしない。
    std::string m_rowKey; ///< 直前に BeginRow した行の保存キー。m_afterRow を渡すためだけに保持する。
    /// @note 節の見出し (Section) の前後へ専用の部品を差し込む。見出しが描かれるときだけ呼ぶ。見出しの前に区切り線を足す・見出しの下に専用の行を足す・灰色の範囲を始める、といった用途。
    std::function<void(const char* label)> m_beforeSection; ///< 節の見出しを描く直前に呼ぶ関数。空なら何もしない。
    std::function<void(const char* label)> m_afterSection; ///< 節の見出しを描いた直後に呼ぶ関数。空なら何もしない。
    /// @note 空でないとき、この保存キーの行だけを描く (ほかの行・節・補足・カーブは描かない)。Reflect() を宣言順に描く途中ではなく、手書きの部品の隣へ 1 行だけ宣言から描いた行を置くために使う。
    std::string m_onlyKey; ///< 1 行だけ描くときの保存キー。空なら通常どおり全行を描く。
    /// @note afterRow が行の直後に別の項目を描くと、続く Tooltip() の IsItemHovered() がその別の項目を指してしまう。afterRow を呼ぶ前にホバーを記録して、Tooltip() がそれを使う。
    std::string m_hoverRowKey; ///< EndRow がホバーを記録した行の保存キー。Tooltip() が消費したら空に戻す。
    bool m_hoverRowHovered = false; ///< m_hoverRowKey の行が afterRow を呼ぶ前にホバーされていたか。
    /// @note 呼び出し側が自分で描く行・表示条件で隠した行・1 行だけ描く指定で飛ばした行は、何も描かれない。その直後の Tooltip() が直前の別の項目へ説明を付けないよう、飛ばしたことを覚えておく。
    bool m_rowSkipped = false; ///< 直前のフィールドの行が描かれなかったか。BeginRow とカーブ・グラデーションの入口が更新する。
    /// @note ゲージのように説明をウィジェット側へ渡した行は、直後の Tooltip() が同じ説明をもう一度出さないよう印を付ける。
    bool m_tooltipHandled = false; ///< true のとき、次の Tooltip() 呼び出しは何もしない。BeginRow で下ろす。
    bool m_changed = false; ///< 今回の描画で値が編集されたか。
    bool m_mixedValue = false; ///< 複数選択で値がそろっていない状態を表示するか。

    widgets::PropertyRowScope m_row{}; ///< 描画中の行 (ホバー地色の高さ記録用)。行は入れ子にならないので 1 つで足りる。

    /// @note  シリアライズ用 lowerCamelCase キーを Inspector 用の読みやすい表示名へ変換し、訳があれば訳へ差し替える。
    /// @note 呼び出し側はどれもこの 1 関数を通るため、辞書へ 1 行足すだけで日本語化できる。
    /// @note 呼び出し元は直前に PushID(PersistentKey(name)) 済みで ID はシリアライズキー由来のため、ラベルを訳しても ### は不要。
    static std::string HumanizeName(const char* name)
    {
        // 非 ASCII ならプロジェクト側が表示名を自国語で書いている。整形も辞書引きもせずそのまま返す。
        // toupper はロケール次第で UTF-8 の先頭バイトを壊すため、非 ASCII 文字列には掛けない。
        if (IsNonAscii(name)) {
            return name;
        }

        return loc::Text(RawHumanizeName(name).c_str());
    }

    /// @brief 文字列に ASCII 以外のバイトが含まれるかを返す。
    /// @param[in] text null 終端の文字列。
    static bool IsNonAscii(const char* text)
    {
        for (const char* p = text; *p != '\0'; ++p)
            if (static_cast<unsigned char>(*p) >= 0x80) {
                return true;
            }
        return false;
    }

    /// @note  訳を通さない素の表示名。辞書の鍵はこちらの綴り。**ASCII 専用。**
    static std::string RawHumanizeName(const char* name)
    {
        std::string result;
        for (size_t i = 0; name[i] != '\0'; ++i) {
            const unsigned char current = static_cast<unsigned char>(name[i]);
            if (name[i] == '_') {
                result.push_back(' ');
                continue;
            }
            if (i > 0 && std::isupper(current) && name[i - 1] != ' ') {
                result.push_back(' ');
            }
            result.push_back(i == 0
                ? static_cast<char>(std::toupper(current))
                : name[i]);
        }
        return result;
    }

    /// @note  フィールド名の規約からアセット種別を決める。
    /// @note 各コンポーネントに Editor 専用メタデータを重複記述せず、xxxPath だけでドラッグ＆ドロップと検索ピッカーを自動提供する。
    static const char* AssetFilterFor(const char* name)
    {
        // UIImage / SpriteRenderer は矩形を .meta から解決して描くので、Sprite のコマも受ける。
        if (std::strcmp(name, "texturePath") == 0) {
            return widgets::kSpriteAssetFilter;
        }
        if (std::strcmp(name, "spritePath") == 0) {
            return widgets::kSpriteAssetFilter;
        }
        if (std::strcmp(name, "fontPath") == 0) {
            return ".png,.fnt,.ttf,.ttc,.otf";
        }
        if (std::strcmp(name, "materialPath") == 0) {
            return ".mat";
        }
        if (std::strcmp(name, "meshPath") == 0 || std::strcmp(name, "modelPath") == 0) {
            return ".fbx,.fzmodel,.obj,.gltf,.glb";
        }
        if (std::strcmp(name, "controllerPath") == 0) {
            return ".animcontroller";
        }
        if (std::strcmp(name, "clipPath") == 0) {
            return widgets::kAudioClipAssetFilter;
        }
        return nullptr;
    }

    /// @note  入れ子オブジェクト / 配列 / 配列要素の見出し。
    /// @note 既定の CollapsingHeader はコンポーネントカードのヘッダーと同じ重みに見えるため、入れ子側は塗りを持たない軽い見出しへ落として階層差を付ける。
    static bool SubHeader(const char* label)
    {
        ImGui::PushStyleColor(ImGuiCol_Header,        IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, EditorTheme::Color(ThemeColor::SurfaceHover));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive,  EditorTheme::Color(ThemeColor::AccentSoft));
        ImGui::PushStyleColor(ImGuiCol_Text,          EditorTheme::Color(ThemeColor::TextMuted));
        // AllowOverlap: 見出しの上へ重ねた ▲▼✕ (構造体配列の要素操作) がクリックを拾えるようにする。
        // これが無いと見出しが先に HoveredId を取り、重ねたボタンは押しても反応しない。
        const bool open = ImGui::CollapsingHeader(
            label, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
        ImGui::PopStyleColor(4);
        return open;
    }

    /// @name レイアウト補助 (ラベル左 + 値が右いっぱいの 2 カラム)
    /// @{
    /// @note ImGui 既定のラベル右寄せ + 手書きの参照スロット追記では幅が溢れて切れるため、「ラベル左・値右いっぱい」に統一する。

    /// @note  値ウィジェットの開始 X (ラベル列幅)。ウィンドウ幅に追従しつつ下限を持たせる。
    /// @note  手書きパネル (Transform 等) と列位置をそろえるため、算出は widgets 側に一本化する。
    float ValueColumnX() const { return widgets::PropertyLabelColumnWidth(); }

    /// @brief 保存キーで指定された行を強調する。スクロールと展開は要求時の一度だけ。
    std::string m_focusField; ///< 強調する項目の保存キー。空なら強調しない。
    bool m_focusScrollRequested = false; ///< 強調項目へのスクロールと展開を要求済みか。
    bool m_focusFound = false; ///< 強調項目を描き終えたか。

    /// @brief 行の見出しの原文。宣言された表示名があればそれを、無ければ保存キーから整形した名前を返す。
    /// @param[in] name Field に渡された名前 (保存キーの既定)。
    std::string RowSourceCaption(const char* name) const
    {
        if (m_honorFieldSpec) {
            const char* key = PersistentKey(name);
            const char* display = DisplayName(key);
            if (std::strcmp(display, key) != 0) {
                return display;
            }
        }
        return IsNonAscii(name) ? std::string(name) : RawHumanizeName(name);
    }

    /// @brief 行の見出しを描く。訳した名前には、カーソルを合わせたときに元の名前も添える。
    /// @param[in] name Field に渡された名前 (保存キーの既定)。
    /// @return 値の欄を始める X 座標。値を次の行へ置くなら 0。
    /// @note スクリプト・保存ファイル・AI の操作は元の名前を使うので、訳だけでは «画面のこの項目» を指せない。
    float DrawRowCaption(const char* name) const
    {
        const std::string source = RowSourceCaption(name);
        const std::string translated = IsNonAscii(source.c_str()) ? source : std::string(loc::Text(source.c_str()));
        std::string caption = translated;
        if (m_mixedValue) {
            caption += std::string(" · ") + LOCT("Mixed values");
        }
        const float column = widgets::DrawPropertyLabel(caption.c_str());
        if (translated != source && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
            ImGui::SetTooltip("%s\n%s", caption.c_str(), source.c_str());
        }
        return column;
    }

    /// @brief ベクトルの各成分に適用する下限。宣言が無い (または上限が無い) ときは 0 で、DragAxes は範囲なしとして扱う。
    float AxisMin() const
    {
        return m_honorFieldSpec && HasFieldMin() && HasFieldMax() ? FieldMin() : 0.0f;
    }

    /// @brief ベクトルの各成分に適用する上限。AxisMin と対で、宣言が無ければ 0。
    float AxisMax() const
    {
        return m_honorFieldSpec && HasFieldMin() && HasFieldMax() ? FieldMax() : 0.0f;
    }

    /// @brief 数値の表示書式。宣言を読まない経路は既定の桁数で表示する。
    /// @param[in] defaultDecimals 宣言が桁数を決めていないときの小数の桁数。負なら整数。
    /// @note 変換指定を含まない書式は «特別な値の意味を伝える文» (0 のとき «描画設定に従う» など) なので、画面の言語へ訳す。
    std::string ValueFormat(int defaultDecimals) const
    {
        if (!m_honorFieldSpec) {
            return defaultDecimals < 0 ? "%d" : "%.3f";
        }
        const std::string format = NumberFormat(defaultDecimals);
        return format.find('%') == std::string::npos ? std::string(loc::Text(format.c_str())) : format;
    }

    /// @brief ベクトルの各成分に使う表示書式。宣言を読まない経路は従来どおり "%.3f"。
    std::string AxisFormat() const
    {
        return ValueFormat(3);
    }

    /// @brief 1 行だけ描く指定 (m_onlyKey) があり、name がその行ではないか。
    [[nodiscard]] bool IsOtherThanOnlyKey(const char* name) const
    {
        return !m_onlyKey.empty() && m_onlyKey != PersistentKey(name);
    }

    /// @brief 1 フィールド行を開始する。ラベルを左に描き、続くウィジェットの左端をそろえる。
    /// @param[in] name 項目名。
    /// @return false ならグループ閉などで描かずにスキップする。true のときは必ず EndRow() を呼ぶこと。
    bool BeginRow(const char* name)
    {
        m_rowSkipped = true;
        if (!m_groupOpen || !FieldVisible() || IsOtherThanOnlyKey(name)) {
            return false;
        }
        if (!m_selfDrawnKeys.empty()
            && std::find(m_selfDrawnKeys.begin(), m_selfDrawnKeys.end(), PersistentKey(name)) != m_selfDrawnKeys.end()) {
            return false;
        }
        m_rowSkipped = false;
        ImGui::PushID(PersistentKey(name));
        m_tooltipHandled = false;
        if (m_afterRow) {
            m_rowKey = PersistentKey(name);
        }

        // 行のホバー地色を中身より先に敷く。実測高さは EndRow が記録する。
        m_row = widgets::BeginPropertyRow();
        m_focusRow = !m_focusField.empty() && FieldPath(PersistentKey(name)) == m_focusField;
        if (m_focusRow) {
            m_focusFound = true;
            m_focusRowStart = ImGui::GetCursorScreenPos();
            m_focusRowWidth = ImGui::GetContentRegionAvail().x;
            if (m_focusScrollRequested) {
                ImGui::SetScrollFromPosY(ImGui::GetCursorPosY(), 0.3f);
            }
        }

        widgets::PlacePropertyValue(DrawRowCaption(name));
        m_rowDisabled = !FieldEnabled();
        if (m_rowDisabled) {
            ImGui::BeginDisabled();
        }
        return true;
    }
    /// @brief BeginRow で始めた行を閉じ、無効化していれば元へ戻す。
    void EndRow()
    {
        if (m_rowDisabled) {
            ImGui::EndDisabled();
        }
        m_rowDisabled = false;
        widgets::EndPropertyRow(m_row);
        if (m_focusRow)
            ImGui::GetWindowDrawList()->AddRect(m_focusRowStart,
                {m_focusRowStart.x + m_focusRowWidth, ImGui::GetCursorScreenPos().y},
                IM_COL32(255, 184, 64, 255), 3.0f, 0, 2.0f);
        ImGui::PopID();
        if (m_afterRow) {
            // 差し込む部品が最後の項目を置き換える前に、この行のホバーを控える (Tooltip() が使う)。
            m_hoverRowKey = m_rowKey;
            m_hoverRowHovered = ImGui::IsItemHovered();
            m_afterRow(m_rowKey.c_str());
        }
    }
    /// @}

    /// @name 基本型
    /// @{

    void Field(const char* name, float& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        // 刻みが宣言されていなければ現在値の大きさに合わせる (固定 0.1 は 0〜1 のブレンド率には粗く、数百 m の距離には細かすぎた)。
        const float speed = FieldStep() > 0.0f ? FieldStep() : widgets::AdaptiveDragSpeed(v);
        const float minimum = HasFieldMin() ? FieldMin() : 0.0f;
        const bool bounded = m_honorFieldSpec && HasFieldMin() && HasFieldMax();
        const std::string format = ValueFormat(3);
        if (ImGui::DragFloat("##v", &v, speed, bounded ? FieldMin() : 0.0f, bounded ? FieldMax() : 0.0f,
                             format.c_str(), ImGuiSliderFlags_AlignValueLeft)) {
            if (HasFieldMin()) {
                v = (std::max)(v, minimum);
            }
            m_changed = true;
        }
        EndRow();
    }

    void Field(const char* name, int& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        const int speed = FieldStep() > 0.0f ? (std::max)(1, static_cast<int>(FieldStep())) : 1;
        const int minimum = HasFieldMin() ? static_cast<int>(FieldMin()) : 0;
        const bool bounded = m_honorFieldSpec && HasFieldMin() && HasFieldMax();
        const std::string format = ValueFormat(-1);
        if (ImGui::DragInt("##v", &v, static_cast<float>(speed), bounded ? static_cast<int>(FieldMin()) : 0,
                           bounded ? static_cast<int>(FieldMax()) : 0, format.c_str(), ImGuiSliderFlags_AlignValueLeft)) {
            if (HasFieldMin()) {
                v = (std::max)(v, minimum);
            }
            m_changed = true;
        }
        EndRow();
    }

    void Field(const char* name, bool& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        m_changed |= widgets::CheckboxMixed("##v", v, m_mixedValue);
        EndRow();
    }

    /// @note  ベクトル系はすべて軸色付きの成分入力 (widgets::DragAxes) に通す。刻みは宣言が無ければ値の大きさに追従させる。
    /// @note DragFloat2/3/4 は同じ見た目の数値が並ぶだけで対象が数え直しになるため、頭文字 + 色帯で視線だけで分かるようにする。
    void Field(const char* name, math::Vector2& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        float arr[2] = { v.x, v.y };
        if (widgets::DragAxes("##v", arr, 2, FieldStep(), AxisMin(), AxisMax(), AxisFormat().c_str())) {
            v = { arr[0], arr[1] };
            m_changed = true;
        }
        EndRow();
    }

    void Field(const char* name, math::Vector3& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        float arr[3] = { v.x, v.y, v.z };
        // 色として宣言された Vector3 はカラーピッカーで扱う (RGB を数値で合わせるのは非現実的)。
        const bool edited = CurrentFieldHint() == FieldHint::Color
            ? ImGui::ColorEdit3("##v", arr)
            : widgets::DragAxes("##v", arr, 3, FieldStep(), AxisMin(), AxisMax(), AxisFormat().c_str());
        if (edited) {
            v = { arr[0], arr[1], arr[2] };
            m_changed = true;
        }
        EndRow();
    }

    void Field(const char* name, math::Vector4& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        float arr[4] = { v.x, v.y, v.z, v.w };
        const bool edited = CurrentFieldHint() == FieldHint::Color
            ? ImGui::ColorEdit4("##v", arr)
            : widgets::DragAxes("##v", arr, 4, FieldStep(), AxisMin(), AxisMax(), AxisFormat().c_str());
        if (edited) {
            v = { arr[0], arr[1], arr[2], arr[3] };
            m_changed = true;
        }
        EndRow();
    }

    void Field(const char* name, std::string& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        const char* metadataFilter = CurrentFieldHint() == FieldHint::File
            ? FileExtensions().c_str() : nullptr;
        if (const char* filter = metadataFilter ? metadataFilter : AssetFilterFor(PersistentKey(name))) {
            const bool assetChanged = widgets::AssetPathField("##v", v, filter, m_projectRoot);
            m_changed |= assetChanged;
            if (assetChanged && std::strcmp(PersistentKey(name), "fontPath") == 0) {
                // .fnt と PNG は 2 枚組で FontAtlas は共通ベースパスを受け取るため拡張子を落とす。.ttf/.ttc/.otf は動的モードでパスが実体を指すため落とすと壊れる。
                std::filesystem::path path = util::path_util::FromUtf8(v);
                std::string ext = path.extension().string();
                for (char& c : ext) {
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
                if (ext == ".png" || asset::ClassifyAssetExtension(ext) == asset::AssetKind::BitmapFont) {
                    path.replace_extension();
                    v = util::path_util::ToUtf8(path);
                }
            }
        } else {
            // ミキサーバス名は ProjectSettings 定義済み集合から選ばせる。未知の名前は Master へ無音で落ちるため、自由入力だと綴りミスが「音量が効かない」形でしか出ない。
            if (CurrentFieldHint() == FieldHint::AudioBus) {
                if (ImGui::BeginCombo("##v", v.empty() ? "(Master)" : v.c_str())) {
                    if (auto* manager = core::Application::Get().GetAudioManager()) {
                        for (const audio::BusDesc& bus : manager->BusLayout()) {
                            if (ImGui::Selectable(bus.name.c_str(), bus.name == v)) {
                                v = bus.name;
                                m_changed = true;
                            }
                        }
                    }
                    ImGui::EndCombo();
                }
                EndRow();
                return;
            }
            std::string buf = v;
            const size_t extraCapacity = std::strcmp(name, "text") == 0 ? 1024 : 128;
            buf.resize(buf.size() + extraCapacity);
            if (std::strcmp(name, "text") == 0) {
                if (ImGui::InputTextMultiline("##v", buf.data(), buf.size(),
                                              { -FLT_MIN, ImGui::GetTextLineHeight() * 3.0f })) {
                    v = buf.data();
                    m_changed = true;
                }
            } else if (ImGui::InputText("##v", buf.data(), buf.size())) {
                v = buf.data();
                m_changed = true;
            }
        }
        EndRow();
    }

    void Field(const char* name, math::Quaternion& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        m_changed |= widgets::DragQuatEuler3("##v", v, 0.5f);
        EndRow();
    }
    /// @}

    /// @name 参照型
    /// @{

    /// @note  任意 GameObject 参照 (EntityID 単体)。型要件なしで DrawObjectRefSlot を呼ぶ。
    void Field(const char* name, scene::EntityID& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        const scene::EntityID before = v;
        DrawObjectRefSlot(v, "");
        m_changed |= v != before;
        EndRow();
    }

    void Field(const char* name, scene::EntityRef& value) override
    {
        RefField(name, value, "");
    }

    /// @note  型付きオブジェクト参照 (RefField)。typeName の Script かコンポーネントを持つ GO のみ受理する。
    void RefField(const char* name, scene::EntityRef& v, const char* typeName) override
    {
        if (!BeginRow(name)) {
            return;
        }
        scene::ObjectReference reference{v.guid, v.id, v.sceneGeneration};
        if (reference.guid.empty() && reference.id.IsValid() && m_goGuidResolver) {
            reference.guid = m_goGuidResolver(reference.id);
        }
        m_changed |= DrawManagedObjectRefSlot(reference, typeName);
        v.guid = std::move(reference.guid);
        v.id = reference.id;
        v.sceneGeneration = reference.sceneGeneration;
        EndRow();
    }
    void ObjectReferenceField(const char* name, scene::ScriptObjectReference& value) override
    {
        if (!BeginRow(name)) {
            return;
        }
        m_changed |= DrawManagedObjectRefSlot(value, "");
        EndRow();
    }
    void TypedObjectReferenceField(const char* name, scene::ObjectReference& value, const char* typeName) override
    {
        if (!BeginRow(name)) {
            return;
        }
        m_changed |= DrawManagedObjectRefSlot(value, typeName);
        EndRow();
    }

    /// @brief C# 側のオブジェクト参照スロットを描く。
    /// @param[in,out] value 参照。編集されれば更新する。
    /// @param[in] typeName 参照先の型名。空なら任意の GameObject。
    /// @return 値が編集されたら true。
    bool DrawManagedObjectRefSlot(scene::ObjectReference& value, const char* typeName)
    {
        if (value.guid.empty()) {
            value.id = scene::EntityID::INVALID;
            value.sceneGeneration = 0;
        }
        const scene::EntityID before = value.id;
        const std::string oldGuid = value.guid;
        const uint64_t oldSceneGeneration = value.sceneGeneration;
        if (!DrawObjectRefSlot(value.id, typeName, &value.guid)) {
            return false;
        }
        if (value.id.IsValid()) {
            if (!m_goGuidResolver) {
                value.id = before;
                value.guid = oldGuid;
                return false;
            }
            const std::string guid = m_goGuidResolver(value.id);
            if (guid.empty()) {
                value.id = before;
                value.guid = oldGuid;
                return false;
            }
            value.guid = guid;
            value.sceneGeneration = 0;
        } else {
            value.guid.clear();
            value.sceneGeneration = 0;
        }
        return value.id != before || value.guid != oldGuid || value.sceneGeneration != oldSceneGeneration;
    }

    /// @note  オブジェクト参照スロット本体 (BeginRow 済みの値カラムに描く)。
    /// @note    [参照ボタン(右いっぱい)] [◎ピッカー] [×クリア]
    /// @note    typeName == ""  : 任意 GameObject 可
    /// @note    typeName != ""  : その Script 型 / コンポーネント型を持つ GO のみ受理
    /// @note                      (ドロップ検証 + ピッカー絞り込み + 不一致を赤表示)
    bool DrawObjectRefSlot(scene::EntityID& v, const char* typeName, const std::string* persistentGuid = nullptr)
    {
        bool changed = false;
        const bool typed = typeName && typeName[0] != '\0';
        const bool missing = persistentGuid && !persistentGuid->empty() && !v.IsValid();

        // GO 名を解決して表示ラベルを作る
        std::string goName = LOCT("(None)");
        if (v.IsValid() && m_goNameResolver) {
            goName = m_goNameResolver(v);
        } else if (v.IsValid()) {
            goName = "(ID:" + std::to_string(v.index) + ")";
        } else if (missing) {
            goName = LOCT("(Missing GameObject)");
        }

        // 現在の参照が型要件を満たすか (validator 未設定時はチェック不能なので OK 扱い)。
        const bool typeOk = !typed || !v.IsValid() || !m_refTypeValidator ||
            m_refTypeValidator(v, typeName);

        const ImGuiPayload* drag = ImGui::GetDragDropPayload();
        const bool droppable = drag && drag->IsDataType("FBZZ_HIERARCHY_ENTITY");

        const auto state = missing ? widgets::ReferenceSlotState::Invalid
                         : !v.IsValid() ? widgets::ReferenceSlotState::Empty
                         : typeOk       ? widgets::ReferenceSlotState::Assigned
                                        : widgets::ReferenceSlotState::Invalid;

        // 本体スロット。枠の色で「落とせる / 型違い」を出すので、
        // 名前に "(type?)" を書き足していた旧表示は不要になった。
        widgets::BeginReferenceSlot("##ref", goName.c_str(), state, droppable, 2);

        if (ImGui::BeginDragDropTarget()) {
            if (auto* payload = ImGui::AcceptDragDropPayload("FBZZ_HIERARCHY_ENTITY")) {
                scene::EntityID dropped;
                std::memcpy(&dropped, payload->Data, sizeof(dropped));
                if (!typed || !m_refTypeValidator || m_refTypeValidator(dropped, typeName)) {
                    v = dropped;
                    changed = true;
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::IsItemHovered()) {
            if (missing) {
                ImGui::SetTooltip("%s", LOCT("Saved reference is missing. Choose a GameObject or clear this slot."));
            } else if (!typeOk) {
                ImGui::SetTooltip(LOCT("Type mismatch\nThis slot needs a GameObject with \"%s\""), typeName);
            } else if (typed) {
                ImGui::SetTooltip(LOCT("Requires: %s\nDrag a GameObject from the Hierarchy"), typeName);
            } else {
                ImGui::SetTooltip("%s", LOCT("Drag a GameObject from the Hierarchy"));
            }
        }

        const widgets::ReferenceSlotButtons buttons = widgets::EndReferenceSlot();
        if (buttons.clear) {
            v = scene::EntityID::INVALID;
            changed = true;
        }
        // ◎ピッカー: ドロップせずとも一覧から検索して選べる D&D 代替。型付きなら候補も絞る。
        if (buttons.pick) {
            ImGui::OpenPopup("##gopick");
        }

        if (ImGui::BeginPopup("##gopick")) {
            static char filter[64] = "";
            if (ImGui::IsWindowAppearing()) {
                filter[0] = '\0';
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(240.0f);
            ImGui::InputTextWithHint("##gofilter", LOCT("Search..."), filter, sizeof(filter));
            ImGui::Separator();
            if (ImGui::Selectable(LOC("(None)"), !v.IsValid() && !missing)) {
                v = scene::EntityID::INVALID;
                changed = true;
            }

            int shown = 0;
            if (m_goListProvider) {
                for (const auto& [id, nm] : m_goListProvider()) {
                    // 絞り込みは AssetSearch と同じスコア規則にそろえる (以前は大小文字を区別する find() で他の検索欄と当たり方が食い違っていた)。
                    if (filter[0] && AssetSearch::Match(nm, filter) == 0) {
                        continue;
                    }
                    if (typed && m_refTypeValidator && !m_refTypeValidator(id, typeName)) {
                        continue;
                    }
                    ImGui::PushID(static_cast<int>(id.index));
                    if (ImGui::Selectable(nm.c_str(), id == v)) {
                        v = id;
                        changed = true;
                    }
                    ImGui::PopID();
                    ++shown;
                }
            }
            if (shown == 0)
                ImGui::TextDisabled("%s", LOCT(typed ? "No GameObject has that script or component."
                                                     : "No GameObject matches."));
            ImGui::EndPopup();
        }
        return changed;
    }

    /// @brief パス文字列を持つ参照スロット (表示・ドロップ受け・ツールチップ・クリア・ピッカー起動) を描く。
    /// @param[in] slotId ImGui の ID 文字列。
    /// @param[in,out] path 参照先のパス。クリアやピッカーで書き換わる。
    /// @param[in] extensions ピッカーの絞り込みに使うカンマ区切りの拡張子。
    /// @param[in] emptyTooltip 未割り当てのときに出すツールチップ。
    /// @param[in] acceptDrop ASSET_PATH がドロップされたとき、そのパスを受けて path へ反映するか判断する関数。
    template<typename AcceptDrop>
    void PathReferenceSlot(const char* slotId, std::string& path, const char* extensions,
                           const char* emptyTooltip, AcceptDrop&& acceptDrop)
    {
        const auto  slash   = path.find_last_of("/\\");
        const char* display = path.empty() ? LOCT("(None)")
                            : (slash != std::string::npos ? path.c_str() + slash + 1
                                                          : path.c_str());

        const bool hasSearch = !m_projectRoot.empty();
        const ImGuiPayload* drag = ImGui::GetDragDropPayload();
        const bool droppable = drag && drag->IsDataType("ASSET_PATH");

        const ImVec2 slotPos = ImGui::GetCursorScreenPos();
        const bool bodyClicked = widgets::BeginReferenceSlot(
            slotId, display,
            path.empty() ? widgets::ReferenceSlotState::Empty
                         : widgets::ReferenceSlotState::Assigned,
            droppable, hasSearch ? 2 : 1);

        if (ImGui::BeginDragDropTarget()) {
            if (auto* payload = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
                acceptDrop(std::string(static_cast<const char*>(payload->Data),
                                       static_cast<size_t>(payload->DataSize - 1)));
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", path.empty() ? emptyTooltip : path.c_str());
        }

        const widgets::ReferenceSlotButtons buttons = widgets::EndReferenceSlot(hasSearch);
        if (buttons.clear) {
            path.clear();
        }
        // 本体クリックでもピッカーを開く。狭い Inspector で ◎ を狙うのは
        // 当たり判定が小さく、外すたびに参照を触ってしまうため。
        if (hasSearch && (buttons.pick || bodyClicked)) {
            widgets::OpenAssetPicker(path, extensions, m_projectRoot,
                                     { slotPos.x, slotPos.y + ImGui::GetFrameHeight() + 2.0f });
        }
    }

    void Field(const char* name, scene::PrefabRef& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        const std::string before = v.path;
        PathReferenceSlot("##prefab", v.path, ".prefab", LOCT("Drop a .prefab here, or click to browse"),
                          [&](const std::string& dropped) { v.path = dropped; });
        m_changed |= v.path != before;
        EndRow();
    }

    /// @note  DataAsset (純共有 ScriptableObject) 参照スロット。
    /// @note  Asset ブラウザから .fzdata をドロップして割り当てる。.fzdata かつ期待型一致のみ受理する。
    void Field(const char* name, scene::DataAssetRef& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        if (v.type == asset::InstanceSetAsset::TYPE_NAME) {
            const auto before = v.path;
            widgets::AssetPathField("##meshInstances", v.path, ".meshinstances,.fzdata", m_projectRoot);
            if (v.path != before && !v.path.empty() && !asset::ResolveMeshInstanceDefinition(v.path)) {
                v.path = before;
            }
            m_changed |= v.path != before;
            EndRow();
            return;
        }
        const std::string before = v.path;
        const std::string emptyTooltip = v.type.empty()
            ? std::string(LOCT("Drop a .fzdata here, or click to browse"))
            : LOCT("Drop a .fzdata of this type here: ") + v.type;
        PathReferenceSlot("##dataasset", v.path, ".fzdata", emptyTooltip.c_str(), [&](const std::string& dropped) {
            const bool isFzdata = dropped.size() >= 7 &&
                dropped.compare(dropped.size() - 7, 7, ".fzdata") == 0;
            if (!isFzdata) {
                return;
            }
            bool typeOk = v.type.empty();
            if (!typeOk) {
                asset::DataAssetRegistry::Resolve(dropped);
                typeOk = (asset::DataAssetRegistry::TypeOf(dropped) == v.type);
            }
            if (typeOk) {
                v.path = dropped;
            }
        });
        m_changed |= v.path != before;
        EndRow();
    }

    /// @brief アセット種別から、ピッカーの絞り込みに使うカンマ区切りの拡張子を返す。
    /// @param[in] type アセット種別。
    static const char* ExtensionsForAssetType(scene::ScriptAssetType type)
    {
        switch (type) {
        case scene::ScriptAssetType::Material:
            return ".mat";
        case scene::ScriptAssetType::Texture:
            return ".png,.jpg,.jpeg,.tga,.dds,.hdr,.exr,.bmp";
        case scene::ScriptAssetType::Sprite:
            return ".png,.jpg,.jpeg,.tga,.dds,.bmp";
        case scene::ScriptAssetType::AudioClip:
            return widgets::kAudioClipAssetFilter;
        case scene::ScriptAssetType::AnimationClip:
            return ".anim";
        case scene::ScriptAssetType::Scene:
            return ".scene";
        case scene::ScriptAssetType::Shader:
            return ".hlsl,.hlsli";
        case scene::ScriptAssetType::VFX:
            return ".vfx";
        }
        return "";
    }

    void AssetField(const char* name,
                    scene::ScriptAssetReference& v,
                    scene::ScriptAssetType type) override
    {
        if (!BeginRow(name)) {
            return;
        }

        if (v.path.empty() && !v.guid.empty()) {
            v.path = v.ResolvePath();
        }

        const char* extensions = ExtensionsForAssetType(type);

        const std::string before = v.path;
        if (widgets::AssetPathField("##assetRef", v.path, extensions, m_projectRoot) &&
            v.path != before) {
            v.SetPath(v.path);
            m_changed = true;
        }
        EndRow();
    }
    /// @}

    /// @name 配列フィールド共通のリスト描画
    /// @{
    /// @note  見た目は Inspector の他の行にそろえる:
    /// @note    Name                              3 items [+]
    /// @note      ⠿  [ 値ウィジェット ............. ]  [▲][▼][✕]
    /// @note  行はプロパティ行 (ホバー地色) に乗せ、値の左端は他のフィールドと同じ列に置く。

    /// @note  「target の前 / 後ろ」を、掴んだ要素を抜いた後の移動先 index へ変換する。
    /// @note  抜いた分だけ後ろの要素が前へ詰まるので、自分より後ろへ挿すときは 1 引く。
    static int ListDropDestination(int dragged, int target, bool insertAfter)
    {
        int destination = insertAfter ? target + 1 : target;
        if (dragged < destination) {
            --destination;
        }
        return destination;
    }

    /// @note  1 要素を目的の位置まで隣と入れ替えながら運ぶ。間の要素の相対順序は保たれる。
    /// @note std::vector<bool> の operator[] はプロキシ参照を返し iter_swap/rotate の ValueSwappable を満たさないため、値のコピーで書き bool 特殊化を含め同じ実装で通す。
    template<typename T>
    static bool ApplyListMove(std::vector<T>& values, int from, int to)
    {
        const int count = static_cast<int>(values.size());
        if (from < 0 || from >= count || to < 0 || to >= count || from == to) {
            return false;
        }
        const int step = (from < to) ? 1 : -1;
        for (int i = from; i != to; i += step) {
            T current = values[static_cast<size_t>(i)];
            values[static_cast<size_t>(i)] = values[static_cast<size_t>(i + step)];
            values[static_cast<size_t>(i + step)] = current;
        }
        return true;
    }

    /// @note  見出し行 ("N items" + 追加ボタン)。追加された場合 true。
    /// @note  emplace は要素型を知る呼び出し側に任せる。
    bool DrawListHeaderRow(const char* name, std::size_t count, bool addable)
    {
        if (!BeginRow(name)) {
            return false;
        }
        const bool added = widgets::ListAddButton(count, addable);
        EndRow();
        return added;
    }

    /// @note  要素 1 行ぶんの枠 (つまみ → 値 → ▲▼✕) を描き、操作要求を移動/削除へ畳む。
    /// @note  drawValue には値ウィジェットだけを描かせる (幅とカーソル位置はこちらで整える)。
    template<typename T, typename DrawValue>
    void DrawListRows(std::vector<T>& values, bool removable, DrawValue&& drawValue)
    {
        const ImGuiID listId = widgets::ListScopeId();
        const float toolbarWidth = widgets::ListRowToolbarWidth(removable);
        const int   count = static_cast<int>(values.size());

        int removeIndex = -1;
        int moveFrom = -1;
        int moveTo   = -1;

        for (int index = 0; index < count; ++index) {
            ImGui::PushID(index);
            const widgets::PropertyRowScope row = widgets::BeginPropertyRow();

            // つまみは値カラムより左 (ラベル列の右端) へ置く。ラベルの無い行なので、
            // ここが「この行の持ち手」であることが位置だけで分かる。
            bool insertAfter = false;
            const int dragged = widgets::ListRowDragHandle(listId, index, insertAfter);
            if (dragged >= 0) {
                moveFrom = dragged;
                moveTo   = ListDropDestination(dragged, index, insertAfter);
            }

            ImGui::SameLine();
            if (ImGui::GetCursorPosX() < ValueColumnX() && ImGui::GetContentRegionAvail().x >= ImGui::GetFontSize() * 13.0f) {
                ImGui::SetCursorPosX(ValueColumnX());
            }

            // 右端に操作ボタンぶんの余白を確保してから値を描く。参照スロットのように
            // 自分で残り幅を測るウィジェットでも ▲▼✕ が押し出されない。
            const bool inlineToolbar = ImGui::GetContentRegionAvail().x - toolbarWidth >= ImGui::GetFontSize() * 7.0f;
            const widgets::RightReserveScope reserve = widgets::BeginRightReserve(inlineToolbar ? toolbarWidth : 0.0f);
            ImGui::SetNextItemWidth(-FLT_MIN);
            m_changed |= drawValue(values[static_cast<size_t>(index)]);
            widgets::EndRightReserve(reserve);

            const widgets::ListRowButtons buttons =
                widgets::ListRowToolbar(index, count, {.removable = removable, .sameLine = inlineToolbar});
            if (buttons.moveUp) {
                moveFrom = index;
                moveTo = index - 1;
            }
            if (buttons.moveDown) {
                moveFrom = index;
                moveTo = index + 1;
            }
            if (buttons.remove) {
                removeIndex = index;
            }

            widgets::EndPropertyRow(row);
            ImGui::PopID();
        }

        // 走査中に配列を触るとイテレータが壊れるため、ここでまとめて適用する。
        if (removeIndex >= 0) {
            values.erase(values.begin() + removeIndex);
            m_changed = true;
        } else if (ApplyListMove(values, moveFrom, moveTo)) {
            m_changed = true;
        }
    }

    template<typename T, typename DrawValue>
    void DrawReorderableList(const char* name,
                             std::vector<T>& values,
                             DrawValue&& drawValue)
    {
        const bool canEdit  = FieldEnabled();
        const bool editable = !FixedList();

        if (DrawListHeaderRow(name, values.size(), editable)) {
            values.emplace_back();
            m_changed = true;
        }
        if (!canEdit || !m_groupOpen || !FieldVisible()) {
            return;
        }

        ImGui::PushID(PersistentKey(name));
        DrawListRows(values, editable, std::forward<DrawValue>(drawValue));
        ImGui::PopID();
    }

    void ListField(const char* name, std::vector<float>& values) override
    {
        DrawReorderableList(name, values, [](float& value) {
            return ImGui::DragFloat("##value", &value, widgets::AdaptiveDragSpeed(value));
        });
    }
    void ListField(const char* name, std::vector<int>& values) override
    {
        DrawReorderableList(name, values, [](int& value) {
            return ImGui::DragInt("##value", &value);
        });
    }
    /// @note  std::vector<bool> は operator[] がプロキシを返すため bool& を取れない。値ウィジェット側を auto&& で受け、プロキシ経由で書き戻す。
    /// @note 並び替えボタンと行の地色を共通経路に揃えるため、独自ループにせず他の一覧と同じ描画経路を通す。
    void ListField(const char* name, std::vector<bool>& values) override
    {
        DrawReorderableList(name, values, [](auto&& slot) {
            bool value = slot;
            if (!ImGui::Checkbox("##value", &value)) {
                return false;
            }
            slot = value;
            return true;
        });
    }
    void ListField(const char* name, std::vector<std::string>& values) override
    {
        DrawReorderableList(name, values, [](std::string& value) {
            char buffer[512] = {};
            std::snprintf(buffer, sizeof(buffer), "%s", value.c_str());
            if (!ImGui::InputText("##value", buffer, sizeof(buffer))) {
                return false;
            }
            value = buffer;
            return true;
        });
    }
    /// @note  リスト要素のベクトルも単体フィールドと同じ軸色付き入力に揃える。
    void ListField(const char* name, std::vector<math::Vector2>& values) override
    {
        DrawReorderableList(name, values, [](math::Vector2& value) {
            float data[2] = { value.x, value.y };
            if (!widgets::DragAxes("##value", data, 2, 0.0f)) {
                return false;
            }
            value = { data[0], data[1] };
            return true;
        });
    }
    void ListField(const char* name, std::vector<math::Vector3>& values) override
    {
        DrawReorderableList(name, values, [](math::Vector3& value) {
            float data[3] = { value.x, value.y, value.z };
            if (!widgets::DragAxes("##value", data, 3, 0.0f)) {
                return false;
            }
            value = { data[0], data[1], data[2] };
            return true;
        });
    }
    void ListField(const char* name, std::vector<math::Vector4>& values) override
    {
        DrawReorderableList(name, values, [](math::Vector4& value) {
            float data[4] = { value.x, value.y, value.z, value.w };
            if (!widgets::DragAxes("##value", data, 4, 0.0f)) {
                return false;
            }
            value = { data[0], data[1], data[2], data[3] };
            return true;
        });
    }
    void ListField(const char* name, std::vector<scene::EntityRef>& values) override
    {
        DrawReorderableList(name, values, [this](scene::EntityRef& value) {
            scene::ObjectReference reference{value.guid, value.id, value.sceneGeneration};
            if (reference.guid.empty() && reference.id.IsValid() && m_goGuidResolver) {
                reference.guid = m_goGuidResolver(reference.id);
            }
            const bool changed = DrawManagedObjectRefSlot(reference, "");
            value.guid = std::move(reference.guid);
            value.id = reference.id;
            value.sceneGeneration = reference.sceneGeneration;
            return changed;
        });
    }
    /// @note  型付き参照リスト。各スロットへ typeName を渡し、型不一致のドロップを拒否する。
    void RefListField(const char* name,
                      std::vector<scene::EntityRef>& values,
                      const char* typeName) override
    {
        DrawReorderableList(name, values, [this, typeName](scene::EntityRef& value) {
            scene::ObjectReference reference{value.guid, value.id, value.sceneGeneration};
            if (reference.guid.empty() && reference.id.IsValid() && m_goGuidResolver) {
                reference.guid = m_goGuidResolver(reference.id);
            }
            const bool changed = DrawManagedObjectRefSlot(reference, typeName ? typeName : "");
            value.guid = std::move(reference.guid);
            value.id = reference.id;
            value.sceneGeneration = reference.sceneGeneration;
            return changed;
        });
    }
    void ObjectReferenceListField(const char* name, std::vector<scene::ScriptObjectReference>& values) override
    {
        DrawReorderableList(name, values, [this](scene::ScriptObjectReference& value) {
            return DrawManagedObjectRefSlot(value, "");
        });
    }
    void AssetListField(const char* name,
                        std::vector<scene::ScriptAssetReference>& values,
                        scene::ScriptAssetType type) override
    {
        const char* extensions = ExtensionsForAssetType(type);
        DrawReorderableList(name, values,
            [this, extensions](scene::ScriptAssetReference& value) {
                if (value.path.empty() && !value.guid.empty()) {
                    value.path = value.ResolvePath();
                }
                const std::string before = value.path;
                if (!widgets::AssetPathField("##value", value.path, extensions, m_projectRoot)) {
                    return false;
                }
                if (value.path != before) {
                    value.SetPath(value.path);
                }
                return value.path != before;
            });
    }
    /// @note  ObjectField は基底の既定実装 (BeginObject → Reflect → EndObject) に委ねる。
    /// @note 折りたたみ表示のロジックが BeginObject と重複するため override を消した。
    /// @}

    /// @name 入れ子オブジェクト
    /// @{
    /// @note 閉じている間も m_groupOpen は「描画しない」状態にするだけで Field() 呼び出し自体は止まらない。BeginRow() が m_groupOpen を見て false を返すことで実際の描画が省かれる。
    void BeginObject(const char* name) override
    {
        m_fieldScope.emplace_back(PersistentKey(name));
        ObjectScope scope{};
        scope.previousGroupOpen = m_groupOpen;
        scope.visible = m_groupOpen && FieldVisible();

        if (scope.visible) {
            ImGui::PushID(PersistentKey(name));
            OpenFocusedScope();
            scope.open = SubHeader(HumanizeName(name).c_str());
            if (scope.open) {
                ImGui::Indent();
                scope.disabled = !FieldEnabled();
                if (scope.disabled) {
                    ImGui::BeginDisabled();
                }
            }
        }

        m_groupOpen = scope.visible && scope.open;
        m_objectScopes.push_back(scope);
    }

    void EndObject() override
    {
        if (m_objectScopes.empty()) {
            return;
        }
        if (!m_fieldScope.empty()) {
            m_fieldScope.pop_back();
        }
        const ObjectScope scope = m_objectScopes.back();
        m_objectScopes.pop_back();

        if (scope.visible) {
            if (scope.open) {
                if (scope.disabled) {
                    ImGui::EndDisabled();
                }
                ImGui::Unindent();
            }
            ImGui::PopID();
        }
        m_groupOpen = scope.previousGroupOpen;
    }
    /// @}

    /// @name 構造体配列
    /// @{
    std::size_t BeginObjectList(const char* name, std::size_t count) override
    {
        m_fieldScope.emplace_back(PersistentKey(name));
        ListScope scope{};
        scope.previousGroupOpen = m_groupOpen;
        scope.visible  = m_groupOpen && FieldVisible();
        scope.editable = FieldEnabled() && !FixedList();
        scope.count    = count;

        if (scope.visible) {
            ImGui::PushID(PersistentKey(name));
            OpenFocusedScope();
            scope.open = SubHeader(HumanizeName(name).c_str());
            if (scope.open) {
                ImGui::Indent();
                // 件数表示 + 追加ボタンは単純配列の見出し行と同じ部品を使う。
                if (widgets::ListAddButton(count, scope.editable)) {
                    // 要素の追加は戻り値で伝える。呼び出し側が resize する。
                    scope.count = count + 1;
                    m_changed = true;
                }
            }
        }

        m_groupOpen = scope.visible && scope.open;
        m_listScopes.push_back(scope);
        return scope.count;
    }

    void BeginObjectElement(std::size_t index) override
    {
        m_fieldScope.push_back(std::to_string(index));
        ObjectScope scope{};
        scope.previousGroupOpen = m_groupOpen;
        scope.visible = m_groupOpen;

        if (scope.visible) {
            ImGui::PushID(static_cast<int>(index));
            char label[32];
            std::snprintf(label, sizeof(label), "[%zu]", index);
            OpenFocusedScope();
            scope.open = SubHeader(label);

            // ▲▼✕ は折りたたみ状態に関わらず出す (閉じた要素を消したい/並べ替えたいときにわざわざ開かせるのは不便)。以前は ✕ しか無く、順序が意味を持つ配列 (ウェーブ・コンボ段・ウェイポイント) を作り直すしかなかった。
            if (!m_listScopes.empty() && m_listScopes.back().editable) {
                ListScope& list = m_listScopes.back();
                // 見出し行の右端へ寄せる。SubHeader は全幅を占めるため、SameLine 任せだと
                // ボタンが行の外へ出る。直前アイテム (= 見出し) の右端から幅ぶん戻して置く。
                const float toolbarWidth = widgets::ListRowToolbarWidth(true);
                const float headerRight = ImGui::GetItemRectMax().x;
                ImGui::SameLine();
                ImGui::SetCursorScreenPos({ headerRight - toolbarWidth,
                                            ImGui::GetCursorScreenPos().y });

                const widgets::ListRowButtons buttons = widgets::ListRowToolbar(
                    static_cast<int>(index), static_cast<int>(list.count),
                    {.removable = true, .sameLine = false});
                if (buttons.moveUp) {
                    list.moveFrom = index;
                    list.moveTo = index - 1;
                }
                if (buttons.moveDown) {
                    list.moveFrom = index;
                    list.moveTo = index + 1;
                }
                if (buttons.remove) {
                    list.removeIndex = index;
                }
                if (buttons.moveUp || buttons.moveDown || buttons.remove) {
                    m_changed = true;
                }
            }
            if (scope.open) {
                ImGui::Indent();
            }
        }

        m_groupOpen = scope.visible && scope.open;
        m_objectScopes.push_back(scope);
    }

    void EndObjectElement() override
    {
        if (m_objectScopes.empty()) {
            return;
        }
        if (!m_fieldScope.empty()) {
            m_fieldScope.pop_back();
        }
        const ObjectScope scope = m_objectScopes.back();
        m_objectScopes.pop_back();

        if (scope.visible) {
            if (scope.open) {
                ImGui::Unindent();
            }
            ImGui::PopID();
        }
        m_groupOpen = scope.previousGroupOpen;
    }

    std::size_t EndObjectList() override
    {
        if (m_listScopes.empty()) {
            return NO_REMOVE;
        }
        if (!m_fieldScope.empty()) {
            m_fieldScope.pop_back();
        }
        const ListScope scope = m_listScopes.back();
        m_listScopes.pop_back();

        if (scope.visible) {
            if (scope.open) {
                ImGui::Unindent();
            }
            ImGui::PopID();
        }
        m_groupOpen = scope.previousGroupOpen;

        // 並び替え要求は直後の ObjectListMove で 1 回だけ引き取らせる。
        // 削除が同時に起きたフレームでは並び替えを捨てる: 呼び出し側は先に erase するため、
        // 残した index はもう別の要素を指している。
        m_pendingMove = {};
        if (scope.removeIndex == NO_REMOVE && scope.moveFrom != NO_REMOVE) {
            m_pendingMove.valid = true;
            m_pendingMove.from  = scope.moveFrom;
            m_pendingMove.to    = scope.moveTo;
        }
        return scope.removeIndex;
    }

    bool ObjectListMove(std::size_t& from, std::size_t& to) override
    {
        if (!m_pendingMove.valid) {
            return false;
        }
        from = m_pendingMove.from;
        to   = m_pendingMove.to;
        m_pendingMove = {};
        return true;
    }
    void ReferenceField(const char* name, scene::ScriptSerializedReference& value) override
    {
        const bool canEditChildren = FieldEnabled();
        if (!BeginRow(name)) {
            return;
        }
        const char* current = value.type.empty() ? LOCT("(None)") : value.type.c_str();
        if (ImGui::BeginCombo("##type", current)) {
            if (ImGui::Selectable(LOC("(None)"), value.type.empty())) {
                value.Clear();
                m_changed = true;
            }
            for (const std::string& typeName :
                 scene::ScriptSerializableFactory::RegisteredTypeNames()) {
                const bool selected = typeName == value.type;
                if (ImGui::Selectable(typeName.c_str(), selected) &&
                    value.SetType(typeName)) {
                    m_changed = true;
                }
            }
            ImGui::EndCombo();
        }
        EndRow();
        if (value.value) {
            ImGui::PushID(PersistentKey(name));
            ImGui::Indent();
            if (!canEditChildren) {
                ImGui::BeginDisabled();
            }
            value.value->Reflect(*this);
            if (!canEditChildren) {
                ImGui::EndDisabled();
            }
            ImGui::Unindent();
            ImGui::PopID();
        } else if (!value.type.empty()) {
            ImGui::TextDisabled(LOCT("Missing serializable type: %s"), value.type.c_str());
        }
    }

    /// @note  編集できない計算値 (r.Readonly)。値カラムへ淡色テキストで置く (枠付き無効化ウィジェットだと押せそうに見えるため)。
    /// @note IReflector 側の既定は no-op のため、ここで override しないと宣言されたフィールドが Inspector に一切出ない。
    void Readonly(const char* name, const std::string& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        ImGui::TextDisabled("%s", v.c_str());
        EndRow();
    }
    void Readonly(const char* name, float v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        ImGui::TextDisabled("%.3f", v);
        EndRow();
    }
    void Readonly(const char* name, int v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        ImGui::TextDisabled("%d", v);
        EndRow();
    }

    /// @note  カーブ / グラデーションは 1 行に収まらないキャンバス型のウィジェットで、
    /// @note  ラベルと補間モードの選択を自前で描く。プロパティ行には乗せず、そのまま流す。
    void Field(const char* name, renderer::ParticleCurve& v) override
    {
        m_rowSkipped = !m_groupOpen || !FieldVisible() || IsOtherThanOnlyKey(name);
        if (m_rowSkipped) {
            return;
        }
        const bool disabled = !FieldEnabled();
        if (disabled) {
            ImGui::BeginDisabled();
        }
        m_changed |= widgets::CurveEditor(HumanizeName(name).c_str(), v,
                                          HasFieldMax() ? FieldMax() : 1.0f);
        if (disabled) {
            ImGui::EndDisabled();
        }
    }

    void Field(const char* name, renderer::ParticleGradient& v) override
    {
        m_rowSkipped = !m_groupOpen || !FieldVisible() || IsOtherThanOnlyKey(name);
        if (m_rowSkipped) {
            return;
        }
        const bool disabled = !FieldEnabled();
        if (disabled) {
            ImGui::BeginDisabled();
        }
        m_changed |= widgets::GradientEditor(HumanizeName(name).c_str(), v);
        if (disabled) {
            ImGui::EndDisabled();
        }
    }

    /// @}

    /// @name ヒント付きフィールド
    /// @{

    void FloatRange(const char* name, float& v, float min, float max) override
    {
        if (!BeginRow(name)) {
            return;
        }
        const float step = FieldStep();
        // 宣言を読む経路だけが書式・説明・素のスライダー指定に従う。それ以外は従来の見た目のまま。
        const int defaultDecimals = step > 0.0f ? 4 : 3;
        std::string format = defaultDecimals == 4 ? "%.4f" : "%.3f";
        if (m_honorFieldSpec) {
            format = NumberFormat(defaultDecimals);
        }
        const char* tooltip = m_honorFieldSpec && !FieldTooltip().empty() ? LOCT(FieldTooltip().c_str()) : nullptr;
        if (m_honorFieldSpec && CurrentFieldHint() == FieldHint::Slider) {
            m_changed |= ImGui::SliderFloat("##v", &v, min, max, format.c_str(), ImGuiSliderFlags_AlignValueLeft);
        } else if (step > 0.0f) {
            m_changed |= widgets::DragFloatExpr("##v", v, step, min, max, format.c_str(),
                                                ImGuiSliderFlags_AlwaysClamp);
        } else {
            m_changed |= widgets::RangeField("##v", v, min, max, format.c_str(), tooltip);
            m_tooltipHandled = tooltip != nullptr;
        }
        EndRow();
    }

    void IntRange(const char* name, int& v, int min, int max) override
    {
        if (!BeginRow(name)) {
            return;
        }
        // float 版と同じ「塗り付きゲージ + 数値ボックス」にそろえる (以前は素の SliderInt で見た目の違うレンジ入力が混在していた)。
        const std::string format = ValueFormat(-1);
        const char* tooltip = m_honorFieldSpec && !FieldTooltip().empty() ? LOCT(FieldTooltip().c_str()) : nullptr;
        if (m_honorFieldSpec && CurrentFieldHint() == FieldHint::Slider) {
            // 宣言が素のスライダーを求めたときだけ旧 Inspector の SliderInt と同じ見た目にする。
            m_changed |= ImGui::SliderInt("##v", &v, min, max, format.c_str(), ImGuiSliderFlags_AlignValueLeft);
        } else {
            m_changed |= widgets::RangeField("##v", v, min, max, format.c_str(), tooltip);
            m_tooltipHandled = tooltip != nullptr;
        }
        EndRow();
    }

    /// @note  直前のフィールドへ説明ツールチップを付ける (r.Tooltip)。
    /// @note  直前に描画したアイテム (= 対象フィールド) にホバー中だけ表示する。
    void Tooltip(const char* text) override
    {
        if (!m_groupOpen || m_tooltipHandled || m_rowSkipped) {
            return;
        }
        // afterRow が行の直後に別の項目を描いていたら、IsItemHovered() はその項目を指す。控えておいたこの行のホバーを使う。
        const bool hoverRecorded = !m_hoverRowKey.empty() && m_hoverRowKey == PersistentKey("");
        const bool rowHovered = hoverRecorded ? m_hoverRowHovered : ImGui::IsItemHovered();
        m_hoverRowKey.clear();
        if (text && text[0] && rowHovered) {
            ImGui::SetTooltip("%s", loc::Text(text));
        }
    }

    void Enum(const char* name, int& v, std::span<const char* const> labels) override
    {
        if (labels.empty() || !BeginRow(name)) {
            return;
        }
        const char* current = (v >= 0 && v < (int)labels.size()) ? LOCT(labels[v]) : "??";
        if (ImGui::BeginCombo("##v", current)) {
            for (int i = 0; i < (int)labels.size(); ++i) {
                const bool selected = (v == i);
                if (ImGui::Selectable(LOC(labels[i]), selected)) {
                    v = i;
                    m_changed = true;
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        EndRow();
    }

    /// @note  Inspector のグループ見出し。Reflect() から r.Group() 経由で呼ばれる。見た目は「▾ ラベル ───────」の 1 行だけ。
    /// @note IReflector::Group の既定は no-op のため、override しないと Group の見出しが描画されない。
    /// @note 枠付き CollapsingHeader は行高が増え全幅の塗りバーを持ちカードヘッダーと同じ重さに見えるため、枠なし TreeNode + 罫線に落として行高をテキスト 1 行分に抑えた。
    /// @note 折りたたみ状態は ImGui が ID (ラベル) ごとに記憶し、閉じている間は後続フィールドを m_groupOpen で描画スキップする。
    void Group(const char* label) override
    {
        // 入れ子オブジェクトが閉じているときは、その中の見出しも出さない。
        if (InsideCollapsedObject()) {
            m_groupOpen = false;
            return;
        }

        // 上だけ少し空ける。下は詰めて、見出しと配下のフィールドが 1 かたまりに見えるようにする。
        ImGui::Dummy({ 0.0f, ImGui::GetStyle().ItemSpacing.y });

        ImGui::PushStyleColor(ImGuiCol_Header,        IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, EditorTheme::Color(ThemeColor::SurfaceHover));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive,  EditorTheme::Color(ThemeColor::SurfaceHover));
        ImGui::PushStyleColor(ImGuiCol_Text,          EditorTheme::Color(ThemeColor::TextMuted));
        OpenFocusedScope();
        m_groupOpen = ImGui::TreeNodeEx(label,
                                        ImGuiTreeNodeFlags_DefaultOpen |
                                        ImGuiTreeNodeFlags_NoTreePushOnOpen |
                                        ImGuiTreeNodeFlags_SpanAvailWidth);
        ImGui::PopStyleColor(4);

        // ラベルの右端から行末まで細い罫線を引く。
        // SpanAvailWidth の行矩形は全幅なので、ラベル終端は「矢印ぶんの字下げ + 文字幅」で出す。
        const ImVec2 rowMin = ImGui::GetItemRectMin();
        const ImVec2 rowMax = ImGui::GetItemRectMax();
        const float  ruleY  = (rowMin.y + rowMax.y) * 0.5f;
        const float  ruleX  = rowMin.x + ImGui::GetTreeNodeToLabelSpacing()
                            + ImGui::CalcTextSize(label).x
                            + ImGui::GetStyle().ItemInnerSpacing.x * 2.0f;
        if (ruleX < rowMax.x) {
            ImGui::GetWindowDrawList()->AddLine({ ruleX, ruleY }, { rowMax.x, ruleY },
                                                EditorTheme::ColorU32(ThemeColor::Border));
        }
    }

    /// @note 折りたたまない区切り見出し。Component の Reflect() が宣言した節を、手書き Inspector の SeparatorText と同じ見た目で描く。
    void Section(const char* label) override
    {
        if (!m_honorFieldSpec || !m_groupOpen || InsideCollapsedObject() || !m_onlyKey.empty()) {
            return;
        }
        if (m_beforeSection) {
            m_beforeSection(label);
        }
        ImGui::SeparatorText(loc::Text(label));
        if (m_afterSection) {
            m_afterSection(label);
        }
    }

    /// @note 項目群への補足文。保存・他のリフレクタには影響しない。
    void Remark(const char* text) override
    {
        if (!m_honorFieldSpec || !m_groupOpen || InsideCollapsedObject() || !m_onlyKey.empty()) {
            return;
        }
        widgets::NoteText(loc::Text(text));
    }

    void Field(const char* name, input::KeyCode& v) override
    {
        if (!BeginRow(name)) {
            return;
        }
        int raw = static_cast<int>(v);
        KeyCodeField(raw);
        v = static_cast<input::KeyCode>(raw);
        EndRow();
    }

    /// @note  BeginRow 済みの値カラムにキー設定ボタンを描く (ラベルは左カラムに描画済み)。
    void KeyCodeField(int& v)
    {
        static int* s_listeningPtr = nullptr;
        const bool isListening = (s_listeningPtr == &v);

        if (isListening) {
            ImGui::Button(LOC("Press any key..."), { -1.0f, 0.0f });
            // Escape でキャンセル
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                s_listeningPtr = nullptr;
            } else {
                // ImGuiKey → Win32 VK の主要対応表でスキャン
                static constexpr struct {
                    ImGuiKey imk;
                    int vk;
                } kMap[] = {
                    {ImGuiKey_A, 'A'},
                    {ImGuiKey_B, 'B'},
                    {ImGuiKey_C, 'C'},
                    {ImGuiKey_D, 'D'},
                    {ImGuiKey_E, 'E'},
                    {ImGuiKey_F, 'F'},
                    {ImGuiKey_G, 'G'},
                    {ImGuiKey_H, 'H'},
                    {ImGuiKey_I, 'I'},
                    {ImGuiKey_J, 'J'},
                    {ImGuiKey_K, 'K'},
                    {ImGuiKey_L, 'L'},
                    {ImGuiKey_M, 'M'},
                    {ImGuiKey_N, 'N'},
                    {ImGuiKey_O, 'O'},
                    {ImGuiKey_P, 'P'},
                    {ImGuiKey_Q, 'Q'},
                    {ImGuiKey_R, 'R'},
                    {ImGuiKey_S, 'S'},
                    {ImGuiKey_T, 'T'},
                    {ImGuiKey_U, 'U'},
                    {ImGuiKey_V, 'V'},
                    {ImGuiKey_W, 'W'},
                    {ImGuiKey_X, 'X'},
                    {ImGuiKey_Y, 'Y'},
                    {ImGuiKey_Z, 'Z'},
                    {ImGuiKey_0, '0'},
                    {ImGuiKey_1, '1'},
                    {ImGuiKey_2, '2'},
                    {ImGuiKey_3, '3'},
                    {ImGuiKey_4, '4'},
                    {ImGuiKey_5, '5'},
                    {ImGuiKey_6, '6'},
                    {ImGuiKey_7, '7'},
                    {ImGuiKey_8, '8'},
                    {ImGuiKey_9, '9'},
                    // VK_SPACE
                    {ImGuiKey_Space, 0x20},
                    // VK_RETURN
                    {ImGuiKey_Enter, 0x0D},
                    // VK_BACK
                    {ImGuiKey_Backspace, 0x08},
                    // VK_SHIFT
                    {ImGuiKey_LeftShift, 0x10},
                    {ImGuiKey_RightShift, 0x10},
                    // VK_CONTROL
                    {ImGuiKey_LeftCtrl, 0x11},
                    {ImGuiKey_RightCtrl, 0x11},
                    // VK_MENU
                    {ImGuiKey_LeftAlt, 0x12},
                    {ImGuiKey_RightAlt, 0x12},
                    {ImGuiKey_LeftArrow, 0x25},
                    {ImGuiKey_RightArrow, 0x27},
                    {ImGuiKey_UpArrow, 0x26},
                    {ImGuiKey_DownArrow, 0x28},
                    {ImGuiKey_F1, 0x70},
                    {ImGuiKey_F2, 0x71},
                    {ImGuiKey_F3, 0x72},
                    {ImGuiKey_F4, 0x73},
                    {ImGuiKey_F5, 0x74},
                    {ImGuiKey_F6, 0x75},
                    {ImGuiKey_F7, 0x76},
                    {ImGuiKey_F8, 0x77},
                    {ImGuiKey_F9, 0x78},
                    {ImGuiKey_F10, 0x79},
                    {ImGuiKey_F11, 0x7A},
                    {ImGuiKey_F12, 0x7B},
                };
                for (auto& e : kMap) {
                    if (ImGui::IsKeyPressed(e.imk, false)) {
                        v = e.vk;
                        s_listeningPtr = nullptr;
                        break;
                    }
                }
            }
        } else {
            const char* keyName = KeyCodeName(v);
            char label[64];
            std::snprintf(label, sizeof(label), "[%s]", keyName);
            if (ImGui::Button(label, { -1.0f, 0.0f })) {
                s_listeningPtr = &v;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(LOCT("Click to wait for a key press (current: %s / VK %d)"), keyName, v);
            }
        }
    }

    /// @brief 文字列の読み取り専用ラベルを描く。
    /// @param[in] name 項目名。
    /// @param[in] v 表示する文字列。
    void Label(const char* name, const std::string& v)
    {
        ImGui::LabelText(name, "%s", v.c_str());
    }

    /// @brief 浮動小数の読み取り専用ラベルを小数 3 桁で描く。
    /// @param[in] name 項目名。
    /// @param[in] v 表示する値。
    void Label(const char* name, float v)
    {
        ImGui::LabelText(name, "%.3f", v);
    }

    /// @brief 整数の読み取り専用ラベルを描く。
    /// @param[in] name 項目名。
    /// @param[in] v 表示する値。
    void Label(const char* name, int v)
    {
        ImGui::LabelText(name, "%d", v);
    }

    /// @brief 区切り線を描く。
    void Separator()
    {
        ImGui::Separator();
    }
    /// @}

private:
    /// @note  BeginObject / BeginObjectElement が積む描画スコープ。
    /// @note  ImGui の PushID / Indent / BeginDisabled を対で閉じるために、
    /// @note  「開始時に何をしたか」を記録して EndObject で正確に巻き戻す。
    struct ObjectScope {
        bool previousGroupOpen = true; ///< スコープへ入る前の m_groupOpen。EndObject で戻す。
        /// @note PushID したか
        bool visible  = false; ///< PushID したか。
        /// @note CollapsingHeader が開いているか (Indent したか)
        bool open     = false; ///< CollapsingHeader が開いていて Indent したか。
        /// @note BeginDisabled したか
        bool disabled = false; ///< BeginDisabled したか。
    };

    struct ListScope {
        bool        previousGroupOpen = true; ///< スコープへ入る前の m_groupOpen。
        bool        visible     = false; ///< PushID したか。
        bool        open        = false; ///< 一覧のヘッダーが開いているか。
        bool        editable    = false;  ///< + / x ボタンを出すか
        std::size_t count       = 0; ///< 一覧の要素数。
        std::size_t removeIndex = scene::IReflector::NO_REMOVE; ///< 削除が要求された要素の添字。なければ NO_REMOVE。
        std::size_t moveFrom    = scene::IReflector::NO_REMOVE; ///< 移動が要求された要素の移動元の添字。なければ NO_REMOVE。
        std::size_t moveTo      = scene::IReflector::NO_REMOVE; ///< 移動が要求された要素の移動先の添字。なければ NO_REMOVE。
    };

    /// @note  EndObjectList で確定し、直後の ObjectListMove が引き取るまでの一時置き場。
    /// @note  入れ子の配列でも、EndObjectList → ObjectListMove は必ず隣り合って呼ばれるため 1 枠で足りる。
    struct PendingMove {
        bool        valid = false; ///< from と to が有効なら true。
        std::size_t from  = 0; ///< 移動元の添字。
        std::size_t to    = 0; ///< 移動先の添字。
    };

    std::vector<std::string> m_fieldScope; ///< 現在までに入ったオブジェクトの項目名の積み上げ。FieldPath の構成要素。
    bool m_focusRow = false; ///< 強調項目の行を描いている最中か。
    ImVec2 m_focusRowStart{};
    float m_focusRowWidth = 0; ///< 強調項目の行の幅 [px]。

    /// @brief 現在のスコープに leaf を足した、ドット区切りの項目パスを返す。
    /// @param[in] leaf 末尾へ足す項目名。空なら足さない。
    std::string FieldPath(const char* leaf = "") const
    {
        std::string result;
        for (const auto& part : m_fieldScope) {
            if (!result.empty()) {
                result += ".";
            }
            result += part;
        }
        if (leaf && *leaf) {
            if (!result.empty()) {
                result += ".";
            }
            result += leaf;
        }
        return result;
    }
    /// @brief 強調項目を含むスコープなら、次の ImGui アイテムを開いた状態にする。
    void OpenFocusedScope() const
    {
        const auto path = FieldPath();
        if (m_focusScrollRequested && !m_focusFound && !m_focusField.empty() &&
            (path.empty() || m_focusField == path || m_focusField.starts_with(path + "."))) {
            ImGui::SetNextItemOpen(true, ImGuiCond_Always);
        }
    }

    std::vector<ObjectScope> m_objectScopes; ///< 入れ子オブジェクトごとの描画状態の積み上げ。
    std::vector<ListScope>   m_listScopes; ///< 入れ子の一覧ごとの描画状態の積み上げ。
    PendingMove              m_pendingMove; ///< EndObjectList から ObjectListMove へ渡す移動要求。

    /// @note  今いる位置が「閉じた入れ子オブジェクトの中」か。
    /// @note m_groupOpen だけでは、前のグループが閉じているのかオブジェクトごと閉じているのかを区別できず、次のグループ見出しを描くべきかが決まらない。
    [[nodiscard]] bool InsideCollapsedObject() const
    {
        if (m_objectScopes.empty()) {
            return false;
        }
        const ObjectScope& scope = m_objectScopes.back();
        return !scope.visible || !scope.open;
    }

    /// @note  Win32 VK コード → 表示名。名前表は input::KEY_CODE_TABLE に集約している。
    static const char* KeyCodeName(int vk)
    {
        return input::KEY_CODE_TABLE.ToDisplayCString(static_cast<input::KeyCode>(vk), "?");
    }
};

} // namespace fbzz::editor
