/// @file    ResourceDebugName.hpp
/// @brief   GPU 資源の既定のデバッグ名を、種類と作った場所から組み立てる。
/// @author  Hasegawa Jin
/// @date    2026-12-30
/// @note 名前は PIX・検証レイヤー・GPU クラッシュの報告に出る。論理名やファイルのパスを知っている側は、登録の後で上書きする。
#pragma once
#include <Graphics/Api.hpp>
#include <string>
#include <string_view>

namespace fbzz::renderer {

/// @brief 「種類 (ファイル名:行)」の形の名前を作る。
/// @param[in] kind 資源の種類 ("VertexBuffer" など)。
/// @param[in] file 作った場所のソースファイル。フォルダーは名前に含めない。
/// @param[in] line 作った場所の行。
/// @return 例: "VertexBuffer (MeshFactory.cpp:120)"。
[[nodiscard]] FBZZ_GRAPHICS_API std::string MakeResourceDebugName(std::string_view kind, std::string_view file, int line);

} // namespace fbzz::renderer
