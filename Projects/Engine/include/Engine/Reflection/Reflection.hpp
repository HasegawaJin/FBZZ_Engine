/// @file    Reflection.hpp
/// @brief   Component・DataAsset・Script 共通の反射契約とフィールド宣言。
/// @author  Hasegawa Jin
/// @date    2026-06-29
///
/// @note __COUNTER__ ベースのタグディスパッチで、フィールド宣言と同じ場所から Reflect() を生成する。
/// @note 外部ツールや .generated.hpp は要らず、フィールドを 1 行足すだけで Inspector とシリアライズが
/// @note 自動追従する。
#pragma once
#include <string>
#include <Engine/Api.hpp>
#include <Engine/Reflection/References/EntityRef.hpp>
#include <Engine/Reflection/References/ObjectReference.hpp>
#include <Engine/Reflection/References/PrefabRef.hpp>
#include <Engine/Reflection/References/DataAssetRef.hpp>
#include <Engine/Reflection/References/ScriptAssetRef.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleCurve.hpp>
#include <Engine/Reflection/References/Ref.hpp>
#include <Engine/Input/KeyCode.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>


namespace fbzz::scene {
struct IReflector;
/// @brief Script 内のネスト値型が同じ Reflect 経路へ参加するための最小 interface。
struct IScriptSerializable {
    virtual ~IScriptSerializable() = default;
    /// @brief 値型の全フィールドをリフレクターへ渡す。
    /// @param[in,out] reflector 保存・読み込み・表示のいずれかを担うビジター。
    virtual void Reflect(IReflector& reflector) = 0;
};

class ScriptSerializableFactory {
public:
    using Factory = std::function<std::unique_ptr<IScriptSerializable>()>;

    /// @brief 型名と生成関数を登録する。同じ型名があれば置き換える。
    /// @param[in] typeName Script 内のネスト値型の名前。
    /// @param[in] factory 型の実体を作る関数。
    /// @return 登録できたら true。名前が空か生成関数が空なら false。
    FBZZ_ENGINE_API static bool Register(std::string_view typeName, Factory factory);
    /// @brief 型名から実体を作る。
    /// @param[in] typeName 登録済みの型名。
    /// @return 生成した実体。未登録なら null。
    FBZZ_ENGINE_API static std::unique_ptr<IScriptSerializable> Create(std::string_view typeName);
    /// @brief 登録済みの型名の一覧を返す。
    FBZZ_ENGINE_API static std::vector<std::string> RegisteredTypeNames();
};

struct ScriptSerializedReference {
    std::string type; ///< Script の型名。ScriptSerializableFactory に登録した名前。
    std::unique_ptr<IScriptSerializable> value; ///< 型名から生成した値。型が未登録なら null。
    std::string preservedFieldsToml; ///< 型が未登録のときも失われないよう保持する、フィールドの TOML 断片。

    /// @brief 型名を設定し、実体を作る。同じ型で実体があれば何もしない。
    /// @param[in] typeName 設定する型名。
    /// @return 設定できたら true。未登録の型名なら false で、状態は変わらない。成功時は保存済みの断片を捨てる。
    FBZZ_ENGINE_API bool SetType(std::string_view typeName);
    /// @brief 型名・実体・保存済みの断片をすべて空にする。
    FBZZ_ENGINE_API void Clear();
};


/// @brief Component・DataAsset・Script の Inspector と保存に共通のビジター。
/// @note Inspector が ImGui でフィールドを表示・編集し、SceneSerializer が JSON との相互変換で実装する。
struct IReflector {
    enum class FieldHint {
        Default,
        Color,
        File,
        AudioBus, ///< @note ミキサーバス名。Inspector は ProjectSettings のバス一覧をドロップダウンで出す。綴りミスは Master へ黙って落ちるため自由入力のまま。
        Slider,   ///< @note FloatRange / IntRange を塗りつぶしゲージではなく素のスライダーで描く。ImGui の SliderInt / SliderFloat と見た目を揃えるための指定。
    };

    virtual ~IReflector() = default;

    /// @brief Reflect 宣言の永続キーと Inspector 表示名を分離するため、各 Field 直前に呼ばれる。
    /// @note 表示名を変更しても Scene / Prefab の保存キーが変わらないようにするため。
    void BeginField(const char* persistentKey, const char* displayName)
    {
        m_persistentKey = persistentKey ? persistentKey : "";
        m_displayName = displayName ? displayName : m_persistentKey;
        m_fieldVisible = true;
        m_fieldEnabled = true;
        m_fieldReadOnly = false;
        m_fieldHidden = false;
        m_fieldHint = FieldHint::Default;
        m_fieldMin = 0.0f;
        m_hasFieldMin = false;
        m_fieldMax = 0.0f;
        m_hasFieldMax = false;
        m_fieldStep = 0.0f;
        m_fieldUnit.clear();
        m_fieldDecimals = -1;
        m_fieldFormat.clear();
        m_fieldTooltip.clear();
        m_fileExtensions.clear();
        m_fixedList = false;
        m_previousFieldKeys.clear();
    }

