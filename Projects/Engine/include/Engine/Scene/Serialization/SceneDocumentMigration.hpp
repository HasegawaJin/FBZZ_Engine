/// @file    SceneDocumentMigration.hpp
/// @brief   旧形式のシーン / プレハブ / .vfx の TOML 文書を現行形式へ書き換える。旧キーを知っているのはここだけ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Engine/Api.hpp>

#include <toml++/toml.hpp>

namespace fbzz::scene {

/// @brief 文書の種類。環境流の救済が «シーン全体» に、永続 ID の補完が «プレハブ» にだけ意味を持つため、種類で分ける。
enum class SceneDocumentKind {
    Scene,    ///< .scene。シーン全体の設定 ([environment]) を持つ。ワールドセルの断片としても読まれる。
    Prefab,   ///< .prefab。断片のうえ、GameObject の永続 ID (instanceId) と親の ID 参照を必ず持つ。
    Fragment, ///< .vfx やクリップボードなど、シーンへ足される断片。[environment] を持たない。
};

/// @brief 文書が旧形式なら true。読み込み側が «未移行です» と知らせるために使う。
/// @note 読み込み側は旧キーを読まない。旧形式の文書は移行ツール (asset.migrate.apply) を通すこと。
/// @note 検出するもの: 旧コンポーネント (ForceField / ParticleForceField / WindZoneComponent)、
/// @note 旧形式の ParticleEmitter 表、廃止した流れの型 (Drag)、[environment] の無いシーンの半径 0 の流れ、
/// @note 文字列で書かれた LightComponent の type、transform の localPosition / localRotation / localScale、
/// @note targetReference / poleReference を持たない (または targetGuid / poleGuid が残る) IK チェーン、
/// @note instanceId を持たないプレハブの GameObject、親を名前でしか指さない (parentInstanceId が無い) GameObject (種類を問わない)。
[[nodiscard]] FBZZ_ENGINE_API bool SceneDocumentNeedsMigration(const toml::table& document,
                                                              SceneDocumentKind kind);

/// @brief 文書を現行形式へ書き換える (冪等)。
/// @param[in,out] document 書き換える文書。旧キー・旧コンポーネントは取り除く。
/// @param[in] kind 文書の種類。Scene のときだけ、半径 0 の流れを [environment] へ移す。
/// @return 文書を変更したら true。
/// @note 移行するもの:
/// @note - ParticleEmitter 表 (MigrateParticleEmitterDocument)
/// @note - ForceField / ParticleForceField / フラットな 1 本形式 → FlowField { forces = [...] }。
/// @note   strength は加速度 [m/s^2] から流速 [m/s] へ換算し、Drag は流れではないので捨てる。
/// @note - WindZoneComponent → [environment] の wind* キー (strength と turbulence は流速へ換算)。
/// @note - [environment] が無いシーンの «半径 0 の Uniform (+ 同じ GameObject の Curl)» → [environment]。
/// @note   最初に見つかった 1 体だけを環境流とする。写した 2 本は取り除く (残すと二重に掛かる)。
/// @note - LightComponent の type: 種類名の文字列 ("Spot" など) → 整数 (未知の名前は 0 = Directional)。
/// @note - transform の localPosition / localRotation / localScale → position / rotation / scale (現行キーがあればそちらを残す)。
/// @note - IKSolverComponent の chains: targetReference / poleReference を、無ければ targetGuid / poleGuid、
/// @note   それも無ければ «同じ文書内で一意な» targetName / poleName の GameObject の instanceId から作り、
/// @note   targetGuid / poleGuid を取り除く (targetName / poleName は SDK のチェーン識別ラベルとして残す)。
/// @note - プレハブ: instanceId の無い GameObject へ "legacy-prefab-object:<配列の添字>" を与える (保存済みの
/// @note   prefabSourceId との対応を保つため、旧読み込みが振っていた値と同じ)。
/// @note - 全種類: parentInstanceId の無い子へ «名前が一意で instanceId を持つ親» の instanceId を書く。
/// @note   決められない (名前が重複・親が無い・親に instanceId が無い) 子は書き換えず、旧形式のまま残る。
FBZZ_ENGINE_API bool MigrateSceneDocument(toml::table& document, SceneDocumentKind kind);

} // namespace fbzz::scene
