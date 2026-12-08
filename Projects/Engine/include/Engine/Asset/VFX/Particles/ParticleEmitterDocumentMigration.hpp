/// @file    ParticleEmitterDocumentMigration.hpp
/// @brief   旧形式の ParticleEmitter TOML 表を現行形式へ書き換える。旧キーを知っているのはここだけ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Engine/Api.hpp>

#include <toml++/toml.hpp>

namespace fbzz::asset {

/// @brief ParticleEmitter 表の現行バージョン。SerializeParticleEmitterSettings が `version` として書く。
/// @note 版の履歴:
/// @note 0 = 〜2026-09-11。重力・減衰・乱流・周回・放射が個別キー (gravity / velocityDamping / noiseStrength / orbitalVelocity / radialVelocity)。
/// @note 1 = 2026-09-11〜09-16。localForces に力を持つが strength が加速度 [m/s^2] で、Drag (fieldType = 5) が結合係数を兼ねる。
/// @note 2 = 現行。localForces の strength は流速 [m/s]、結合係数は flowCoupling [1/s]。
inline constexpr int kParticleEmitterDocumentVersion = 2;

/// @brief 表の版を返す。`version` キーを優先し、無ければ旧形式の目印キーから推定する。
/// @note 推定規則: flowCoupling がある → 2、localForces がある → 1、どちらも無い → 0。
/// @note 版を持たない形式は、«新しい書き手だけが必ず書くキー» でしか見分けられない。
[[nodiscard]] FBZZ_ENGINE_API int DetectParticleEmitterDocumentVersion(const toml::table& table);

/// @brief 表が現行形式でなければ true。読み込み側が «未移行です» と知らせるために使う。
/// @note 読み込み側は旧キーを読まない。旧形式の表は移行ツール (asset.migrate.apply) を通すこと。
[[nodiscard]] FBZZ_ENGINE_API bool ParticleEmitterDocumentNeedsMigration(const toml::table& table);

/// @brief 表を fromVersion から現行形式へ書き換え、`version` を現行へ揃える。
/// @param[in,out] table 書き換える ParticleEmitter 表。旧キーは取り除く。
/// @param[in] fromVersion DetectParticleEmitterDocumentVersion の結果。
/// @return 表を変更したら true。現行形式で `version` も揃っていれば false (冪等)。
/// @note .mat へ移った見た目のキー (34 項目) は値の移し先が無い (共有 .mat の採用値を決められない)。取り除いて警告する。
/// @note 数値は旧読み込みが float で計算していた結果と同じ値を書く (移行前後で実行時の値が一致する)。
FBZZ_ENGINE_API bool MigrateParticleEmitterDocument(toml::table& table, int fromVersion);

} // namespace fbzz::asset
