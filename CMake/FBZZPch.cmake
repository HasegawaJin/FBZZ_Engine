# @file    FBZZPch.cmake
# @brief   標準ヘッダーのプリコンパイル。
# @author  Hasegawa Jin
# @date    2026-09-04
#
# @note 前処理量の実測 (2026-09-03、#if を評価しない静的見積り)。
#   Engine 237 TU = 8,600 万行 / Editor 146 TU = 6,200 万行。
#   このうち自作ヘッダーは 1 TU あたり平均 1.3 万行しかなく、残りは標準ヘッダー。
#   <vector> だけで 7.6 万行、<functional> 10 万行、<chrono> 13 万行ある。
#   下のリストを PCH にすると Engine -23% / Editor -16%。
#
# @note Win32 が要る翻訳単位は個別に include し、Windows.h のマクロを全翻訳単位へ伝播させない。

option(FBZZ_USE_PCH "Precompile the standard headers" ON)

# @note -DFBZZ_USE_PCH=OFF で翻訳単位の include 漏れを検出できる。

set(FBZZ_STD_PCH_HEADERS
    <algorithm>
    <array>
    <cassert>
    <cctype>
    <chrono>
    <cmath>
    <cstddef>
    <cstdint>
    <cstdio>
    <cstring>
    <functional>
    <initializer_list>
    <limits>
    <memory>
    <optional>
    <queue>
    <source_location>
    <span>
    <string>
    <string_view>
    <type_traits>
    <unordered_map>
    <unordered_set>
    <utility>
    <vector>
)

# fbzz_use_std_pch(<target> [EXTRA <header>...])
#
# EXTRA には「そのターゲットのほぼ全 TU が既に include しているヘッダー」だけを渡す。
# 一部の TU しか使わないものを入れると、使わない TU にマクロと宣言を配るだけになる。
#
# 実測 (cl /P、2026-09-03):
#   <Windows.h>                                    91,809 行
#   <Windows.h> + WIN32_LEAN_AND_MEAN              43,448 行
#   上記 lean + d3d12 + dxgi1_6 + wrl/client       81,969 行
# DX バックエンドはこれを TU ごとに払っていた。PCH にすれば 1 回で済む。
function(fbzz_use_std_pch TARGET)
    cmake_parse_arguments(ARG "" "" "EXTRA" ${ARGN})
    if(NOT FBZZ_USE_PCH)
        return()
    endif()
    # @note PCH はターゲット内で使い、SDK 利用側のビルド設定へ伝播させない。
    # @note MSVC の既定の PCH 参照により、静的ライブラリからも /Z7 の型情報をリンクできる。
    # @see https://learn.microsoft.com/cpp/build/reference/yl-inject-pch-reference-for-debug-library /Yl (Inject PCH Reference for Debug Library)
    target_precompile_headers(${TARGET} PRIVATE ${FBZZ_STD_PCH_HEADERS} ${ARG_EXTRA})
endfunction()
