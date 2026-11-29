/// @file    SkeletonExport.hpp
/// @brief   モデル内の骨格と単体 .skel が共有する FZSK 書き出し。
/// @author  Hasegawa Jin
/// @date    2026-11-27
#pragma once

#include <iosfwd>

struct aiScene;

namespace fbzz::editor::fbxexport {

/// @brief FBX のノード階層とボーンを現在のストリーム位置へ書き出す。
/// @param[in,out] output バイナリ書き込み用ストリーム。失敗時は途中まで書き込まれていることがある。
/// @param[in] scene エクスポート元。ルートノードを持つこと。
/// @param[in] unitScale ノードとオフセット行列の平行移動に適用する単位換算倍率。
/// @param[in] bakeRotation 頂点に焼き込んだバインド回転の XYZW。オフセット行列へ逆回転を適用する。
/// @return ストリームへの書き込みに成功したとき true。
bool WriteSkeleton(std::ostream& output, const aiScene& scene, float unitScale, const float bakeRotation[4]);

} // namespace fbzz::editor::fbxexport
