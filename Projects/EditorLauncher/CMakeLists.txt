# @file    CMakeLists.txt
# @brief   ビルドと実行時配置の構成。
# @author  Hasegawa Jin
# @date    2026-09-21
file(GLOB_RECURSE EDITOR_LAUNCHER_SOURCES CONFIGURE_DEPENDS
    src/*.cpp
    src/*.hpp
)
# @note 配布用の入口は独立した Win32 EXE にだけ組み込み、Editor の wWinMain と分離する。
set(PACKAGE_LAUNCHER_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/PackageLauncher.cpp")
list(REMOVE_ITEM EDITOR_LAUNCHER_SOURCES "${PACKAGE_LAUNCHER_SOURCE}")
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${EDITOR_LAUNCHER_SOURCES})

# @note 配布先のルートには DLL を置かないため、ランチャーは静的 CRT と Windows API だけで起動する。
add_executable(FBZZPackageLauncher WIN32 "${PACKAGE_LAUNCHER_SOURCE}")
target_compile_definitions(FBZZPackageLauncher PRIVATE UNICODE _UNICODE)
target_link_libraries(FBZZPackageLauncher PRIVATE user32)
fbzz_apply_app_manifest(FBZZPackageLauncher)
set_target_properties(FBZZPackageLauncher PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    FOLDER "Editor"
)

set(EDITOR_LAUNCHER_RESOURCE "${CMAKE_CURRENT_BINARY_DIR}/editor_launcher.rc")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/editor_launcher.rc.in"
    "${EDITOR_LAUNCHER_RESOURCE}"
    @ONLY
)

add_executable(FBZZEditorLauncher WIN32
    ${EDITOR_LAUNCHER_SOURCES}
    "${EDITOR_LAUNCHER_RESOURCE}"
)

# @note DPI 認識をプロセス起動時に確定させる (未適用だと高 DPI 環境で UI 全体が滲む)。
fbzz_apply_app_manifest(FBZZEditorLauncher)
fbzz_enable_agility_sdk(FBZZEditorLauncher)

set_target_properties(FBZZEditorLauncher PROPERTIES
    OUTPUT_NAME "FBZZEditor"
    # @note EXE の import lib が入力の FBZZEditor.lib と衝突すると、MSBuild が
    # @note 入力ライブラリを出力として扱い、Editor 更新時の再リンクを省略する。
    ARCHIVE_OUTPUT_NAME "FBZZEditorLauncher"
)

# @note SDK のステージングは Editor ディレクトリを複製する。公開前に同じ構成のランチャーを揃える。
add_dependencies(FBZZEditorLauncher FBZZPackageLauncher)
set_target_properties(FBZZEditorLauncher FBZZPackageLauncher PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY_DEBUG       "${CMAKE_BINARY_DIR}/Binaries/Debug/Editor"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE     "${CMAKE_BINARY_DIR}/Binaries/Release/Editor"
    RUNTIME_OUTPUT_DIRECTORY_DEVELOPMENT "${CMAKE_BINARY_DIR}/Binaries/Development/Editor"
)

target_compile_definitions(FBZZEditorLauncher
    PRIVATE
        UNICODE
        _UNICODE
        TOML_EXCEPTIONS=0
)

target_link_libraries(FBZZEditorLauncher
    PRIVATE
        FBZZEditor
        FBZZEngine
        FBZZPhysics
        FBZZFluid
        TomlPlusPlus
        user32
        dwmapi
        shell32
)

set(EDITOR_LAUNCHER_SHADER_ROOT "${CMAKE_SOURCE_DIR}/Assets/shaders")
set(SHADER_SCRIPT "${EDITOR_LAUNCHER_SHADER_ROOT}/compile_shaders.ps1")

file(GLOB_RECURSE EDITOR_LAUNCHER_HLSL_FILES CONFIGURE_DEPENDS
    "${EDITOR_LAUNCHER_SHADER_ROOT}/*.hlsl"
    "${EDITOR_LAUNCHER_SHADER_ROOT}/*.hlsli"
)

# @note Visual Studio は .hlsl を既定で FXCompile に渡して main を探すが、
# @note エントリーポイントとバックエンドの選択は compile_shaders.ps1 が一元管理する。
set_source_files_properties(${EDITOR_LAUNCHER_HLSL_FILES} PROPERTIES
    HEADER_FILE_ONLY TRUE
    VS_TOOL_OVERRIDE "None"
)

find_program(FBZZ_POWERSHELL_EXECUTABLE NAMES powershell.exe powershell REQUIRED)

add_custom_target(CompileEditorLauncherShaders
    COMMAND "${FBZZ_POWERSHELL_EXECUTABLE}" -NoProfile -ExecutionPolicy Bypass -File "${SHADER_SCRIPT}"
        -CompilerPath "${FBZZ_DXC_EXECUTABLE}" -ShaderRoot "${EDITOR_LAUNCHER_SHADER_ROOT}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    COMMENT "Compiling HLSL shaders for FBZZEditor..."
    SOURCES ${EDITOR_LAUNCHER_HLSL_FILES} "${SHADER_SCRIPT}"
    VERBATIM
)
if(FBZZ_ENABLE_DX12)
    add_dependencies(FBZZEditorLauncher CompileEditorLauncherShaders)
endif()

add_custom_command(TARGET FBZZEditorLauncher POST_BUILD
    # @note コア DLL と ImGui DLL を Editor/ に配置する。
# @note FBZZEditor は ImGui を共有 DLL として参照するため、exe 隣にないと起動前に 0xC0000135 で終了する。
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:FBZZMath>    "$<TARGET_FILE_DIR:FBZZEditorLauncher>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:FBZZPhysics> "$<TARGET_FILE_DIR:FBZZEditorLauncher>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:FBZZFluid>   "$<TARGET_FILE_DIR:FBZZEditorLauncher>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:FBZZEngine>  "$<TARGET_FILE_DIR:FBZZEditorLauncher>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:FBZZCore>  "$<TARGET_FILE_DIR:FBZZEditorLauncher>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:FBZZGraphics>  "$<TARGET_FILE_DIR:FBZZEditorLauncher>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:ImGui>        "$<TARGET_FILE_DIR:FBZZEditorLauncher>"
    # @note ImPlot は exe へ静的リンクするため、告知だけを Editor 配布物へ同梱する。
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:FBZZEditorLauncher>/EngineLicenses/ImPlot"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/ThirdParty/ImPlot/LICENSE"
        "${CMAKE_SOURCE_DIR}/ThirdParty/ImPlot/VERSION"
        "$<TARGET_FILE_DIR:FBZZEditorLauncher>/EngineLicenses/ImPlot"
    # @note ソース側の追加著作権表記を含む告知を静的リンク済み Editor とともに配置する。
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/THIRD-PARTY-NOTICES.md"
        "$<TARGET_FILE_DIR:FBZZEditorLauncher>/EngineLicenses/THIRD-PARTY-NOTICES.md"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<IF:$<CONFIG:Debug>,${CMAKE_SOURCE_DIR}/ThirdParty/Assimp/dll/Debug/assimp-vc145-mtd.dll,${CMAKE_SOURCE_DIR}/ThirdParty/Assimp/dll/Release/assimp-vc145-mt.dll>"
        "$<TARGET_FILE_DIR:FBZZEditorLauncher>"
    COMMAND ${CMAKE_COMMAND} -E rm -rf
        "$<TARGET_FILE_DIR:FBZZEditorLauncher>/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_SOURCE_DIR}/assets"
        "$<TARGET_FILE_DIR:FBZZEditorLauncher>/assets"
)

# @note DX12 プロジェクト (テンプレート既定) の shader は DXIL reflection に dxcompiler.dll を必要とし、
# @note LoadLibraryW は exe 隣を探す。Engine 出力へのコピーだけでは Editor/ サブディレクトリに届かず、
# @note shader ロードが全て失敗して DebugDraw の初期化 assert で落ちる。
if(FBZZ_DXC_RUNTIME_DIRECTORY)
    foreach(FBZZ_DXC_RUNTIME_DLL dxcompiler.dll dxil.dll)
        if(EXISTS "${FBZZ_DXC_RUNTIME_DIRECTORY}/${FBZZ_DXC_RUNTIME_DLL}")
            add_custom_command(TARGET FBZZEditorLauncher POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${FBZZ_DXC_RUNTIME_DIRECTORY}/${FBZZ_DXC_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:FBZZEditorLauncher>/${FBZZ_DXC_RUNTIME_DLL}"
                COMMENT "Copying ${FBZZ_DXC_RUNTIME_DLL} for DXIL runtime support"
            )
        endif()
    endforeach()
endif()

# @note The Graphics DLL imports the PIX runtime; it must also be beside the Editor executable.
if(FBZZ_ENABLE_DX12)
    add_custom_command(TARGET FBZZEditorLauncher POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:WinPixEventRuntime>"
            "$<TARGET_FILE_DIR:FBZZEditorLauncher>/WinPixEventRuntime.dll"
        VERBATIM
    )
endif()
