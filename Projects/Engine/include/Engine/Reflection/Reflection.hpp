/// @file    Reflection.hpp
/// @brief   Component・DataAsset・Script 共通の反射契約とフィールド宣言。
/// @author  Hasegawa Jin
/// @date    2026-06-29
///
/// @note 従来は外部ツール (FBZZ Header Tool / FHT) がフィールド宣言マクロを走査し .generated.hpp に Reflect() を
/// @note 吐き出していた (生成漏れフットガン・1 スクリプト = 3 ファイル・リポジトリ外ツール依存)。
/// @note 本ヘッダは __COUNTER__ ベースのタグディスパッチで、フィールド宣言と同じ場所から Reflect() を生成する。
/// @note 外部ツールも .generated.hpp も不要になり、フィールドを 1 行足すだけで Inspector とシリアライズが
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
    virtual void Reflect(IReflector& reflector) = 0;
};

class ScriptSerializableFactory {
public:
    using Factory = std::function<std::unique_ptr<IScriptSerializable>()>;

    FBZZ_ENGINE_API static bool Register(std::string_view typeName, Factory factory);
    FBZZ_ENGINE_API static std::unique_ptr<IScriptSerializable> Create(std::string_view typeName);
    FBZZ_ENGINE_API static std::vector<std::string> RegisteredTypeNames();
    FBZZ_ENGINE_API static void UnregisterAll();
};

struct ScriptSerializedReference {
    std::string type;
    std::unique_ptr<IScriptSerializable> value;
    std::string preservedFieldsToml;

    FBZZ_ENGINE_API bool SetType(std::string_view typeName);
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
        Slider,   ///< @note FloatRange / IntRange を塗りつぶしゲージではなく素のスライダーで描く。旧手書き Inspector の SliderInt / SliderFloat と見た目を揃えるための指定。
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

    [[nodiscard]] const char* PersistentKey(const char* fallback) const
    {
        return m_persistentKey.empty() ? fallback : m_persistentKey.c_str();
    }

    [[nodiscard]] const char* DisplayName(const char* fallback) const
    {
        return m_displayName.empty() ? fallback : m_displayName.c_str();
    }

    void SetFieldVisible(bool visible) { m_fieldVisible = visible; }
    void SetFieldEnabled(bool enabled) { m_fieldEnabled = enabled; }
    void SetFieldReadOnly(bool readOnly) { m_fieldReadOnly = readOnly; }
    void SetFieldHidden(bool hidden) { m_fieldHidden = hidden; }
    void SetFieldHint(FieldHint hint) { m_fieldHint = hint; }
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
    void SetFileExtensions(std::string_view extensions)
    {
        m_fileExtensions = extensions;
        m_fieldHint = FieldHint::File;
    }
    void SetFixedList(bool fixed) { m_fixedList = fixed; }
    void SetPreviousFieldKeys(const std::vector<std::string>& keys) { m_previousFieldKeys = keys; }
    /// @note 読み込みの最終参照パスだけ true にし、同一 GUID の未解決 wrapper を明示的に再接続する。
    void SetResolveObjectReferences(bool resolve) { m_resolveObjectReferences = resolve; }
    [[nodiscard]] bool ResolveObjectReferences() const { return m_resolveObjectReferences; }
    [[nodiscard]] const std::vector<std::string>& PreviousFieldKeys() const { return m_previousFieldKeys; }

    [[nodiscard]] bool FieldVisible() const { return m_fieldVisible && !m_fieldHidden; }
    [[nodiscard]] bool FieldEnabled() const { return m_fieldEnabled && !m_fieldReadOnly; }
    [[nodiscard]] bool FieldReadOnly() const { return m_fieldReadOnly; }
    [[nodiscard]] FieldHint CurrentFieldHint() const { return m_fieldHint; }
    [[nodiscard]] float FieldMin() const { return m_fieldMin; }
    [[nodiscard]] bool HasFieldMin() const { return m_hasFieldMin; }
    [[nodiscard]] float FieldMax() const { return m_fieldMax; }
    [[nodiscard]] bool HasFieldMax() const { return m_hasFieldMax; }
    [[nodiscard]] float FieldStep() const { return m_fieldStep; }
    [[nodiscard]] const std::string& FieldUnit() const { return m_fieldUnit; }
    [[nodiscard]] int FieldDecimals() const { return m_fieldDecimals; }
    [[nodiscard]] const std::string& FieldFormat() const { return m_fieldFormat; }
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
    [[nodiscard]] const std::string& FileExtensions() const { return m_fileExtensions; }
    [[nodiscard]] bool FixedList() const { return m_fixedList; }