    /// @brief 保存キーを返す。
    /// @param[in] fallback BeginField で指定が無いときに使うキー。
    [[nodiscard]] const char* PersistentKey(const char* fallback) const
    {
        return m_persistentKey.empty() ? fallback : m_persistentKey.c_str();
    }

    /// @brief 表示名を返す。
    /// @param[in] fallback BeginField で指定が無いときに使う表示名。
    [[nodiscard]] const char* DisplayName(const char* fallback) const
    {
        return m_displayName.empty() ? fallback : m_displayName.c_str();
    }

    /// @brief 現在のフィールドを Inspector に出すかを設定する。
    /// @param[in] visible false なら出さない。
    void SetFieldVisible(bool visible) { m_fieldVisible = visible; }
    /// @brief 現在のフィールドを編集できるかを設定する。
    /// @param[in] enabled false なら編集できない。
    void SetFieldEnabled(bool enabled) { m_fieldEnabled = enabled; }
    /// @brief 現在のフィールドを読み取り専用にするかを設定する。
    /// @param[in] readOnly true なら編集できない。
    void SetFieldReadOnly(bool readOnly) { m_fieldReadOnly = readOnly; }
    /// @brief 現在のフィールドを隠すかを設定する。
    /// @param[in] hidden true なら Inspector に出さない。
    void SetFieldHidden(bool hidden) { m_fieldHidden = hidden; }
    /// @brief 現在のフィールドの描画ヒントを設定する。
    /// @param[in] hint 描画方法。
    void SetFieldHint(FieldHint hint) { m_fieldHint = hint; }
    /// @brief 表示レンジの下限を設定する (数値の clamp ではない)。
    /// @param[in] minimum 下限。
    void SetFieldMin(float minimum)
    {
        m_fieldMin = minimum;
        m_hasFieldMin = true;
    }
    /// @brief 表示レンジの上限を設定する (数値の clamp ではない)。
    /// @note カーブの縦軸表示に使う。
    void SetFieldMax(float maximum)
    {
        m_fieldMax = maximum;
        m_hasFieldMax = true;
    }
    /// @brief ドラッグ編集の刻み幅を設定する。
    /// @param[in] step 刻み幅。0 なら指定なし。
    void SetFieldStep(float step) { m_fieldStep = step; }
    /// @brief 数値の表示に付ける単位の接尾辞 (例: " m"、"°")。値や保存内容は変えない。
    /// @note 書式文字列ではなく接尾辞だけを受け取る。'%' を含んでも Inspector 側で無害化する。
    void SetFieldUnit(std::string_view suffix) { m_fieldUnit = suffix; }
    /// @brief 小数の表示桁数。負の値は指定なし (Inspector の既定桁数)。
    void SetFieldDecimals(int decimals) { m_fieldDecimals = decimals; }
    /// @brief 数値の表示書式を printf 形式で丸ごと指定する。単位・桁数の指定より優先する。
    /// @note 変換指定をちょうど 1 つ含むこと (例: "-%.1f°"、"%d px")。値や保存内容は変えない。
    void SetFieldFormat(std::string_view format) { m_fieldFormat = format; }
    /// @brief 直前に宣言したフィールドの説明文。ゲージのように 1 行に複数のウィジェットを並べる描画が、自分でホバー範囲を決めるために読む。
    void SetFieldTooltip(std::string_view text) { m_fieldTooltip = text; }
    /// @brief File ヒントで選べる拡張子を設定し、描画ヒントを File にする。
    /// @param[in] extensions 拡張子の指定 (例: ".physmat")。
    void SetFileExtensions(std::string_view extensions)
    {
        m_fileExtensions = extensions;
        m_fieldHint = FieldHint::File;
    }
    /// @brief 配列の要素数を Inspector から増減できないようにするかを設定する。
    /// @param[in] fixed true なら増減できない。
    void SetFixedList(bool fixed) { m_fixedList = fixed; }
    /// @brief 読み込み時に探す旧キーを設定する。
    /// @param[in] keys 改名前の永続キー。
    void SetPreviousFieldKeys(const std::vector<std::string>& keys) { m_previousFieldKeys = keys; }
    /// @note 読み込みの最終参照パスだけ true にし、同一 GUID の未解決 wrapper を明示的に再接続する。
    void SetResolveObjectReferences(bool resolve) { m_resolveObjectReferences = resolve; }
    /// @brief GUID の参照をシーン内のオブジェクトへ解決するか。
    [[nodiscard]] bool ResolveObjectReferences() const { return m_resolveObjectReferences; }
    /// @brief 読み込み時に探す旧キーの一覧を返す。
    [[nodiscard]] const std::vector<std::string>& PreviousFieldKeys() const { return m_previousFieldKeys; }

