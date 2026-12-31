# @file    FBZZWarnings.cmake
# @brief   自作のコードだけ、コンパイラーの警告を強める。
# @author  Hasegawa Jin
# @date    2026-12-31

# @brief 指定したターゲットの C++ を /W4 でコンパイルし、警告が 1 件でもあればビルドを止める。
# @note 止めなければ警告は溜まる。自作のコードは 2026-12-31 に 0 件にしてあるので、出た警告は今の変更が原因。
# @note ThirdParty のヘッダーは直せないので、外部ヘッダーとして警告から外す。
# @see https://learn.microsoft.com/en-us/cpp/build/reference/compiler-option-warning-level /W4・/WX
# @see https://learn.microsoft.com/en-us/cpp/build/reference/external-external-headers-diagnostics /external
function(fbzz_enable_warnings)
    if(NOT MSVC OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        return()
    endif()
    foreach(warnedTarget IN LISTS ARGN)
        target_compile_options(${warnedTarget} PRIVATE
            "$<$<COMPILE_LANGUAGE:CXX>:/W4>"
            "$<$<COMPILE_LANGUAGE:CXX>:/WX>"
            "/external:I${CMAKE_SOURCE_DIR}/ThirdParty"
            /external:W0
            # @note 全 DLL を同じコンパイラーと同じ CRT (/MD) で一度に作るので、公開していない基底クラスを DLL 越しに使える。
            # @see https://learn.microsoft.com/en-us/cpp/error-messages/compiler-warnings/compiler-warning-level-2-c4275 Compiler Warning (level 2) C4275
            /wd4275
            # @note alignas で余白が入ったことを知らせるだけの警告。余白は指定した整列の結果で、間違いではない。
            # @see https://learn.microsoft.com/en-us/cpp/error-messages/compiler-warnings/compiler-warning-level-4-c4324 Compiler Warning (level 4) C4324
            /wd4324)
        # @note clang-tidy は同じ設定を clang の警告として読む。/WX のままだと、MSVC が出さない警告や ThirdParty の警告で検査が失敗する。
        # @note tidy で見るのは .clang-tidy に書いた検査だけなので、clang-tidy に渡す分だけ /WX を外す。
        # @see https://learn.microsoft.com/en-us/cpp/code-quality/clang-tidy Using Clang-Tidy in Visual Studio
        set_property(TARGET ${warnedTarget} PROPERTY VS_GLOBAL_ClangTidyAdditionalOptions "/WX-")
    endforeach()
endfunction()
