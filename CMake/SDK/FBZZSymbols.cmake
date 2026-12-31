# @file    FBZZSymbols.cmake
# @brief   配布する実行ファイルと DLL の Release にも PDB を作る。
# @author  Hasegawa Jin
# @date    2026-12-31
# @note エンジンのビルドと、SDK を使うゲームのビルドが同じ関数を使う。

# @brief 配布に入るターゲットだけ、Release でデバッグ情報を作ってリンク時に PDB へまとめる。
# @note 速さと大きさは変えない。/DEBUG は /OPT の既定を NOREF・NOICF に変えるので、Release の既定を明示して戻す。
# @see https://learn.microsoft.com/en-us/cpp/build/reference/debug-generate-debug-info /DEBUG (Remarks)
# @see https://cmake.org/cmake/help/latest/prop_tgt/MSVC_DEBUG_INFORMATION_FORMAT.html MSVC_DEBUG_INFORMATION_FORMAT
function(fbzz_enable_release_symbols)
    if(NOT MSVC)
        return()
    endif()
    foreach(symbolTarget IN LISTS ARGN)
        get_target_property(debugFormat ${symbolTarget} MSVC_DEBUG_INFORMATION_FORMAT)
        if(NOT debugFormat)
            # @note 未設定のターゲットは CMake の既定と同じ値から始め、他の構成の動作を変えない。
            set(debugFormat "$<$<CONFIG:Debug,RelWithDebInfo>:ProgramDatabase>")
        endif()
        set_property(TARGET ${symbolTarget} PROPERTY MSVC_DEBUG_INFORMATION_FORMAT
            "${debugFormat}$<$<CONFIG:Release>:Embedded>")

        # @note OBJECT ライブラリはリンクしない。まとめ先の DLL だけが PDB を作る。
        get_target_property(targetType ${symbolTarget} TYPE)
        if(targetType MATCHES "^(EXECUTABLE|SHARED_LIBRARY)$")
            target_link_options(${symbolTarget} PRIVATE
                "$<$<CONFIG:Release>:/DEBUG:FULL>"
                "$<$<CONFIG:Release>:/OPT:REF>"
                "$<$<CONFIG:Release>:/OPT:ICF>"
                "$<$<CONFIG:Release>:/INCREMENTAL:NO>")
        endif()
    endforeach()
endfunction()