    /// @brief 現在のフィールドを Inspector に出すか。隠す指定があれば false。
    [[nodiscard]] bool FieldVisible() const { return m_fieldVisible && !m_fieldHidden; }
    /// @brief 現在のフィールドを編集できるか。読み取り専用なら false。
    [[nodiscard]] bool FieldEnabled() const { return m_fieldEnabled && !m_fieldReadOnly; }
    /// @brief 現在のフィールドが読み取り専用か。
    [[nodiscard]] bool FieldReadOnly() const { return m_fieldReadOnly; }
    /// @brief 現在のフィールドの描画ヒントを返す。
    [[nodiscard]] FieldHint CurrentFieldHint() const { return m_fieldHint; }
    /// @brief 表示レンジの下限を返す。HasFieldMin が true のときだけ有効。
    [[nodiscard]] float FieldMin() const { return m_fieldMin; }
    /// @brief 表示レンジの下限が指定されているか。
    [[nodiscard]] bool HasFieldMin() const { return m_hasFieldMin; }
    /// @brief 表示レンジの上限を返す。HasFieldMax が true のときだけ有効。
    [[nodiscard]] float FieldMax() const { return m_fieldMax; }
    /// @brief 表示レンジの上限が指定されているか。
    [[nodiscard]] bool HasFieldMax() const { return m_hasFieldMax; }
    /// @brief ドラッグ編集の刻み幅を返す。0 なら指定なし。
    [[nodiscard]] float FieldStep() const { return m_fieldStep; }
    /// @brief 値の後ろに付ける単位の接尾辞を返す。
    [[nodiscard]] const std::string& FieldUnit() const { return m_fieldUnit; }
    /// @brief 小数の表示桁数を返す。負の値は指定なし。
    [[nodiscard]] int FieldDecimals() const { return m_fieldDecimals; }
    /// @brief 完全指定の printf 書式を返す。空なら指定なし。
    [[nodiscard]] const std::string& FieldFormat() const { return m_fieldFormat; }
    /// @brief 説明文を返す。空なら指定なし。
    [[nodiscard]] const std::string& FieldTooltip() const { return m_fieldTooltip; }

    /// @brief 宣言された書式・桁数・単位から、数値ウィジェットへ渡す printf 書式を作る。
    /// @param[in] defaultDecimals 桁数の宣言が無いときの小数桁数。負の値なら整数書式 ("%d")。
    /// @return 書式の完全指定があればそれ。無ければ "%.Nf" か "%d" に単位の接尾辞を足したもの。接尾辞の '%' は無害化する。
    [[nodiscard]] std::string NumberFormat(int defaultDecimals) const
    {
        if (!m_fieldFormat.empty()) {
            return m_fieldFormat;
        }
        std::string format;
        if (defaultDecimals < 0) {
            format = "%d";
        } else {
            const int decimals = m_fieldDecimals >= 0 ? m_fieldDecimals : defaultDecimals;
            format = "%." + std::to_string(decimals) + "f";
        }
        for (const char c : m_fieldUnit) {
            format += c;
            if (c == '%') {
                format += '%';
            }
        }
        return format;
    }
    /// @brief File ヒントで選べる拡張子の指定を返す。
    [[nodiscard]] const std::string& FileExtensions() const { return m_fileExtensions; }
    /// @brief 配列の要素数が固定か。
    [[nodiscard]] bool FixedList() const { return m_fixedList; }