    virtual void Field(const char* name, float& v) = 0;
    virtual void Field(const char* name, int& v) = 0;
    virtual void Field(const char* name, bool& v) = 0;
    virtual void Field(const char* name, math::Vector2& v) = 0;
    virtual void Field(const char* name, math::Vector3& v) = 0;
    virtual void Field(const char* name, math::Vector4& v) = 0;
    virtual void Field(const char* name, std::string& v) = 0;
    virtual void Field(const char* name, math::Quaternion& v) = 0;

    /// @note 参照型。デフォルト実装は非対応 Reflector へのフォールバック。
    virtual void Field(const char* name, EntityID& v) {}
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
    virtual void Field(const char* name, PrefabRef& v)  { Field(name, v.path); }
    /// @note DataAsset (純共有 ScriptableObject) 参照。既定は path 文字列をそのまま保存/復元するため TOML リフレクタは無変更でよい。
    /// @note Inspector の ImGuiReflector だけがアセットスロット UI を上書きする。
    virtual void Field(const char* name, DataAssetRef& v) { Field(name, v.path); }
    /// @note キー名ドロップダウン。
    virtual void Field(const char* name, input::KeyCode& v) {}
    /// @brief Script 用型付き Asset 参照。Serializer は GUID と path、Inspector は型フィルター付き slot を扱う。
    virtual void AssetField(const char* name,
                            ScriptAssetReference& v,
                            ScriptAssetType type)
    {
        (void)type;
        Field(name, v.path);
    }
    virtual void ListField(const char* name, std::vector<float>& values)
    {
        (void)name;
        (void)values;
    }
    virtual void ListField(const char* name, std::vector<int>& values)
    {
        (void)name;
        (void)values;
    }
    virtual void ListField(const char* name, std::vector<bool>& values)
    {
        (void)name;
        (void)values;
    }
    virtual void ListField(const char* name, std::vector<std::string>& values)
    {
        (void)name;
        (void)values;
    }
    virtual void ListField(const char* name, std::vector<math::Vector2>& values)
    {
        (void)name;
        (void)values;
    }
    virtual void ListField(const char* name, std::vector<math::Vector3>& values)
    {
        (void)name;
        (void)values;
    }
    virtual void ListField(const char* name, std::vector<math::Vector4>& values)
    {
        (void)name;
        (void)values;
    }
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
    virtual void AssetListField(const char* name,
                                std::vector<ScriptAssetReference>& values,
                                ScriptAssetType type)
    {
        (void)name;
        (void)values;
        (void)type;
    }
    virtual void ObjectField(const char* name, IScriptSerializable& value)
    {
        // BeginObject / EndObject へ委譲する。BeginObject を実装したリフレクタは入れ子化も自動的に手に入る。
        BeginObject(name);
        value.Reflect(*this);
        EndObject();
    }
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

    void ColorField(const char* name, math::Vector3& v)
    {
        BeginField(name, name);
        SetFieldHint(FieldHint::Color);
        Field(name, v);
        EndField();
    }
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
    virtual void FloatRange(const char* name, float& v, float min, float max)  { Field(name, v); }
    virtual void IntRange(const char* name, int& v, int min, int max)          { Field(name, v); }
    virtual void Enum(const char* name, int& v, std::span<const char* const> labels) { Field(name, v); }
    /// @brief 型付きオブジェクト参照スロット。typeName が非空ならその Script 型を持つ GameObject だけを受け付ける (Inspector のドロップ型チェック用)。
    /// @note 型指定はUIだけに使い、永続GUIDは通常参照と同じ経路で保持する。
    virtual void RefField(const char* name, EntityRef& v, const char* typeName)
    {
        (void)typeName;
        Field(name, v);
    }
    /// @brief 直前に描画したフィールドへ説明ツールチップを付ける (Inspector のみ表示、シリアライズ非対象)。
    virtual void Tooltip(const char* text) {}
    virtual void Group(const char* label) {}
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
    virtual void Readonly(const char* name, const std::string& v) {}
    virtual void Readonly(const char* name, float v)  {}
    virtual void Readonly(const char* name, int v)    {}
    /// @}

