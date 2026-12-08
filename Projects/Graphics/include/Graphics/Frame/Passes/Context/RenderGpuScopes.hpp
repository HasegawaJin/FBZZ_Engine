/// @file    RenderGpuScopes.hpp
/// @brief   パスの GPU 計測の区間を開始・終了するフック。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <functional>
#include <string_view>

namespace fbzz::renderer {

/// @brief パスの GPU 計測の区間 (名前付き) を開始・終了するフックの組。
/// @note RenderPassContext が束ねる基底型 RenderPassBinding のメンバー。GPU 計測の対象ビューだけ、組み立て側が IGpuProfiler の GpuProfBeginPass / GpuProfEndPass へつなぐ。
/// @note パスは IGpuProfiler を受け取らない。入れ子のパイプライン (反射プローブの撮影・加速構造の準備) を持つ処理が、そのパイプラインへ引き継ぐために使う。
/// @note 空の関数は「計測しない」を表す。呼ぶ側は空かどうかを確かめてから呼ぶこと。
struct RenderGpuScopes {
    std::function<void(std::string_view)> begin; ///< 名前付きの区間を開始する。名前は呼び出しの間だけ有効で、末尾が NUL とは限らない。
    std::function<void(std::string_view)> end; ///< begin と同じ名前の区間を終了する。
};

}