    /// @brief float のフィールドを読み書きする。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 値。保存では読み、読み込みでは上書きする。
    virtual void Field(const char* name, float& v) = 0;
    /// @brief int のフィールドを読み書きする。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 値。保存では読み、読み込みでは上書きする。
    virtual void Field(const char* name, int& v) = 0;
    /// @brief bool のフィールドを読み書きする。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 値。保存では読み、読み込みでは上書きする。
    virtual void Field(const char* name, bool& v) = 0;
    /// @brief Vector2 のフィールドを読み書きする。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 値。保存では読み、読み込みでは上書きする。
    virtual void Field(const char* name, math::Vector2& v) = 0;
    /// @brief Vector3 のフィールドを読み書きする。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 値。保存では読み、読み込みでは上書きする。
    virtual void Field(const char* name, math::Vector3& v) = 0;
    /// @brief Vector4 のフィールドを読み書きする。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 値。保存では読み、読み込みでは上書きする。
    virtual void Field(const char* name, math::Vector4& v) = 0;
    /// @brief 文字列 のフィールドを読み書きする。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 値。保存では読み、読み込みでは上書きする。
    virtual void Field(const char* name, std::string& v) = 0;
    /// @brief Quaternion のフィールドを読み書きする。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 値。保存では読み、読み込みでは上書きする。
    virtual void Field(const char* name, math::Quaternion& v) = 0;

    /// @note 参照型。デフォルト実装は非対応 Reflector へのフォールバック。
    virtual void Field(const char* name, EntityID& v)
    {
        (void)name;
        (void)v;
    }
    /// @brief エンティティ参照のフィールドを読み書きする。GUID があれば ObjectReferenceField へ渡す。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 参照。
    virtual void Field(const char* name, EntityRef& v)
    {
        if (v.guid.empty()) {
            Field(name, v.id);
            return;
        }
        ObjectReference value{v.guid, v.id, v.sceneGeneration};
        ObjectReferenceField(name, value);
        v.guid = std::move(value.guid);
        v.id = value.id;
        v.sceneGeneration = value.sceneGeneration;
    }
    /// @brief Prefab 参照のフィールドを読み書きする。既定はパス文字列として扱う。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 参照。
    virtual void Field(const char* name, PrefabRef& v)  { Field(name, v.path); }
    /// @note DataAsset (純共有 ScriptableObject) 参照。既定は path 文字列をそのまま保存/復元するため TOML リフレクタは無変更でよい。
    /// @note Inspector の ImGuiReflector だけがアセットスロット UI を上書きする。
    virtual void Field(const char* name, DataAssetRef& v) { Field(name, v.path); }
    /// @note キー名ドロップダウン。
    virtual void Field(const char* name, input::KeyCode& v)
    {
        (void)name;
        (void)v;
    }
    /// @brief Script 用型付き Asset 参照。Serializer は GUID と path、Inspector は型フィルター付き slot を扱う。
    virtual void AssetField(const char* name,
                            ScriptAssetReference& v,
                            ScriptAssetType type)
    {
        (void)type;
        Field(name, v.path);
    }
    /// @brief float の配列を読み書きする。既定は何もしない。
    /// @param[in] name 保存キー。
    /// @param[in,out] values 要素。
    virtual void ListField(const char* name, std::vector<float>& values)
    {
        (void)name;
        (void)values;
    }
    /// @brief int の配列を読み書きする。既定は何もしない。
    /// @param[in] name 保存キー。
    /// @param[in,out] values 要素。
    virtual void ListField(const char* name, std::vector<int>& values)
    {
        (void)name;
        (void)values;
    }
    /// @brief bool の配列を読み書きする。既定は何もしない。
    /// @param[in] name 保存キー。
    /// @param[in,out] values 要素。
    virtual void ListField(const char* name, std::vector<bool>& values)
    {
        (void)name;
        (void)values;
    }
    /// @brief 文字列 の配列を読み書きする。既定は何もしない。
    /// @param[in] name 保存キー。
    /// @param[in,out] values 要素。
    virtual void ListField(const char* name, std::vector<std::string>& values)
    {
        (void)name;
        (void)values;
    }
    /// @brief Vector2 の配列を読み書きする。既定は何もしない。
    /// @param[in] name 保存キー。
    /// @param[in,out] values 要素。
    virtual void ListField(const char* name, std::vector<math::Vector2>& values)
    {
        (void)name;
        (void)values;
    }
    /// @brief Vector3 の配列を読み書きする。既定は何もしない。
    /// @param[in] name 保存キー。
    /// @param[in,out] values 要素。
    virtual void ListField(const char* name, std::vector<math::Vector3>& values)
    {
        (void)name;
        (void)values;
    }
    /// @brief Vector4 の配列を読み書きする。既定は何もしない。
    /// @param[in] name 保存キー。
    /// @param[in,out] values 要素。
    virtual void ListField(const char* name, std::vector<math::Vector4>& values)
    {
        (void)name;
        (void)values;
    }
    /// @brief エンティティ参照 の配列を読み書きする。既定は何もしない。
    /// @param[in] name 保存キー。
    /// @param[in,out] values 要素。
    virtual void ListField(const char* name, std::vector<EntityRef>& values)
    {
        (void)name;
        (void)values;
    }

