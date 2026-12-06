/// @file    SceneVisualCodec.hpp
/// @brief   ライト・材質・カメラ・LOD・粒子など描画系 Component の TOML 復元。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <toml++/toml.hpp>

namespace fbzz::renderer {
class ResourceManager;
} // namespace fbzz::renderer

namespace fbzz::scene {

class GameObject;
class Scene;
struct LODGroupComponent;
struct MaterialComponent;

namespace scene_codec {

/// @note LightComponent を読む。`type` が文字列で書かれた旧シーンをここで吸収する。
/// @note 旧コーデックは `type` を文字列で書いていたが、`Reflect()` は他の enum と同じく int を
/// @note 読むため、そのままでは既定値の 0 (Directional) に落ち、次の保存で元に戻せない形で消える。
void ReadLightComponent(GameObject& go, const toml::table& goTbl);

/// @note MaterialComponent を TOML から復元する。
/// @note LoadScene と AppendObjects の 2 経路が同じ表を読むため、スロット配列の読み取りを
/// @note 1 か所に集約して差異が生まれないようにする。
MaterialComponent ReadMaterialComponent(const toml::table& matTbl);

/// @brief LOD の距離段階と切り替え中心への参照を復元する。
LODGroupComponent ReadLODGroupComponent(const toml::table& lodTable);

void ReadParticleEmitter(GameObject& go, const toml::table& object);

void ReadVisualComponents(GameObject& go, const toml::table& object, Scene& scene, renderer::ResourceManager* resources);

/// @brief 1 個体分の描画系コンポーネント（メッシュ・材質・デカール・ライト・カメラ・LOD・粒子・流れ場・軌跡など）を goTbl へ書く。
/// @note LODGroupComponent の描画先は、保存のために instanceId を引き直して書き戻す。
void WriteVisualComponents(GameObject& go, toml::table& goTbl, Scene& scene);

/// @brief 1 個体分の空・太陽と月・体積雲コンポーネントを goTbl へ書く。
void WriteSkyComponents(GameObject& go, toml::table& goTbl);

} // namespace scene_codec
} // namespace fbzz::scene
