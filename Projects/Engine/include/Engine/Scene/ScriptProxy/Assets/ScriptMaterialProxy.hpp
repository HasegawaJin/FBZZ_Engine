/// @file    ScriptMaterialProxy.hpp
/// @brief   Scriptから共有Material参照とGameObject単位overrideを安全に操作する。
/// @author  Hasegawa Jin
/// @date    2026-06-01
#pragma once
#include <Engine/Api.hpp>
#include <Core/Util/Fnv1a.hpp>

#include <Engine/Reflection/References/EntityRef.hpp>
#include <Engine/Reflection/References/ScriptAssetRef.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <span>
#include <vector>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <string>
#include <string_view>

namespace fbzz::scene {

class Script;
struct MaterialSlot;
struct ScriptMaterialProxy;

/// @brief Shader property 名を constexpr hash へ変換する軽量 ID。
/// @note name も保持し、Shader reflection 検証と衝突時の照合に使う。
struct MaterialPropertyId {
    uint64_t hash = 0; ///< 名前で指定した材質プロパティを検索する際に使うハッシュ。
    std::string_view name; ///< 元のプロパティ名への非所有ビュー。

    /// @brief 空の ID を作る。
    constexpr MaterialPropertyId() = default;
    /// @brief プロパティ名から ID を作る。
    /// @param[in] propertyName プロパティ名。呼び出し側が寿命を保つこと。
    constexpr explicit MaterialPropertyId(std::string_view propertyName)
        : hash(Hash(propertyName))
        , name(propertyName)
    {
    }

    /// @brief ハッシュと名前がともに有効か返す。
    [[nodiscard]] constexpr bool IsValid() const { return hash != 0 && !name.empty(); }

private:
    /// @brief 名前を FNV-1a 64 ビットでハッシュする。
    /// @param[in] value ハッシュする名前。
    [[nodiscard]] static constexpr uint64_t Hash(std::string_view value)
    {
        uint64_t result = ::fbzz::util::FNV1A_64_OFFSET_BASIS;
        for (const char c : value) {
            result ^= static_cast<uint8_t>(c);
            result *= ::fbzz::util::FNV1A_64_PRIME;
        }
        return result;
    }
};

/// @brief MaterialComponent を DLL 境界へ公開しない opaque runtime handle。
/// @note slot は submesh 番号に対応する。SkinnedMeshRenderer は 1 GameObject で
/// @note モデル全体を描くため、submesh ごとの見た目はこの slot で指定する。
class MaterialInstance {
public:
    /// @brief 既定の状態で作る。
    MaterialInstance() = default;
    /// @brief 参照先のスロットを解決できるか返す。
    [[nodiscard]] FBZZ_ENGINE_API bool IsValid() const;
    /// @brief 材質のシェーダーが指定プロパティを持つか返す。
    /// @param[in] property 確認するプロパティ。
    [[nodiscard]] FBZZ_ENGINE_API bool HasProperty(MaterialPropertyId property) const;

