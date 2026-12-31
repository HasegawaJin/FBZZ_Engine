# @file    FBZZAddressSanitizer.cmake
# @brief   メモリの破壊 (範囲外・解放後の読み書き) を実行中に見つける検査つきのビルド。
# @author  Hasegawa Jin
# @date    2026-12-31
# @note asan preset だけが FBZZ_ASAN=ON を渡す。使い方は Docs/conventions/test.md を参照。
# @see https://learn.microsoft.com/en-us/cpp/sanitizers/asan-building MSVC AddressSanitizer language, build, and debugging reference

option(FBZZ_ASAN "Build every native target with AddressSanitizer for the automated tests" OFF)

# @brief 検査の実行時 DLL をテストの exe の隣へ置く。検査なしのビルドでは何もしない。
# @note VS の開発環境の PATH が無くても exe を直接起動できるようにする。
function(fbzz_stage_asan_runtime TARGET)
    if(NOT FBZZ_ASAN)
        return()
    endif()
    add_custom_command(TARGET ${TARGET} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${FBZZ_ASAN_RUNTIME}" "$<TARGET_FILE_DIR:${TARGET}>"
        VERBATIM)
endfunction()

if(NOT FBZZ_ASAN)
    return()
endif()

if(NOT MSVC OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "FBZZ_ASAN=ON は MSVC (cl.exe) 用です。cmake --preset asan で構成してください。")
endif()

get_filename_component(FBZZ_ASAN_COMPILER_DIRECTORY "${CMAKE_CXX_COMPILER}" DIRECTORY)
set(FBZZ_ASAN_RUNTIME "${FBZZ_ASAN_COMPILER_DIRECTORY}/clang_rt.asan_dynamic-x86_64.dll")
if(NOT EXISTS "${FBZZ_ASAN_RUNTIME}")
    message(FATAL_ERROR "${FBZZ_ASAN_RUNTIME} がありません。VS インストーラーの «C++ AddressSanitizer» を追加してください。")
endif()

# @note Debug の /RTC1 と /INCREMENTAL は検査と一緒に使えない。assert と行番号が残り、速い Development だけを作る。
# @see https://learn.microsoft.com/en-us/cpp/sanitizers/asan-known-issues AddressSanitizer known issues and limitations
set(CMAKE_CONFIGURATION_TYPES "Development" CACHE STRING "Build configurations" FORCE)

# @note 検査つきの DLL を、ゲームが使う本物の SDK へ公開させない。公開先をこのビルドの中へ閉じ込める。
set(FBZZ_SDK_STORE_ROOT "${CMAKE_BINARY_DIR}/SDK" CACHE PATH "FBZZ SDK artifact store" FORCE)

# @note DLL をまたぐ破壊も見つけるため、ThirdParty のソースも含めて全部に付ける。
add_compile_options(/fsanitize=address)

# @note std::vector などの «予約しただけの場所» に付ける印は切る。印の無いビルド済みの DirectXTex.lib と混ざるとリンクできず、
# @note 同じ型の vector を両方で伸ばすと、壊れていないのにエラーが出る。確保した範囲の外は、印が無くても見つかる。
# @see https://learn.microsoft.com/en-us/cpp/sanitizers/error-container-overflow Error: container-overflow
add_compile_definitions(_DISABLE_STL_ANNOTATION)

# @note 印の代わりに、標準ライブラリの範囲チェックを使う。v[i]・span・空の optional などの間違いを、その場で止める。
# @note 既定の止め方 (__fastfail) は場所を残さない。0 番地へ書かせると、検査が呼び出し元の行まで報告する。
# @see https://github.com/microsoft/STL/wiki/STL-Hardening STL Hardening
add_compile_definitions(_MSVC_STL_HARDENING=1 "_MSVC_STL_DOOM_FUNCTION=*(volatile char*)0=*")
message(STATUS "FBZZ: AddressSanitizer ON (${FBZZ_ASAN_RUNTIME})")
