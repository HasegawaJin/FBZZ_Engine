/// @file    FieldSpec.hpp
/// @brief   Reflect() のフィールドへ表示名・範囲・単位・説明・表示条件を型付きで添える宣言補助。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 同じ Reflect() が保存と Inspector の両方を駆動するため、Inspector 専用の手書きコードを置かずに画面の見た目を宣言できる。保存キーは key 引数がそのまま使われ、表示名を変えても保存内容は変わらない。表示条件は「今この値が効くか」でしかなく、条件によって Field の呼び出しを省くと保存が欠けるため、必ず visible で表す。
#pragma once
#include <Engine/Reflection/Reflection.hpp>
#include <algorithm>
#include <cstddef>
#include <span>
#include <string_view>
#include <type_traits>

namespace fbzz::scene {

/// @brief 1 フィールドぶんの表示メタデータ。値は変えず、メソッドは新しい FieldSpec を返す。
struct FieldSpec {
    const char* label = nullptr;   ///< Inspector の表示名。nullptr なら保存キーから整形する。
    bool hasMin = false;           ///< min が有効か。
    float min = 0.0f;              ///< 編集できる下限。
    bool hasMax = false;           ///< max が有効か。
    float max = 0.0f;              ///< 編集できる上限。
    float step = 0.0f;             ///< ドラッグ 1 ピクセルあたりの変化量。0 以下は値の大きさに追従する。
    const char* unit = nullptr;    ///< 値の後ろに付ける単位の接尾辞 (例: " m"、"°")。nullptr は付けない。
    int decimals = -1;             ///< 小数の表示桁数。負の値は Inspector の既定。
    const char* tooltip = nullptr; ///< ホバー時の説明。表示されている間だけ付く。
    bool visible = true;           ///< false なら Inspector に出さない。保存は常に行う。
    const char* files = nullptr;   ///< 文字列をアセットパスとして選ばせるときの拡張子フィルター (例: ".physmat")。nullptr は通常の文字列。
    const char* format = nullptr;  ///< printf 形式の表示書式の完全指定 (例: "-%.1f°")。nullptr なら unit と decimals から作る。
    bool gauge = false;            ///< true なら min / max を持つ塗りつぶしゲージ (FloatRange / IntRange) で描く。
    bool slider = false;           ///< true なら min / max を持つ素のスライダー (FloatRange / IntRange + Slider ヒント) で描く。
    bool color = false;            ///< true なら Vector3 / Vector4 を色として扱う。
    bool disabled = false;         ///< true なら Inspector で灰色の編集不可の行にする。保存と AI バスからの書き込みは変えない (経過時間のような実行時の値を見せる行に使う)。