    /// @brief 材質プロパティへ float 値を上書きとして設定する。
    /// @param[in] property 対象のプロパティ。
    /// @param[in] value 設定する値。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetFloat(MaterialPropertyId property, float value) const;
    /// @brief 材質プロパティへ int 値を上書きとして設定する。
    /// @param[in] property 対象のプロパティ。
    /// @param[in] value 設定する値。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetInt(MaterialPropertyId property, int value) const;
    /// @brief 材質プロパティへ uint32_t 値を上書きとして設定する。
    /// @param[in] property 対象のプロパティ。
    /// @param[in] value 設定する値。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetUInt(MaterialPropertyId property, uint32_t value) const;
    /// @brief 材質プロパティへ bool 値を上書きとして設定する。
    /// @param[in] property 対象のプロパティ。
    /// @param[in] value 設定する値。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetBool(MaterialPropertyId property, bool value) const;
    /// @brief 材質プロパティへ Vector2 値を上書きとして設定する。
    /// @param[in] property 対象のプロパティ。
    /// @param[in] value 設定する値。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetVector2(MaterialPropertyId property, const math::Vector2& value) const;
    /// @brief 材質プロパティへ Matrix4 値を上書きとして設定する。
    /// @param[in] property 対象のプロパティ。
    /// @param[in] value 設定する値。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetMatrix(MaterialPropertyId property, const math::Matrix4& value) const;
    /// @brief 配列・行列・整数ベクトルなどのプロパティへ値列を設定する。
    /// @param[in] property 対象のプロパティ。
    /// @param[in] values 設定する値列。
    /// @note 配列・任意サイズの行列・整数ベクトル用。要素順は配列順、行列は行優先でパディング不要。
    /// @return Reflection 未取得・型/要素数/範囲不一致は false。既存値は変更しない。
    FBZZ_ENGINE_API bool SetValues(MaterialPropertyId property, std::span<const double> values) const;
    /// @brief 材質プロパティへ Vector3 値を上書きとして設定する。
    /// @param[in] property 対象のプロパティ。
    /// @param[in] value 設定する値。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetVector3(MaterialPropertyId property, const math::Vector3& value) const;
    /// @brief 材質プロパティへ Vector4 値を上書きとして設定する。
    /// @param[in] property 対象のプロパティ。
    /// @param[in] value 設定する値。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetVector4(MaterialPropertyId property, const math::Vector4& value) const;
    /// @brief 材質プロパティへ 色 (Vector4) 値を上書きとして設定する。
    /// @param[in] property 対象のプロパティ。
    /// @param[in] value 設定する値。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetColor(MaterialPropertyId property, const math::Vector4& value) const;
    /// @brief 材質プロパティへテクスチャ参照を設定する。
    /// @param[in] property 対象のプロパティ。
    /// @param[in] texture 設定するテクスチャ参照。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetTexture(MaterialPropertyId property, const TextureRef& texture) const;
    /// @brief 材質プロパティへ実行時のテクスチャを設定する。
    /// @param[in] property 対象のプロパティ。
    /// @param[in] texture 割り当てる GPU テクスチャのハンドル。
    /// @param[in] resourceEpoch ハンドルが有効な資源世代。
    /// @note 検証済みの一時テクスチャを割り当てる。呼び出し側が GPU 資源の寿命を管理し、スロットはハンドルを保存しない。
    FBZZ_ENGINE_API bool SetRuntimeTexture(MaterialPropertyId property, renderer::ResourceHandle<renderer::TextureTag> texture,
        renderer::ResourceEpoch resourceEpoch) const;

