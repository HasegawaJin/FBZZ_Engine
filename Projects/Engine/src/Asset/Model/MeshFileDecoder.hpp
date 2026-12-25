/// @file    MeshFileDecoder.hpp
/// @brief   .mesh を CPU だけで読む関数の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-25
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <memory>
#include <string>

namespace fbzz::asset::detail {

/// @brief .mesh 1 本を読んだ結果。ログは出さずに持ち帰り、使う側が知らせる。
struct DecodedMeshFile {
    std::unique_ptr<renderer::Mesh> mesh; ///< 頂点・添字・境界まで揃ったメッシュ。GPU バッファは無い。読めなければ null。
    std::string error; ///< 読めなかった理由。
    std::string warning; ///< 読めたが、一部を使わなかったときの知らせ。
};

/// @brief .mesh を読み、境界とクラスター LOD まで作る。GPU には触らない。
/// @param[in] absPath 読むファイルのパス。
/// @note 静的な状態を持たないので、どのスレッドから呼んでもよい。
[[nodiscard]] FBZZ_ENGINE_API DecodedMeshFile DecodeMeshFile(const std::string& absPath);

} // namespace fbzz::asset::detail
