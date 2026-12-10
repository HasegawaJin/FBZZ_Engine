/// @file    FieldRecordingReflector.hpp
/// @brief   Reflect が呼んだ項目の名前・型・値・範囲を、呼び出し順の文字列として記録するリフレクタ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// 設定の保存形式 (キー・型・順序・値の範囲) をテストで固定するために使う。
/// TOML ファイルへ書き出した文字列は toml++ がキーを辞書順に並べ直すため、Reflect の呼び出し順は
/// ファイルからは読み取れない。この記録は並べ直される前の呼び出しをそのまま残すので、
/// Inspector に出る順序や型の違い (int と float など) も比較できる。
#pragma once
#include <Engine/Reflection/Reflection.hpp>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::testkit {

/// @brief Reflect の呼び出しを 1 行ずつ文字列へ記録する。値は変更しない。
/// @note 行の形は `名前: 型 = 値`。入れ子のオブジェクト・配列は 2 文字ずつ字下げする。無効化された項目は行末に ` (disabled)` を付ける。
class FieldRecordingReflector final : public scene::IReflector {
public:
    /// @param[in] fileSerializer true ならファイル保存と同じ経路 (列挙は名前の文字列、符号なし整数は UInt32Field)。false なら Inspector と同じ経路 (列挙はコンボ、整数は範囲つき)。
    explicit FieldRecordingReflector(bool fileSerializer) : m_fileSerializer(fileSerializer) {}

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

    void Field(const char* name, float& v) override { Record(name, "float", Number(v)); }
    void Field(const char* name, int& v) override { Record(name, "int", Number(v)); }
    void Field(const char* name, bool& v) override { Record(name, "bool", v ? "true" : "false"); }
    void Field(const char* name, math::Vector2& v) override { Record(name, "vec2", Join({v.x, v.y})); }
    void Field(const char* name, math::Vector3& v) override { Record(name, "vec3", Join({v.x, v.y, v.z})); }
    void Field(const char* name, math::Vector4& v) override { Record(name, "vec4", Join({v.x, v.y, v.z, v.w})); }
    void Field(const char* name, math::Quaternion&) override { Record(name, "quat", "-"); }
    void Field(const char* name, std::string& v) override { Record(name, "string", "\"" + v + "\""); }

    void UInt32Field(const char* name, std::uint32_t& v) override { Record(name, "uint32", Number(v)); }

    void FloatRange(const char* name, float& v, float min, float max) override
    {
        Record(name, "float[" + Number(min) + ".." + Number(max) + "]", Number(v));
    }

    void IntRange(const char* name, int& v, int min, int max) override
    {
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
        Record(name, "enum{" + joined + "}", Number(v));
    }

    void ListField(const char* name, std::vector<std::string>& values) override
    {
        std::string joined;
        for (const std::string& value : values) {
            if (!joined.empty()) {
                joined += ", ";
            }
            joined += "\"" + value + "\"";
        }
        Record(name, "strings", "[" + joined + "]");
    }

    [[nodiscard]] bool IsFileSerializer() const override { return m_fileSerializer; }

    void BeginObject(const char* name) override
    {
        AddLine(std::string(name) + " {");
        ++m_depth;
    }
    void EndObject() override
    {
        --m_depth;
        AddLine("}");
    }

    [[nodiscard]] std::size_t BeginObjectList(const char* name, std::size_t count) override
    {
        AddLine(std::string(name) + ": list[" + std::to_string(count) + "] {");
        ++m_depth;
        return count;
    }
    void BeginObjectElement(std::size_t index) override
    {
        AddLine("#" + std::to_string(index) + " {");
        ++m_depth;
    }
    void EndObjectElement() override
    {
        --m_depth;
        AddLine("}");
    }
    [[nodiscard]] std::size_t EndObjectList() override
    {
        --m_depth;
        AddLine("}");
        return NO_REMOVE;
    }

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

    /// @brief 項目 1 行を現在の字下げで追加する。無効化されている項目には印を付ける。
    void Record(const std::string& name, const std::string& type, const std::string& value)
    {
        std::string line = name + ": " + type + " = " + value;
        if (!FieldEnabled()) {
            line += " (disabled)";
        }
        AddLine(line);
    }

    /// @brief 字下げを付けて 1 行を記録する。
    void AddLine(const std::string& line) { m_lines.push_back(std::string(static_cast<std::size_t>(m_depth) * 2, ' ') + line); }

    bool m_fileSerializer;              ///< ファイル保存の経路として振る舞うか。
    int m_depth = 0;                    ///< 現在の入れ子の深さ。字下げの数。
    std::vector<std::string> m_lines;   ///< 記録した行。呼び出し順。
};

} // namespace fbzz::testkit