    /// @brief 材質プロパティの float 値を取得する。
    /// @param[in] property 対象のプロパティ。
    /// @param[out] value 取得した値。失敗時は変更しない。
    /// @return 取得できたら true。
    FBZZ_ENGINE_API bool TryGetFloat(MaterialPropertyId property, float& value) const;
    /// @brief 材質プロパティの int 値を取得する。
    /// @param[in] property 対象のプロパティ。
    /// @param[out] value 取得した値。失敗時は変更しない。
    /// @return 取得できたら true。
    FBZZ_ENGINE_API bool TryGetInt(MaterialPropertyId property, int& value) const;
    /// @brief 材質プロパティの uint32_t 値を取得する。
    /// @param[in] property 対象のプロパティ。
    /// @param[out] value 取得した値。失敗時は変更しない。
    /// @return 取得できたら true。
    FBZZ_ENGINE_API bool TryGetUInt(MaterialPropertyId property, uint32_t& value) const;
    /// @brief 材質プロパティの bool 値を取得する。
    /// @param[in] property 対象のプロパティ。
    /// @param[out] value 取得した値。失敗時は変更しない。
    /// @return 取得できたら true。
    FBZZ_ENGINE_API bool TryGetBool(MaterialPropertyId property, bool& value) const;
    /// @brief 材質プロパティの Vector2 値を取得する。
    /// @param[in] property 対象のプロパティ。
    /// @param[out] value 取得した値。失敗時は変更しない。
    /// @return 取得できたら true。
    FBZZ_ENGINE_API bool TryGetVector2(MaterialPropertyId property, math::Vector2& value) const;
    /// @brief 材質プロパティの Matrix4 値を取得する。
    /// @param[in] property 対象のプロパティ。
    /// @param[out] value 取得した値。失敗時は変更しない。
    /// @return 取得できたら true。
    FBZZ_ENGINE_API bool TryGetMatrix(MaterialPropertyId property, math::Matrix4& value) const;
    /// @brief 値列のプロパティの値を取得する。
    /// @param[in] property 対象のプロパティ。
    /// @param[out] values 取得した値列。
    /// @return 未設定・型/要素数不一致は false。出力は未変更。
    FBZZ_ENGINE_API bool TryGetValues(MaterialPropertyId property, std::vector<double>& values) const;
    /// @brief 値列のプロパティの要素数を取得する。
    /// @param[in] property 対象のプロパティ。
    /// @param[out] count 要素数。
    /// @return 未設定・型/要素数/範囲不一致は false。出力は未変更。値列の変換・確保は行わない。
    FBZZ_ENGINE_API bool TryGetValueCount(MaterialPropertyId property, size_t& count) const;
    /// @brief 材質プロパティの Vector3 値を取得する。
    /// @param[in] property 対象のプロパティ。
    /// @param[out] value 取得した値。失敗時は変更しない。
    /// @return 取得できたら true。
    FBZZ_ENGINE_API bool TryGetVector3(MaterialPropertyId property, math::Vector3& value) const;
    /// @brief 材質プロパティの Vector4 値を取得する。
    /// @param[in] property 対象のプロパティ。
    /// @param[out] value 取得した値。失敗時は変更しない。
    /// @return 取得できたら true。
    FBZZ_ENGINE_API bool TryGetVector4(MaterialPropertyId property, math::Vector4& value) const;
    /// @brief 材質プロパティの 色 (Vector4) 値を取得する。
    /// @param[in] property 対象のプロパティ。
    /// @param[out] value 取得した値。失敗時は変更しない。
    /// @return 取得できたら true。
    FBZZ_ENGINE_API bool TryGetColor(MaterialPropertyId property, math::Vector4& value) const;
    /// @brief 材質プロパティのテクスチャ参照を取得する。
    /// @param[in] property 対象のプロパティ。
    /// @param[out] texture 取得したテクスチャ参照。失敗時は変更しない。
    /// @return 取得できたら true。
    FBZZ_ENGINE_API bool TryGetTexture(MaterialPropertyId property, TextureRef& texture) const;

