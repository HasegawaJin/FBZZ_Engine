/// @file    FieldDetailRecorder.hpp
/// @brief   Reflect の呼び出しを、保存キー・表示名・範囲・刻み・ヒント・説明文まで含めて記録するリフレクタ。値を別の値へ変える機能も持つ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// FieldRecordingReflector は Field / FloatRange などの名前・型・値だけを残し、BeginField の保存キーと表示名の違い・刻み・色ヒント・説明文は残さない。
/// Volume の上書きは「保存キー」と「表示名」が別で、刻みと説明文も Inspector に出るので、それらまで固定するために使う。
#pragma once
#include <Engine/Reflection/Reflection.hpp>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <sstream>
#include <string>
#include <vector>

namespace fbzz::testkit {

/// @brief Reflect の呼び出しを 1 行ずつ文字列へ記録する。
/// @note 行の形は `保存キー | 表示名 | 型 = 値` に、0 でない刻み ` step=…` と色ヒント ` hint=Color` を続ける。Tooltip は直後の行 `  tooltip: "…"`。
/// @note makeDistinct を true にすると、記録の前に値を別の値へ変える (範囲があれば範囲内の別の値)。全項目が既定値と違う状態の記録を作るために使う。
class FieldDetailRecorder final : public scene::IReflector {
public:
    /// @param[in] makeDistinct true なら、値を記録する前に別の値へ変える。
    explicit FieldDetailRecorder(bool makeDistinct = false) : m_makeDistinct(makeDistinct) {}

    /// @brief 記録した全行を改行で連結して返す。各行の末尾に改行を付ける。
    [[nodiscard]] std::string Text() const
    {
        std::string text;
        for (const std::string& line : m_lines) {
            text += line;
            text += '\n';
        }
        return text;
    }

    /// @brief 記録した行の一覧を返す。
    [[nodiscard]] const std::vector<std::string>& Lines() const { return m_lines; }

    void Field(const char* name, float& v) override
    {
        if (m_makeDistinct) {
            v += 0.25f;
        }
        Record(name, "float", Number(v));
    }
    void Field(const char* name, int& v) override
    {
        if (m_makeDistinct) {
            v += 1;
        }
        Record(name, "int", Number(v));
    }
    void Field(const char* name, bool& v) override
    {
        if (m_makeDistinct) {
            v = !v;
        }
        Record(name, "bool", v ? "true" : "false");
    }
    void Field(const char* name, math::Vector2& v) override
    {
        if (m_makeDistinct) {
            v.x += 0.125f;
            v.y += 0.125f;
        }
        Record(name, "vec2", Join({v.x, v.y}));
    }
    void Field(const char* name, math::Vector3& v) override
    {
        if (m_makeDistinct) {
            v.x += 0.125f;
            v.y += 0.125f;
            v.z += 0.125f;
        }
        Record(name, "vec3", Join({v.x, v.y, v.z}));
    }
    void Field(const char* name, math::Vector4& v) override
    {
        if (m_makeDistinct) {
            v.x += 0.125f;
            v.y += 0.125f;
            v.z += 0.125f;
            v.w += 0.125f;
        }
        Record(name, "vec4", Join({v.x, v.y, v.z, v.w}));
    }
    void Field(const char* name, math::Quaternion&) override { Record(name, "quat", "-"); }
    void Field(const char* name, std::string& v) override
    {
        if (m_makeDistinct) {
            v += "x";
        }
        Record(name, "string", "\"" + v + "\"");
    }

    void FloatRange(const char* name, float& v, float min, float max) override
    {
        if (m_makeDistinct) {
            // 範囲の 3/8 の位置へ動かす。すでにそこなら 5/8 の位置へ動かし、必ず別の値にする。
            const float target = min + (max - min) * 0.375f;
            v = (v == target) ? min + (max - min) * 0.625f : target;
        }
        Record(name, "float[" + Number(min) + ".." + Number(max) + "]", Number(v));
    }

    void IntRange(const char* name, int& v, int min, int max) override
    {
        if (m_makeDistinct) {
            // 範囲の中央へ動かす。すでに中央なら上限へ動かし、必ず別の値にする。
            const int target = min + (max - min) / 2;
            v = (v == target) ? max : target;
        }
        Record(name, "int[" + Number(min) + ".." + Number(max) + "]", Number(v));
    }

    void Enum(const char* name, int& v, std::span<const char* const> labels) override
    {
        std::string joined;
        for (const char* label : labels) {
            if (!joined.empty()) {
                joined += '|';
            }
            joined += label;
        }
        if (m_makeDistinct && !labels.empty()) {
            v = static_cast<int>((static_cast<std::size_t>(v) + 1) % labels.size());
        }
        Record(name, "enum{" + joined + "}", Number(v));
    }

    void Tooltip(const char* text) override { m_lines.push_back("  tooltip: \"" + std::string(text) + "\""); }

    [[nodiscard]] bool IsFileSerializer() const override { return true; }

private:
    /// @brief 数値を既定の書式 (有効 6 桁) で文字列にする。
    template<typename T>
    static std::string Number(T value)
    {
        std::ostringstream stream;
        stream << value;
        return stream.str();
    }

    /// @brief 数値の並びを `(a, b, c)` の形にする。
    static std::string Join(std::initializer_list<float> values)
    {
        std::string joined;
        for (const float value : values) {
            if (!joined.empty()) {
                joined += ", ";
            }
            joined += Number(value);
        }
        return "(" + joined + ")";
    }

    /// @brief 項目 1 行を追加する。保存キーと表示名は BeginField で与えられたものを使い、無ければ name にする。
    void Record(const std::string& name, const std::string& type, const std::string& value)
    {
        std::string line = std::string(PersistentKey(name.c_str())) + " | " + DisplayName(name.c_str()) + " | " + type + " = " + value;
        if (FieldStep() != 0.0f) {
            line += " step=" + Number(FieldStep());
        }
        if (CurrentFieldHint() == FieldHint::Color) {
            line += " hint=Color";
        }
        m_lines.push_back(line);
    }

    bool m_makeDistinct;              ///< true なら記録の前に値を別の値へ変える。
    std::vector<std::string> m_lines; ///< 記録した行。呼び出し順。
};

} // namespace fbzz::testkit