    /// @name 32 ビット符号なし整数
    /// @note ImGuiID や IM_COL32 のように int の範囲を超える値を保存するための口。既定は int のフィールドへビットをそのまま写す。TOML など符号なしで保存できるリフレクタは override して 0 以上の整数として書く。
    /// @{
    virtual void UInt32Field(const char* name, uint32_t& v)
    {
        int stored = static_cast<int>(v);
        Field(name, stored);
        v = static_cast<uint32_t>(stored);
    }
    /// @brief uint32_t の配列を読み書きする。既定は int の配列へビットを写す。
    /// @param[in] name 保存キー。
    /// @param[in,out] values 要素。
    virtual void UInt32ListField(const char* name, std::vector<uint32_t>& values)
    {
        std::vector<int> stored;
        stored.reserve(values.size());
        for (const uint32_t value : values) {
            stored.push_back(static_cast<int>(value));
        }
        ListField(name, stored);
        values.clear();
        for (const int value : stored) {
            values.push_back(static_cast<uint32_t>(value));
        }
    }
    /// @}

    /// @name 倍精度浮動小数点
    /// @note 秒・tick の時刻のように float では桁が足りない値を保存するための口。既定は float のフィールドへ丸めて写すため、倍精度を保てるのは override したリフレクタ (TOML) だけ。
    /// @{
    virtual void DoubleField(const char* name, double& v)
    {
        float stored = static_cast<float>(v);
        Field(name, stored);
        v = static_cast<double>(stored);
    }
    /// @}
    /// @brief 型付きオブジェクト参照のリスト (Component の Reflect が使う)。
    /// @note 既定は型情報を落として通常のリストとして扱うため TOML 側は無変更で済む。Inspector だけが typeName でドロップ可否を判定する。
    virtual void RefListField(const char* name, std::vector<EntityRef>& values, const char* typeName)
    {
        (void)typeName;
        ListField(name, values);
    }
    /// @brief 型付き Asset 参照の配列を読み書きする。既定は何もしない。
    /// @param[in] name 保存キー。
    /// @param[in,out] values 参照の配列。
    /// @param[in] type 参照できるアセットの種類。
    virtual void AssetListField(const char* name,
                                std::vector<ScriptAssetReference>& values,
                                ScriptAssetType type)
    {
        (void)name;
        (void)values;
        (void)type;
    }
    /// @brief 入れ子の値型を読み書きする。BeginObject と EndObject で挟んで Reflect を呼ぶ。
    /// @param[in] name 保存キー。
    /// @param[in,out] value 対象の値型。
    virtual void ObjectField(const char* name, IScriptSerializable& value)
    {
        // BeginObject / EndObject へ委譲する。BeginObject を実装したリフレクタは入れ子化も自動的に手に入る。
        BeginObject(name);
        value.Reflect(*this);
        EndObject();
    }
    /// @brief 型名つきで保存される参照を読み書きする。既定は実体の Reflect だけを呼ぶ。
    /// @param[in] name 保存キー。
    /// @param[in,out] value 参照。
    virtual void ReferenceField(const char* name, ScriptSerializedReference& value)
    {
        (void)name;
        if (value.value) {
            value.value->Reflect(*this);
        }
    }

    /// @name 非仮想ヘルパー
    /// @note BeginField → SetFieldHint 等 → Field → EndField の手順を 1 呼び出しにまとめる。ヒントは BeginField でリセットされるため、手で書くと 1 箇所抜けただけで数値入力へ戻る。
    /// @note 保存キーは name のままなので r.Field から差し替えてもシーンのデータは変わらない。非仮想なのは vtable の並びを崩さないため。
    /// @{

    /// @brief BeginField で立てた保存キー・表示条件・ヒントを既定へ戻す。
    /// @note 状態は次の BeginField まで残る。戻し忘れると後続の Field が前のキーを引き継ぎ、TOML が同じキーへの二重挿入を黙って捨てるためエラーも警告もなく保存されなくなる。BeginField を直に呼んだら必ず呼ぶこと。
    void EndField() { BeginField(nullptr, nullptr); }

    /// @brief Vector3 を色として読み書きする。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 色。
    void ColorField(const char* name, math::Vector3& v)
    {
        BeginField(name, name);
        SetFieldHint(FieldHint::Color);
        Field(name, v);
        EndField();
    }
    /// @brief Vector4 を色として読み書きする。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 色 (RGBA)。
    void ColorField(const char* name, math::Vector4& v)
    {
        BeginField(name, name);
        SetFieldHint(FieldHint::Color);
        Field(name, v);
        EndField();
    }