    /// @brief プロパティの上書きを外し、共有材質の値へ戻す。
    /// @param[in] property 対象のプロパティ。
    /// @return 外せたら true。
    FBZZ_ENGINE_API bool ClearOverride(MaterialPropertyId property) const;
    /// @brief スロットのプロパティの上書きをすべて外す。
    /// @return 外せたら true。
    FBZZ_ENGINE_API bool ClearAllOverrides() const;
    /// @brief 両面描画の有無を設定する。
    /// @param[in] doubleSided true なら両面を描く。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetDoubleSided(bool doubleSided) const;
    /// @brief 描画キューの順位を設定する。
    /// @param[in] renderQueue 描画キュー値。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetRenderQueue(int32_t renderQueue) const;

private:
    friend struct ScriptMaterialProxy;
    enum class PropertyKind { FLOAT, INT, VECTOR3, VECTOR4, TEXTURE, UINT, BOOL, VECTOR2, MATRIX };
    /// @brief スクリプトと対象・スロットから操作ハンドルを作る。
    /// @param[in] owner 実行スコープを照合する Script。
    /// @param[in] target 材質を持つ対象。
    /// @param[in] slot サブメッシュに対応するスロット番号。
    MaterialInstance(Script* owner, EntityRef target, uint32_t slot)
        : m_script(owner), m_target(target), m_slot(slot) {}
    /// @brief 対象のスロットを解決する。
    /// @param[in] ensure true なら無いときに作る。
    /// @return MaterialSlot* (DLL 境界へ型を出さないため void*)。
    [[nodiscard]] FBZZ_ENGINE_API void* ResolveComponent(bool ensure) const;
    /// @brief スロットを所有する MaterialComponent を解決する。
    /// @param[in] ensure true なら無いときに作る。
    /// @return スロットを所有する MaterialComponent。コンポーネント全体の操作に使う。
    [[nodiscard]] FBZZ_ENGINE_API struct MaterialComponent* ResolveOwner(bool ensure) const;
    /// @brief 共有材質へ書けるスロットを解決する。
    /// @param[in] property 診断に使うプロパティ。
    /// @return スロットと共有材質を解決できれば非所有ポインター。操作対象が無効なら nullptr。
    [[nodiscard]] MaterialSlot* ResolveAssetSlot(MaterialPropertyId property) const;
    struct ReflectedSlot;
    /// @brief シェーダー反射を確認したスロットを解決する。
    /// @param[in] property 確認するプロパティ。
    /// @return シェーダー確認後も同じ材質を指すスロットと、その反射情報。
    [[nodiscard]] ReflectedSlot ResolveReflectedSlot(MaterialPropertyId property) const;
    /// @brief プロパティの存在と型を検証する。
    /// @param[in] property 確認するプロパティ。
    /// @param[in] kind 期待する型。
    [[nodiscard]] FBZZ_ENGINE_API bool ValidateProperty(MaterialPropertyId property, PropertyKind kind) const;
    /// @brief プロパティの元の名前を返す。
    /// @param[in] component ResolveComponent の結果。
    /// @param[in] property 対象のプロパティ。
    [[nodiscard]] FBZZ_ENGINE_API const std::string& ResolvePropertyName(void* component,
                                                        MaterialPropertyId property) const;
    Script* m_script = nullptr; ///< 材質操作で実行スコープを照合する、非所有の Script 参照。
    EntityRef m_target; ///< 材質を変更する対象オブジェクトの参照。
    uint32_t m_slot = 0; ///< 対象オブジェクトで操作する材質スロットの番号。
};

/// @brief Scriptから共有Material参照とGameObject単位overrideを安全に操作する。
struct ScriptMaterialProxy {
    Script* script = nullptr; ///< 材質操作で実行スコープを照合する、非所有の Script 参照。

    /// @brief 自身の材質スロットの操作ハンドルを返す。
    /// @param[in] slot サブメッシュに対応するスロット番号。
    [[nodiscard]] FBZZ_ENGINE_API MaterialInstance Instance(uint32_t slot = 0) const;
    /// @brief 指定対象の材質スロットの操作ハンドルを返す。
    /// @param[in] target 対象のオブジェクト。
    /// @param[in] slot サブメッシュに対応するスロット番号。
    [[nodiscard]] FBZZ_ENGINE_API MaterialInstance Instance(EntityRef target, uint32_t slot = 0) const;

    /// @brief 共有 .mat 参照の割当だけを行う。runtime property 変更は Instance() へ分離する。
    /// @param[in] material 割り当てる共有材質。
    /// @param[in] slot スロット番号。
    FBZZ_ENGINE_API bool SetSharedMaterial(const MaterialRef& material, uint32_t slot = 0) const;
    /// @brief 指定対象へ共有 .mat 参照を割り当てる。
    /// @param[in] target 対象のオブジェクト。
    /// @param[in] material 割り当てる共有材質。
    /// @param[in] slot スロット番号。
    FBZZ_ENGINE_API bool SetSharedMaterial(EntityRef target,
                           const MaterialRef& material,
                           uint32_t slot = 0) const;
};

}