    /// @name 入れ子オブジェクト / 構造体配列
    /// @note ManagedScriptAdapter が Reflect() を override し、Inspector と保存 codec へ managed field を投影する。
    /// @{

    /// @brief BeginObject / EndObject で挟んだ範囲を 1 つの入れ子オブジェクトとして扱う。
    /// @note 既定実装は何もしない (= 親と同じ階層へフラット展開、未対応リフレクタと後方互換)。ObjectField でなくスコープ対なのは継承を要求しないため。ObjectField だと renderer::BloomSettings のような他層の構造体に Scene 層の interface が要り、RenderSettings.hpp が Script.hpp を include して依存方向が逆流する。
    virtual void BeginObject(const char* name) { (void)name; }
    virtual void EndObject() {}

    /// @brief 構造体の配列。現在の要素数を渡し、リフレクタが決めた新しい要素数を返す。
    /// @return 読み込みリフレクタは保存されていた要素数、Inspector は Add / Remove 後の要素数、書き込みリフレクタは受け取った値をそのまま返す。
    /// @note 呼び出し側は戻り値で vector を resize してから、要素ごとに BeginObjectElement / EndObjectElement で挟んで反映する。
    [[nodiscard]] virtual std::size_t BeginObjectList(const char* name, std::size_t count)
    {
        (void)name;
        return count;
    }
    virtual void BeginObjectElement(std::size_t index) { (void)index; }
    virtual void EndObjectElement() {}

    /// @brief 削除要求のインデックスを返す。要素数未満なら呼び出し側がその要素を erase する。
    /// @return 削除要求が無い場合は NO_REMOVE。
    /// @note 要素数の増加は BeginObjectList の戻り値 + resize で表せるが、途中の要素を消す操作は resize では表せない (必ず末尾が落ちる) ため、削除だけ別経路で伝える。
    static constexpr std::size_t NO_REMOVE = static_cast<std::size_t>(-1);
    [[nodiscard]] virtual std::size_t EndObjectList() { return NO_REMOVE; }

    /// @brief 時間 → 値 / 色のカーブ。Inspector は専用のキャンバスエディタを出す。
    /// @note 縦軸の最大値は SetFieldMax で伝える (未指定なら 1.0)。既定が no-op なのは未対応リフレクタでクラッシュさせないため。保存を伴うリフレクタ (TomlWrite/Read・Snapshot) は必ず override すること (落とすと Play/Stop で既定へ戻る)。
    virtual void Field(const char* name, renderer::ParticleCurve& v)
    {
        (void)name;
        (void)v;
    }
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
    std::string m_persistentKey;
    std::string m_displayName;
    bool m_fieldVisible = true;
    bool m_fieldEnabled = true;
    bool m_fieldReadOnly = false;
    bool m_fieldHidden = false;
    FieldHint m_fieldHint = FieldHint::Default;
    float m_fieldMin = 0.0f;
    bool m_hasFieldMin = false;
    float m_fieldMax = 0.0f;
    bool m_hasFieldMax = false;
    float m_fieldStep = 0.0f;
    std::string m_fieldUnit; ///< 数値の後ろに付ける単位の接尾辞。
    int m_fieldDecimals = -1; ///< 小数の表示桁数。負の値は指定なし。
    std::string m_fieldFormat; ///< 完全指定の printf 書式。空なら単位と桁数から作る。
    std::string m_fieldTooltip; ///< 宣言された説明文。空なら無し。
    std::string m_fileExtensions;
    bool m_fixedList = false;
    bool m_resolveObjectReferences = false;
    std::vector<std::string> m_previousFieldKeys;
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