    /// @brief Inspector の表示名を指定した FieldSpec を返す。
    /// @param[in] text 表示名。
    [[nodiscard]] FieldSpec Label(const char* text) const
    {
        FieldSpec spec = *this;
        spec.label = text;
        return spec;
    }
    /// @brief 下限と上限を指定した FieldSpec を返す。
    /// @param[in] low 編集できる下限。
    /// @param[in] high 編集できる上限。
    [[nodiscard]] FieldSpec Range(float low, float high) const
    {
        FieldSpec spec = *this;
        spec.hasMin = true;
        spec.min = low;
        spec.hasMax = true;
        spec.max = high;
        return spec;
    }
    /// @brief 下限だけを指定した FieldSpec を返す。
    /// @param[in] low 編集できる下限。
    [[nodiscard]] FieldSpec Min(float low) const
    {
        FieldSpec spec = *this;
        spec.hasMin = true;
        spec.min = low;
        return spec;
    }
    /// @brief 範囲を持つ塗りつぶしゲージで描く FieldSpec を返す。
    /// @param[in] low 下限。
    /// @param[in] high 上限。
    [[nodiscard]] FieldSpec Gauge(float low, float high) const
    {
        FieldSpec spec = Range(low, high);
        spec.gauge = true;
        return spec;
    }
    /// @brief 素のスライダー (ImGui::SliderFloat / SliderInt 相当) で描く。ゲージとは見た目が違う。
    [[nodiscard]] FieldSpec Slider(float low, float high) const
    {
        FieldSpec spec = Range(low, high);
        spec.slider = true;
        return spec;
    }
    /// @brief 文字列をアセットパスとして扱い、拡張子フィルター付きのピッカーで選ばせる。
    [[nodiscard]] FieldSpec Files(const char* extensions) const
    {
        FieldSpec spec = *this;
        spec.files = extensions;
        return spec;
    }
    /// @brief printf 形式の書式を丸ごと指定する。変換指定は 1 つだけ含めること (IsSafeNumberFormat)。
    /// @note 単位の接尾辞では足りない接頭辞つきの表示 (例: 夜の高度の "-%.1f°") のために使う。
    [[nodiscard]] FieldSpec Format(const char* printfFormat) const
    {
        FieldSpec spec = *this;
        spec.format = printfFormat;
        return spec;
    }
    /// @brief ドラッグ 1 ピクセルあたりの変化量を指定した FieldSpec を返す。
    /// @param[in] amount 変化量。0 以下なら値の大きさに追従する。
    [[nodiscard]] FieldSpec Step(float amount) const
    {
        FieldSpec spec = *this;
        spec.step = amount;
        return spec;
    }
    /// @brief 値の後ろに付ける単位の接尾辞を指定した FieldSpec を返す。
    /// @param[in] suffix 単位の文字列 (例: " m")。
    [[nodiscard]] FieldSpec Unit(const char* suffix) const
    {
        FieldSpec spec = *this;
        spec.unit = suffix;
        return spec;
    }
    /// @brief 小数の表示桁数を指定した FieldSpec を返す。
    /// @param[in] count 桁数。
    [[nodiscard]] FieldSpec Decimals(int count) const
    {
        FieldSpec spec = *this;
        spec.decimals = count;
        return spec;
    }
    /// @brief ホバー時の説明を指定した FieldSpec を返す。
    /// @param[in] text 説明文。
    [[nodiscard]] FieldSpec Tip(const char* text) const
    {
        FieldSpec spec = *this;
        spec.tooltip = text;
        return spec;
    }
    /// @brief Inspector に表示するかを指定した FieldSpec を返す。
    /// @param[in] condition false なら表示しない。保存は常に行う。
    [[nodiscard]] FieldSpec VisibleIf(bool condition) const
    {
        FieldSpec spec = *this;
        spec.visible = condition;
        return spec;
    }
    /// @brief Vector3 / Vector4 を色として扱う FieldSpec を返す。
    [[nodiscard]] FieldSpec AsColor() const
    {
        FieldSpec spec = *this;
        spec.color = true;
        return spec;
    }
    /// @brief 行を灰色の編集不可にする。値は保存され、読み込みや AI バスの書き込みも通る (Inspector での編集だけを止める)。
    [[nodiscard]] FieldSpec Disabled() const
    {
        FieldSpec spec = *this;
        spec.disabled = true;
        return spec;
    }
};

/// @brief printf 書式が、数値 1 つ以下だけを表示する安全な形かを調べる。
/// @param[in] format 調べる書式。"%%" は文字として数える。
/// @return 変換指定が無い (値で変わる "Permanent" のような固定文) か、数値用 (d / i / f) でちょうど 1 つなら true。ImGui へ渡す前の検査に使う。
[[nodiscard]] inline bool IsSafeNumberFormat(std::string_view format)
{
    int conversions = 0;
    for (std::size_t i = 0; i < format.size(); ++i) {
        if (format[i] != '%') {
            continue;
        }
        ++i;
        if (i < format.size() && format[i] == '%') {
            continue;
        }
        while (i < format.size() && (format[i] == '.' || (format[i] >= '0' && format[i] <= '9')
                                     || format[i] == '-' || format[i] == '+' || format[i] == ' ')) {
            ++i;
        }
        if (i >= format.size()) {
            return false;
        }
        const char conversion = format[i];
        if (conversion != 'd' && conversion != 'i' && conversion != 'f') {
            return false;
        }
        ++conversions;
    }
    return conversions <= 1;
}

/// @brief spec の内容をリフレクタの「次のフィールド」へ設定する。呼び出したら EndField() で戻すこと。
/// @param[in,out] reflector 設定先のリフレクタ。
/// @param[in]     key       保存キー。表示名の既定にも使う。
/// @param[in]     spec      表示メタデータ。
inline void ApplyFieldSpec(IReflector& reflector, const char* key, const FieldSpec& spec)
{
    reflector.BeginField(key, spec.label ? spec.label : key);
    reflector.SetFieldVisible(spec.visible);
    if (spec.disabled) {
        reflector.SetFieldEnabled(false);
    }
    if (spec.hasMin) {
        reflector.SetFieldMin(spec.min);
    }
    if (spec.hasMax) {
        reflector.SetFieldMax(spec.max);
    }
    if (spec.step > 0.0f) {
        reflector.SetFieldStep(spec.step);
    }
    if (spec.unit) {
        reflector.SetFieldUnit(spec.unit);
    }
    if (spec.decimals >= 0) {
        reflector.SetFieldDecimals(spec.decimals);
    }
    if (spec.files) {
        reflector.SetFileExtensions(spec.files);
    }
    if (spec.format) {
        reflector.SetFieldFormat(spec.format);
    }
    if (spec.visible && spec.tooltip) {
        reflector.SetFieldTooltip(spec.tooltip);
    }
    if (spec.slider) {
        reflector.SetFieldHint(IReflector::FieldHint::Slider);
    }
    if (spec.color) {
        reflector.SetFieldHint(IReflector::FieldHint::Color);
    }
}

/// @brief 値 1 つを spec 付きで宣言する。float / int / bool / ベクトル / 文字列に使える。
/// @param[in,out] reflector 読み書きに使うリフレクタ。
/// @param[in]     key       保存キー。
/// @param[in,out] value     値。
/// @param[in]     spec      表示メタデータ。
/// @note gauge か slider で範囲ありの float / int は FloatRange / IntRange に、それ以外は Field に渡す。保存キーは常に key。
/// @note ベクトルは Range / Format を成分ごとに同じ値で適用する (Inspector が Field の min / max / format を読む)。
template<typename T>
void SpecField(IReflector& reflector, const char* key, T& value, const FieldSpec& spec = {})
{
    ApplyFieldSpec(reflector, key, spec);
    const bool ranged = (spec.gauge || spec.slider) && spec.hasMin && spec.hasMax;
    if constexpr (std::is_same_v<T, float>) {
        if (ranged) {
            reflector.FloatRange(key, value, spec.min, spec.max);
        } else {
            reflector.Field(key, value);
        }
    } else if constexpr (std::is_same_v<T, int>) {
        if (ranged) {
            reflector.IntRange(key, value, static_cast<int>(spec.min), static_cast<int>(spec.max));
        } else {
            reflector.Field(key, value);
        }
    } else {
        reflector.Field(key, value);
    }
    if (spec.visible && spec.tooltip) {
        reflector.Tooltip(spec.tooltip);
    }
    reflector.EndField();
}

/// @brief 0 から連番の列挙値を、ラベル付きのコンボとして宣言する。保存は整数のまま (Enum の既定動作)。
/// @param[in,out] reflector 読み書きに使うリフレクタ。
/// @param[in]     key       保存キー。
/// @param[in,out] value     列挙値。ラベルの添字がそのまま列挙値の整数表現であること。範囲外は端へ丸める。
/// @param[in]     labels    列挙値の順に並べたラベル。
/// @param[in]     spec      表示メタデータ。
template<typename E>
void SpecEnum(IReflector& reflector, const char* key, E& value, std::span<const char* const> labels,
              const FieldSpec& spec = {})
{
    ApplyFieldSpec(reflector, key, spec);
    int index = static_cast<int>(value);
    reflector.Enum(key, index, labels);
    const int last = labels.empty() ? 0 : static_cast<int>(labels.size()) - 1;
    index = std::clamp(index, 0, last);
    value = static_cast<E>(index);
    if (spec.visible && spec.tooltip) {
        reflector.Tooltip(spec.tooltip);
    }
    reflector.EndField();
}

} // namespace fbzz::scene