    /// @brief 条件を満たすときだけ Inspector に出すフィールド。保存は条件によらず常に行う。
    /// @note 表示条件は「今この値が効くか」でしかなく、条件付き保存にするとモードを戻すだけで設定が消える。tooltip を受け取るのは Tooltip() が直前に描いた項目へ付くため。
    template<typename T>
    void FieldIf(const char* name, T& v, bool visible, const char* tooltip = nullptr)
    {
        BeginField(name, name);
        SetFieldVisible(visible);
        Field(name, v);
        if (visible && tooltip) {
            Tooltip(tooltip);
        }
        EndField();
    }

    /// @brief アセットパス欄。Inspector は extensions で絞ったピッカーとドロップ先を出す。
    /// @note 名前規約 (xxxPath) に頼らない理由: 同じ種類のアセットを 1 コンポーネントが複数持つ場合 (ボタンの状態別スプライト等)、規約に合う名前は 1 つしか作れない。
    void FileField(const char* name, std::string& v, const char* extensions,
                   const char* tooltip = nullptr)
    {
        BeginField(name, name);
        SetFileExtensions(extensions);
        Field(name, v);
        if (tooltip) {
            Tooltip(tooltip);
        }
        EndField();
    }
    /// @}

    /// @name 付加情報付き
    /// @note デフォルトは Field へフォールバックする。
    /// @{
    virtual void FloatRange(const char* name, float& v, float min, float max)
    {
        (void)min;
        (void)max;
        Field(name, v);
    }
    /// @brief 範囲つきの int を読み書きする。既定は Field と同じ。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 値。
    /// @param[in] min 下限。
    /// @param[in] max 上限。
    virtual void IntRange(const char* name, int& v, int min, int max)
    {
        (void)min;
        (void)max;
        Field(name, v);
    }
    /// @brief ラベルで選ぶ列挙値を読み書きする。既定は int の Field と同じ。
    /// @param[in] name 保存キー。
    /// @param[in,out] v 選択中の添字。
    /// @param[in] labels 選択肢のラベル。
    virtual void Enum(const char* name, int& v, std::span<const char* const> labels)
    {
        (void)labels;
        Field(name, v);
    }
    /// @brief 型付きオブジェクト参照スロット。typeName が非空ならその Script 型を持つ GameObject だけを受け付ける (Inspector のドロップ型チェック用)。
    /// @note 型指定はUIだけに使い、永続GUIDは通常参照と同じ経路で保持する。
    virtual void RefField(const char* name, EntityRef& v, const char* typeName)
    {
        (void)typeName;
        Field(name, v);
    }
    /// @brief 直前に描画したフィールドへ説明ツールチップを付ける (Inspector のみ表示、シリアライズ非対象)。
    virtual void Tooltip(const char* text) { (void)text; }
    /// @brief 折りたたみ可能な見出しを出す。Inspector だけが描く。
    /// @param[in] label 見出し。
    virtual void Group(const char* label) { (void)label; }
    /// @brief 折りたたまない区切り見出し。Inspector だけが描き、保存には影響しない。
    virtual void Section(const char* label) { (void)label; }
    /// @brief 直前の項目群への補足文。Inspector だけが描き、保存には影響しない。
    virtual void Remark(const char* text) { (void)text; }
    /// @brief ファイルへ保存・読み込みするリフレクタ (TOML など) か。
    /// @return Inspector や差分検出など、画面表示を伴うリフレクタは false。
    /// @note 表示専用の項目 (プリセットの選択、列挙値のコンボなど) を、保存先のキーに混ぜないための判定。
    [[nodiscard]] virtual bool IsFileSerializer() const { return false; }
    /// @brief 読み込んだ値が受け付けられない内容だったことを呼び出し側から伝える。
    /// @param[in] name   永続キー。
    /// @param[in] detail 受け付けられなかった値の文字列表現。
    /// @note 既定は何もしない。読み込み結果を検査するリフレクタ (TomlReadReflector) が一覧へ記録する。
    virtual void ReportInvalidValue(const char* name, std::string_view detail)
    {
        (void)name;
        (void)detail;
    }
    /// @brief 文字列の読み取り専用項目を表示する。Inspector だけが描く。
    /// @param[in] name 表示名。
    /// @param[in] v 表示する値。
    virtual void Readonly(const char* name, const std::string& v)
    {
        (void)name;
        (void)v;
    }
    /// @brief float の読み取り専用項目を表示する。Inspector だけが描く。
    /// @param[in] name 表示名。
    /// @param[in] v 表示する値。
    virtual void Readonly(const char* name, float v)
    {
        (void)name;
        (void)v;
    }
    /// @brief int の読み取り専用項目を表示する。Inspector だけが描く。
    /// @param[in] name 表示名。
    /// @param[in] v 表示する値。
    virtual void Readonly(const char* name, int v)
    {
        (void)name;
        (void)v;
    }
    /// @}

