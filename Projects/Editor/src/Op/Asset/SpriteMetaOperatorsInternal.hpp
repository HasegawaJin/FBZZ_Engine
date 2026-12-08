/// @file    SpriteMetaOperatorsInternal.hpp
/// @brief   Texture の .meta にある Sprite 矩形を直接編集する Operator の登録関数と、その設定の読み込み。Op 層の内部ヘッダー。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

#include <Editor/Op/EditorOperator.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>

#include <filesystem>
#include <string>

namespace fbzz::editor {

struct EditorContext;

/// @brief sprite.rename / sprite.slice を登録する。
/// @param[in,out] registry 登録先のレジストリー。
/// @note RegisterTextureImportOperators が呼ぶ。AI バスの対応表も、登録簿が結線されていない文脈で同じ関数を使う。
void RegisterSpriteMetaOperators(OperatorRegistry& registry);

/// @brief projectRoot 配下の Sprite テクスチャを解決し、.meta の取り込み設定を読む。
/// @param[in]  ctx           projectRoot を持つ文脈。
/// @param[in]  requestedPath projectRoot 相対のテクスチャのパス。
/// @param[out] outFile       解決した絶対パス。
/// @param[out] outRelative   projectRoot 相対のパス。
/// @param[out] outSettings   .meta の取り込み設定。
/// @return 成功なら ok の結果。失敗は ASSET_NOT_FOUND (画像が無い) / NO_SPRITE_META (.meta が無い) / NOT_A_SPRITE (Texture Type が Sprite でない)。
/// @note sprite.list / sprite.thumbnail の照会と、Sprite の編集 Operator が同じ判定を通るようにここへ 1 つだけ置く。
[[nodiscard]] OpResult LoadSpriteTextureSettings(const EditorContext& ctx, const std::string& requestedPath,
                                                 std::filesystem::path& outFile, std::string& outRelative,
                                                 asset::TextureImportSettings& outSettings);

/// @brief sprites を持たない Single Texture の暗黙参照 (`ResolveSpriteReference` の Single) かを判定する。
/// @param[in] texturePath projectRoot 相対か絶対のテクスチャのパス。
/// @param[in] token       `::sprite::` の後ろのトークン。
/// @note この 1 枚は ID を持たないため、ID が引けないことを壊れていると判定してはいけない。
/// @see Docs/design/sprite-reference.md
[[nodiscard]] bool IsImplicitSingleSprite(const std::string& texturePath, const std::string& token);

} // namespace fbzz::editor
