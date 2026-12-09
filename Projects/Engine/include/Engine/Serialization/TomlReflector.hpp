/// @file    TomlReflector.hpp
/// @brief   IReflector を TOML テーブルへ読み書きする共通リフレクタ。
/// @author  Hasegawa Jin
/// @date    2026-08-23
/// @note IReflector→toml::table の変換を SceneSerializer/DataAssetRegistry/SaveStore の 3 箇所で共有する。別々に書くと型追加のたびに 3 箇所を直すことになり、対応漏れが無警告のまま保存されなくなる。
/// @note 実体は scene::IReflector の実装だが、呼び出し側を巻き込まないよう名前空間は fbzz::util のまま据え置く。参照型 (EntityID/アセット GUID) のように文脈が要るものは派生で足す。
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <toml++/toml.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::util {

/// @name 値型 ⇔ TOML 配列
/// @note 欠損・要素数不足は既定値をそのまま返す。読み込み側が「無ければ既定値」を毎回書かずに済むようにするため。
/// @{
[[nodiscard]] FBZZ_ENGINE_API toml::array Vec2ToArr(const math::Vector2& v);
[[nodiscard]] FBZZ_ENGINE_API toml::array Vec3ToArr(const math::Vector3& v);
[[nodiscard]] FBZZ_ENGINE_API toml::array Vec4ToArr(const math::Vector4& v);
[[nodiscard]] FBZZ_ENGINE_API toml::array QuatToArr(const math::Quaternion& q);

[[nodiscard]] FBZZ_ENGINE_API math::Vector2 ArrToVec2(const toml::array* a, math::Vector2 def = {});
[[nodiscard]] FBZZ_ENGINE_API math::Vector3 ArrToVec3(const toml::array* a, math::Vector3 def = {});
[[nodiscard]] FBZZ_ENGINE_API math::Vector4 ArrToVec4(const toml::array* a, math::Vector4 def = {});
[[nodiscard]] FBZZ_ENGINE_API math::Quaternion ArrToQuat(const toml::array* a,
                                         math::Quaternion def = { 0.0f, 0.0f, 0.0f, 1.0f });
/// @}

/// @brief 値型フィールドと入れ子スコープを toml::table へ書き出す。
/// @note 書き込み先はスタックで持つ。BeginObject/BeginObjectElement が「現在の書き込み先」を子テーブルへ差し替えるため、任意の深さの復帰先を LIFO で覚える必要がある。
class TomlWriteReflector : public scene::IReflector {
public:
    /// @param[in] overwriteDuplicates 同じキーへ 2 度書いたときに後勝ちで上書きするか (false は先勝ちで toml++ の insert 既定、後から来た値は黙って捨てられる)。
    /// @note Scene の直列化は先勝ちを前提に組まれているため選べるようにした。新規の書き出し先は後勝ちでよい。
    explicit TomlWriteReflector(toml::table& table, bool overwriteDuplicates = true)
        : m_overwrite(overwriteDuplicates)
    {
        m_stack.push_back(&table);
    }

    [[nodiscard]] bool IsFileSerializer() const override { return true; }

    void Field(const char* name, float& v) override { Put(name, static_cast<double>(v)); }
    void Field(const char* name, int& v) override { Put(name, static_cast<int64_t>(v)); }
    void Field(const char* name, bool& v) override { Put(name, v); }
    void Field(const char* name, std::string& v) override { Put(name, v); }
    void Field(const char* name, math::Vector2& v) override { Put(name, Vec2ToArr(v)); }
    void Field(const char* name, math::Vector3& v) override { Put(name, Vec3ToArr(v)); }
    void Field(const char* name, math::Vector4& v) override { Put(name, Vec4ToArr(v)); }
    void Field(const char* name, math::Quaternion& v) override { Put(name, QuatToArr(v)); }
    FBZZ_ENGINE_API void Field(const char* name, renderer::ParticleCurve& v) override;
    FBZZ_ENGINE_API void Field(const char* name, renderer::ParticleGradient& v) override;
    FBZZ_ENGINE_API void Field(const char* name, input::KeyCode& v) override;
    FBZZ_ENGINE_API void AssetField(const char* name, scene::ScriptAssetReference& value, scene::ScriptAssetType type) override;
    FBZZ_ENGINE_API void AssetListField(const char* name, std::vector<scene::ScriptAssetReference>& values, scene::ScriptAssetType type) override;
    FBZZ_ENGINE_API void ReferenceField(const char* name, scene::ScriptSerializedReference& value) override;

    FBZZ_ENGINE_API void UInt32Field(const char* name, uint32_t& v) override;
    FBZZ_ENGINE_API void DoubleField(const char* name, double& v) override;
    FBZZ_ENGINE_API void UInt32ListField(const char* name, std::vector<uint32_t>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<float>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<int>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<bool>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<std::string>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<math::Vector2>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<math::Vector3>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<math::Vector4>& values) override;

    FBZZ_ENGINE_API void BeginObject(const char* name) override;
    FBZZ_ENGINE_API void EndObject() override;

    [[nodiscard]] FBZZ_ENGINE_API std::size_t BeginObjectList(const char* name, std::size_t count) override;
    FBZZ_ENGINE_API void BeginObjectElement(std::size_t index) override;
    void EndObjectElement() override { EndObject(); }
    [[nodiscard]] FBZZ_ENGINE_API std::size_t EndObjectList() override;

protected:
    [[nodiscard]] toml::table& Current() { return *m_stack.back(); }

    /// @brief 挿入ポリシー (先勝ち/後勝ち) を一箇所に閉じる。
    template<typename T>
    void Put(const char* name, T&& value)
    {
        if (m_overwrite) {
            Current().insert_or_assign(PersistentKey(name), std::forward<T>(value));
        }
        else {
            Current().insert(PersistentKey(name), std::forward<T>(value));
        }
    }

private:
    bool m_overwrite = true; ///< true なら同名のキーを上書きし、false なら既存のキーを残す。
    std::vector<toml::table*> m_stack; ///< 書き込み中のテーブルの入れ子。末尾が現在のスコープ。
    std::vector<toml::array*> m_listStack; ///< 書き込み中の配列の入れ子。末尾が現在の配列。
};

/// @brief toml::table から値型フィールドを読み戻す。書き込み側と対称。
/// @note 対応するテーブルが無い入れ子は「欠損スコープ」として nullptr を積み、中のフィールドは呼び出し側の既定値のまま残す (古いファイルでも壊れない)。
class TomlReadReflector : public scene::IReflector {
public:
    explicit TomlReadReflector(const toml::table& table) { m_stack.push_back(&table); }

    [[nodiscard]] bool IsFileSerializer() const override { return true; }

    /// @brief 受け付けられない値 (未知の列挙名など) を TypeMismatches() へ `path.name: unknown name 'xyz'` の形で記録する。
    /// @note SetRecordTypeMismatches(true) の間だけ記録する。
    FBZZ_ENGINE_API void ReportInvalidValue(const char* name, std::string_view detail) override;

    /// @brief 型違いのキーを TypeMismatches() に記録するかを切り替える。
    /// @param[in] enabled true で記録する。値の読み込み結果 (型違いは無視して既定値を残す) は変わらない。
    /// @note 型違いを失敗として扱いたい読み込み (描画設定アセットなど) が、読み込みの後に一覧を見て拒否するための口。対象はスカラー・配列・入れ子のキーと、ListField / UInt32ListField の要素の型 (`rows[1]: expected string` の形)。配列の要素数は検査しない。
    void SetRecordTypeMismatches(bool enabled) { m_recordMismatches = enabled; }

    /// @brief 記録した型違いの一覧。各要素は `scene.shadow.mapResolution: expected integer` の形式。
    [[nodiscard]] const std::vector<std::string>& TypeMismatches() const { return m_mismatches; }

    FBZZ_ENGINE_API void Field(const char* name, float& v) override;
    FBZZ_ENGINE_API void Field(const char* name, int& v) override;
    FBZZ_ENGINE_API void Field(const char* name, bool& v) override;
    FBZZ_ENGINE_API void Field(const char* name, std::string& v) override;
    void Field(const char* name, math::Vector2& v) override { v = ArrToVec2(FindArray(name), v); }
    void Field(const char* name, math::Vector3& v) override { v = ArrToVec3(FindArray(name), v); }
    void Field(const char* name, math::Vector4& v) override { v = ArrToVec4(FindArray(name), v); }
    void Field(const char* name, math::Quaternion& v) override { v = ArrToQuat(FindArray(name), v); }
    FBZZ_ENGINE_API void Field(const char* name, renderer::ParticleCurve& v) override;
    FBZZ_ENGINE_API void Field(const char* name, renderer::ParticleGradient& v) override;
    FBZZ_ENGINE_API void Field(const char* name, input::KeyCode& v) override;
    FBZZ_ENGINE_API void AssetField(const char* name, scene::ScriptAssetReference& value, scene::ScriptAssetType type) override;
    FBZZ_ENGINE_API void AssetListField(const char* name, std::vector<scene::ScriptAssetReference>& values, scene::ScriptAssetType type) override;
    FBZZ_ENGINE_API void ReferenceField(const char* name, scene::ScriptSerializedReference& value) override;

    FBZZ_ENGINE_API void UInt32Field(const char* name, uint32_t& v) override;
    FBZZ_ENGINE_API void DoubleField(const char* name, double& v) override;
    FBZZ_ENGINE_API void UInt32ListField(const char* name, std::vector<uint32_t>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<float>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<int>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<bool>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<std::string>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<math::Vector2>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<math::Vector3>& values) override;
    FBZZ_ENGINE_API void ListField(const char* name, std::vector<math::Vector4>& values) override;

    FBZZ_ENGINE_API void BeginObject(const char* name) override;
    FBZZ_ENGINE_API void EndObject() override;

    [[nodiscard]] FBZZ_ENGINE_API std::size_t BeginObjectList(const char* name, std::size_t count) override;
    FBZZ_ENGINE_API void BeginObjectElement(std::size_t index) override;
    void EndObjectElement() override { EndObject(); }
    [[nodiscard]] FBZZ_ENGINE_API std::size_t EndObjectList() override;

protected:
    [[nodiscard]] const toml::table* Current() const { return m_stack.back(); }
    [[nodiscard]] FBZZ_ENGINE_API const toml::node*  FindNode(const char* fallback) const;
    [[nodiscard]] FBZZ_ENGINE_API const toml::array* FindArray(const char* fallback) const;

private:
    /// @brief 配列 name を 1 要素ずつ読み直して values へ入れる (配列が無ければ変えない)。
    /// @param[in] readElement (const toml::node&, 要素番号) から要素を作る関数。
    template<typename T, typename ReadElement>
    void ReadList(const char* name, std::vector<T>& values, ReadElement&& readElement);

    /// @brief 記録が有効なら、現在のスコープ内の name が expected 型でないことを一覧へ足す。
    void NoteMismatch(const char* name, const char* expected) const;
    /// @brief 記録が有効なら、現在のスコープ内の配列 name の index 番目が expected 型でないことを一覧へ足す。
    void NoteElementMismatch(const char* name, std::size_t index, const char* expected) const;
    /// @brief 記録が有効なら、現在のスコープのパスと永続キー key を前置した message を一覧へ足す。
    /// @param[in] key 永続キー。空ならスコープのパスだけを前置する。
    void Note(const std::string& key, const std::string& message) const;

    std::vector<const toml::table*> m_stack; ///< 読み込み中のテーブルの入れ子。末尾が現在のスコープ。
    std::vector<const toml::array*> m_listStack; ///< 読み込み中の配列の入れ子。末尾が現在の配列。
    std::vector<std::string> m_path; ///< 入れ子スコープの名前。m_stack の 2 段目以降と対応する。
    std::vector<std::string> m_listNames; ///< 開いている配列の名前。m_listStack と対応する。
    mutable std::vector<std::string> m_mismatches; ///< 型違いのキー。FindArray (const) からも足すため mutable。
    bool m_recordMismatches = false; ///< true の間だけ m_mismatches へ記録する。
};

} // namespace fbzz::util