    /// @name 入れ子オブジェクト / 構造体配列
    /// @note ManagedScriptAdapter が Reflect() を override し、Inspector と保存 codec へ managed field を投影する。
    /// @{

    /// @brief BeginObject / EndObject で挟んだ範囲を 1 つの入れ子オブジェクトとして扱う。
    /// @note 既定実装は何もしない (= 親と同じ階層へフラット展開、未対応リフレクタと後方互換)。ObjectField でなくスコープ対なのは継承を要求しないため。ObjectField だと renderer::BloomSettings のような他層の構造体に Scene 層の interface が要り、RenderSettings.hpp が Script.hpp を include して依存方向が逆流する。
    virtual void BeginObject(const char* name) { (void)name; }
    /// @brief BeginObject で始めた入れ子を閉じる。
    virtual void EndObject() {}

    /// @brief 構造体の配列。現在の要素数を渡し、リフレクタが決めた新しい要素数を返す。
    /// @return 読み込みリフレクタは保存されていた要素数、Inspector は Add / Remove 後の要素数、書き込みリフレクタは受け取った値をそのまま返す。
    /// @note 呼び出し側は戻り値で vector を resize してから、要素ごとに BeginObjectElement / EndObjectElement で挟んで反映する。
    [[nodiscard]] virtual std::size_t BeginObjectList(const char* name, std::size_t count)
    {
        (void)name;
        return count;
    }
    /// @brief 配列の要素の範囲を始める。
    /// @param[in] index 要素の添字。
    virtual void BeginObjectElement(std::size_t index) { (void)index; }
    /// @brief BeginObjectElement で始めた要素の範囲を閉じる。
    virtual void EndObjectElement() {}

    /// @brief 削除要求のインデックスを返す。要素数未満なら呼び出し側がその要素を erase する。
    /// @return 削除要求が無い場合は NO_REMOVE。
    /// @note 要素数の増加は BeginObjectList の戻り値 + resize で表せるが、途中の要素を消す操作は resize では表せない (必ず末尾が落ちる) ため、削除だけ別経路で伝える。
    static constexpr std::size_t NO_REMOVE = static_cast<std::size_t>(-1);
    /// @brief 配列の削除要求を受け取る。
    [[nodiscard]] virtual std::size_t EndObjectList() { return NO_REMOVE; }

    /// @brief 時間 → 値 / 色のカーブ。Inspector は専用のキャンバスエディタを出す。
    /// @note 縦軸の最大値は SetFieldMax で伝える (未指定なら 1.0)。既定が no-op なのは未対応リフレクタでクラッシュさせないため。保存を伴うリフレクタ (TomlWrite/Read・Snapshot) は必ず override すること (落とすと Play/Stop で既定へ戻る)。
    virtual void Field(const char* name, renderer::ParticleCurve& v)
    {
        (void)name;
        (void)v;
    }
    /// @brief パーティクルのグラデーションを読み書きする。既定は何もしない。
    /// @param[in] name 保存キー。
    /// @param[in,out] v グラデーション。
    virtual void Field(const char* name, renderer::ParticleGradient& v)
    {
        (void)name;
        (void)v;
    }

