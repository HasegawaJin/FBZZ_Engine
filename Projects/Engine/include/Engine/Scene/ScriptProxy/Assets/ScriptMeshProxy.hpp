/// @file    ScriptMeshProxy.hpp
/// @brief   Script から MeshRenderer / SkinnedMeshRenderer を操作するショートハンド。
/// @author  Hasegawa Jin
/// @date    2026-06-23

/// @note MeshRenderer のメッシュ指定、SkinnedMeshRenderer のモデル指定、手続きメッシュの取り外しと材質指定を受け持つ。
#pragma once
#include <Engine/Api.hpp>

#include <string_view>

namespace fbzz::scene {

class GameObject;
class Script;

/// @brief Script から MeshRenderer / SkinnedMeshRenderer を操作するショートハンド。
struct ScriptMeshProxy {
    Script* script = nullptr; ///< メッシュ操作で実行スコープを照合する、非所有の Script 参照。

    /// @name MeshRenderer 専用
    /// @note "primitive:cube" / "models/foo.fbx:0" 形式のパスを設定する。実際の引き直しは
    /// @note RuntimeMeshSystem が LateUpdate に行うため、同じフレームの描画から効く。
    /// @{
    FBZZ_ENGINE_API void        SetMeshPath(std::string_view path) const;
    /// @}

    /// @name SkinnedMeshRenderer 専用
    /// @{
    /// @brief modelPath を変更する。変更後は RenderSystem が再ロードする。
    FBZZ_ENGINE_API void        SetModelPath(std::string_view path) const;
    /// @}

    /// @name 手続きメッシュ
    /// @{
    /// @brief 手続きメッシュを外して描画を止める。組んだ内容も破棄する。
    FBZZ_ENGINE_API void Clear() const;

    /// @brief 手続きメッシュに当てるマテリアル。空文字列にすると MaterialComponent へ触らなくなる。
    /// @note 既定は Assets/Materials/Fallback/ProceduralMeshFallback.mat (頂点カラー Unlit)。
    FBZZ_ENGINE_API void SetProceduralMaterial(std::string_view path) const;
    /// @}
};

} // namespace fbzz::scene