    /// @brief 構造体配列の並び替え要求。EndObjectList の直後に呼ばれる。
    /// @note 戻り値 1 つでは「どこからどこへ」を運べないので削除とは別の経路にする。同じフレームで削除と並び替えが重なったら削除だけを通すこと (index がずれる)。
    [[nodiscard]] virtual bool ObjectListMove(std::size_t& from, std::size_t& to)
    {
        (void)from;
        (void)to;
        return false;
    }
    /// @brief 観測値の型を通知する。true の利用者だけが値の評価を要求する。
    /// @note 保存・復元・Undo は既定の false を使い、getter を一切呼ばない。
    virtual bool BeginObservation(const char* name, const char* type)
    {
        (void)name;
        (void)type;
        return false;
    }
    /// @brief 必須設定のメタデータ。保存・通常の Inspector 描画では何もしない。
    virtual void RequireReference(const char*, const EntityRef&, const char*) {}
    /// @note 保存は GUID のみ。未対応 Reflector は文字列として扱い、Scene/Inspector は一時 EntityID を補う。
    virtual void ObjectReferenceField(const char* name, ScriptObjectReference& value)
    {
        const std::string before = value.guid;
        Field(name, value.guid);
        if (value.guid != before) {
            value.id = EntityID::INVALID;
            value.sceneGeneration = 0;
        }
    }
    /// @brief 保存可能な GameObject 参照を Inspector の型制約付きで描画する。
    /// @note 保存・再対応は ObjectReferenceField へ委譲し、未対応 Reflector との互換性を保つ。
    virtual void TypedObjectReferenceField(const char* name, ObjectReference& value, const char* typeName)
    {
        (void)typeName;
        ObjectReferenceField(name, value);
    }
    /// @note 順序・重複・空 GUID の null スロット・欠損 GUID を保持する。
    virtual void ObjectReferenceListField(const char* name, std::vector<ScriptObjectReference>& values)
    {
        std::vector<std::string> guids;
        guids.reserve(values.size());
        for (const auto& value : values) {
            guids.push_back(value.guid);
        }
        ListField(name, guids);
        values.resize(guids.size());
        for (size_t index = 0; index < guids.size(); ++index) {
            if (values[index].guid != guids[index]) {
                values[index].id = EntityID::INVALID;
                values[index].sceneGeneration = 0;
            }
            values[index].guid = std::move(guids[index]);
        }
    }
    /// @}

private:
    std::string m_persistentKey; ///< 保存キー。Scene や Prefab へ書く名前で、表示名を変えても変わらない。
    std::string m_displayName; ///< Inspector に表示する名前。
    bool m_fieldVisible = true; ///< false なら Inspector に出さない。
    bool m_fieldEnabled = true; ///< false なら表示するが編集できない。
    bool m_fieldReadOnly = false; ///< true なら表示し、編集できない状態にする。
    bool m_fieldHidden = false; ///< true なら Inspector に出さない。
    FieldHint m_fieldHint = FieldHint::Default; ///< Inspector の描画方法の指定。
    float m_fieldMin = 0.0f; ///< 数値フィールドの下限。m_hasFieldMin が true のときだけ有効。
    bool m_hasFieldMin = false; ///< m_fieldMin が指定されたか。
    float m_fieldMax = 0.0f; ///< 数値フィールドの上限。m_hasFieldMax が true のときだけ有効。
    bool m_hasFieldMax = false; ///< m_fieldMax が指定されたか。
    float m_fieldStep = 0.0f; ///< ドラッグ編集の刻み幅。0 なら指定なし。
    std::string m_fieldUnit; ///< 数値の後ろに付ける単位の接尾辞。
    int m_fieldDecimals = -1; ///< 小数の表示桁数。負の値は指定なし。
    std::string m_fieldFormat; ///< 完全指定の printf 書式。空なら単位と桁数から作る。
    std::string m_fieldTooltip; ///< 宣言された説明文。空なら無し。
    std::string m_fileExtensions; ///< File ヒントで選べる拡張子の指定。
    bool m_fixedList = false; ///< true なら配列の要素数を Inspector から増減できない。
    bool m_resolveObjectReferences = false; ///< true なら GUID の参照をシーン内のオブジェクトへ解決する。
    std::vector<std::string> m_previousFieldKeys; ///< 読み込み時に、改名前のキーを探すための旧キー一覧。
};


/// @brief どの値も読み書きしない IReflector。必要なフィールドだけを override する走査 (参照の収集・検証など) の土台。
/// @note 純粋仮想の基本型 8 つを何もしない実装にする。EntityID / EntityRef / リスト系は IReflector の既定のままで、必要な型だけ派生で上書きする。
struct NullReflector : IReflector {
    void Field(const char*, float&) override {}
    void Field(const char*, int&) override {}
    void Field(const char*, bool&) override {}
    void Field(const char*, math::Vector2&) override {}
    void Field(const char*, math::Vector3&) override {}
    void Field(const char*, math::Vector4&) override {}
    void Field(const char*, std::string&) override {}
    void Field(const char*, math::Quaternion&) override {}
};

namespace detail {

/// @brief T が `FbzzAsType` による Script 型検索へ参加するか。
/// @note managed Script adapter とその C++ 基底型の検索経路を選ぶ。
template<typename T, typename = void>
inline constexpr bool kIsScriptQueryable = false;
template<typename T>
inline constexpr bool kIsScriptQueryable<
    T, std::void_t<decltype(std::declval<const T&>().FbzzAsType(std::string_view{}))>> = true;

} // namespace detail

} // namespace fbzz::scene
