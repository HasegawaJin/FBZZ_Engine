# @file    StageFBZZSDK.cmake
# @brief   ビルドと実行時配置の構成。
# @author  Hasegawa Jin
# @date    2026-09-21
# @note FBZZ Engine
# @note StageFBZZSDK.cmake | CMake
# @note install export外の構成別runtimeとEditor toolを共有SDKへ同期する

cmake_minimum_required(VERSION 3.25)

foreach(REQUIRED SDK_ROOT CONFIG)
    if(NOT DEFINED ${REQUIRED} OR "${${REQUIRED}}" STREQUAL "")
        message(FATAL_ERROR "StageFBZZSDK: ${REQUIRED} is required")
    endif()
endforeach()

if(NOT CONFIG MATCHES "^(Debug|Development|Release)$")
    message(FATAL_ERROR "StageFBZZSDK: unsupported configuration ${CONFIG}")
endif()

if(PUBLISH_BEGIN)
    if(NOT EXISTS "${MANIFEST_TEMPLATE}")
        message(FATAL_ERROR "StageFBZZSDK: manifest template is missing: ${MANIFEST_TEMPLATE}")
    endif()
    file(READ "${MANIFEST_TEMPLATE}" MANIFEST_TEXT)
    string(REGEX MATCH "fingerprint = \"([0-9a-f]+)\"" FINGERPRINT_MATCH "${MANIFEST_TEXT}")
    set(RUNTIME_FINGERPRINT "${CMAKE_MATCH_1}")
    if(RUNTIME_FINGERPRINT STREQUAL "")
        message(FATAL_ERROR "StageFBZZSDK: runtime fingerprint is missing")
    endif()
    file(MAKE_DIRECTORY "${SDK_ROOT}/cmake/FBZZ/configurations")
    file(WRITE "${SDK_ROOT}/cmake/FBZZ/runtime-manifest.toml" "${MANIFEST_TEXT}")
    foreach(PUBLISHED_CONFIG Debug Development Release)
        set(RECORD "${SDK_ROOT}/cmake/FBZZ/configurations/${PUBLISHED_CONFIG}.toml")
        set(RECORD_TEXT "")
        if(EXISTS "${RECORD}")
            file(READ "${RECORD}" RECORD_TEXT)
        endif()
        string(FIND "${RECORD_TEXT}" "fingerprint = \"${RUNTIME_FINGERPRINT}\"" CONTRACT_POS)
        # @note Shared package files may change during install; successful old records are only restored after their hashes are rechecked.
        file(REMOVE "${RECORD}.previous")
        if(NOT PUBLISHED_CONFIG STREQUAL CONFIG AND NOT CONTRACT_POS EQUAL -1 AND RECORD_TEXT MATCHES "validated = true")
            file(WRITE "${RECORD}.previous" "${RECORD_TEXT}")
        endif()
        set(RECORD_TEXT "\n[configurations.${PUBLISHED_CONFIG}]\nfingerprint = \"${RUNTIME_FINGERPRINT}\"\nvalidated = false\n")
        file(WRITE "${RECORD}" "${RECORD_TEXT}")
        string(APPEND MANIFEST_TEXT "${RECORD_TEXT}")
    endforeach()
    file(WRITE "${SDK_ROOT}/fbzz-sdk.toml" "${MANIFEST_TEXT}")
    # @note 旧 SDK の内部ヘッダーを残すと、廃止した Engine 実装へゲームから依存できてしまう。
    file(REAL_PATH "${SDK_ROOT}" SDK_REAL_PATH)
    file(GLOB_RECURSE OLD_ENGINE_HEADERS LIST_DIRECTORIES false
        "${SDK_ROOT}/include/Engine/*.hpp" "${SDK_ROOT}/include/Engine/*.inl")
    set(PUBLIC_ENGINE_HEADERS Api.hpp Standalone.hpp Scene/ManagedBridgeAbi.hpp Scene/ManagedBridgeContract.inl)
    foreach(OLD_ENGINE_HEADER IN LISTS OLD_ENGINE_HEADERS)
        file(RELATIVE_PATH HEADER_NAME "${SDK_ROOT}/include/Engine" "${OLD_ENGINE_HEADER}")
        list(FIND PUBLIC_ENGINE_HEADERS "${HEADER_NAME}" PUBLIC_HEADER_INDEX)
        if(PUBLIC_HEADER_INDEX EQUAL -1)
            file(REAL_PATH "${OLD_ENGINE_HEADER}" HEADER_REAL_PATH)
            cmake_path(IS_PREFIX SDK_REAL_PATH "${HEADER_REAL_PATH}" NORMALIZE HEADER_INSIDE_SDK)
            if(NOT HEADER_INSIDE_SDK)
                message(FATAL_ERROR "StageFBZZSDK: refusing redirected internal header ${OLD_ENGINE_HEADER}")
            endif()
            file(REMOVE "${OLD_ENGINE_HEADER}")
        endif()
    endforeach()
    return()
endif()

foreach(REQUIRED ASSIMP_DLL EDITOR_DIR)
    if(NOT DEFINED ${REQUIRED} OR "${${REQUIRED}}" STREQUAL "")
        message(FATAL_ERROR "StageFBZZSDK: ${REQUIRED} is required")
    endif()
endforeach()

# @note SDK への上書き公開では古いファイルが残るので、今回のビルド元でも存在を確認する。
set(PACKAGE_LAUNCHER "${EDITOR_DIR}/FBZZPackageLauncher.exe")
if(NOT EXISTS "${PACKAGE_LAUNCHER}" OR IS_DIRECTORY "${PACKAGE_LAUNCHER}")
    message(FATAL_ERROR "StageFBZZSDK: FBZZPackageLauncher.exe is missing in ${EDITOR_DIR}")
endif()

file(MAKE_DIRECTORY "${SDK_ROOT}/bin/${CONFIG}" "${SDK_ROOT}/tools/${CONFIG}/Editor")

# @note Assimp は CMake target ではなく install export に含まれないため、runtime を明示配置する。
# @note ImGui は FBZZ::ImGui の install 処理が bin へ配置するため、ここでは重複コピーしない。
file(COPY "${ASSIMP_DLL}" DESTINATION "${SDK_ROOT}/bin/${CONFIG}")

# @note Agility DLL は開発用 Editor の配置履歴によらず、固定パッケージから同期する。
file(COPY "${EDITOR_DIR}/" DESTINATION "${SDK_ROOT}/tools/${CONFIG}/Editor" PATTERN "D3D12" EXCLUDE)

if(DEFINED PIX_RUNTIME_DLL AND NOT "${PIX_RUNTIME_DLL}" STREQUAL "")
    if(NOT EXISTS "${PIX_RUNTIME_DLL}")
        message(FATAL_ERROR "StageFBZZSDK: PIX runtime is missing: ${PIX_RUNTIME_DLL}")
    endif()
    # @note Do not depend on a previous Editor POST_BUILD copy for the imported event runtime.
    file(COPY "${PIX_RUNTIME_DLL}" DESTINATION "${SDK_ROOT}/bin/${CONFIG}")
endif()

set(AGILITY_RUNTIME_DLLS)
if(DX12_ENABLED)
    foreach(REQUIRED AGILITY_ROOT DXC_ROOT)
        if(NOT DEFINED ${REQUIRED} OR "${${REQUIRED}}" STREQUAL "")
            message(FATAL_ERROR "StageFBZZSDK: ${REQUIRED} is required for DX12")
        endif()
    endforeach()
    set(AGILITY_RUNTIME_DLLS D3D12Core.dll)
    # @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12Redistributable.html#d3d12-debug-layer
    if(NOT CONFIG STREQUAL "Release")
        list(APPEND AGILITY_RUNTIME_DLLS d3d12SDKLayers.dll)
    endif()
    file(COPY "${DXC_ROOT}/bin/x64/dxcompiler.dll" "${DXC_ROOT}/bin/x64/dxil.dll"
        DESTINATION "${SDK_ROOT}/bin/${CONFIG}")
    file(MAKE_DIRECTORY "${SDK_ROOT}/tools/${CONFIG}/DXC")
    file(COPY "${DXC_ROOT}/bin/x64/dxc.exe" "${DXC_ROOT}/bin/x64/dxcompiler.dll" "${DXC_ROOT}/bin/x64/dxil.dll"
        DESTINATION "${SDK_ROOT}/tools/${CONFIG}/DXC")
endif()

# @note SDK が所有する D3D12 配下から配布対象外のファイルを除く。必要な DLL は内容が変わった場合だけ更新する。
file(REAL_PATH "${SDK_ROOT}" SDK_REAL_PATH)
foreach(AGILITY_DIRECTORY "${SDK_ROOT}/bin/${CONFIG}/D3D12" "${SDK_ROOT}/tools/${CONFIG}/Editor/D3D12")
    file(REAL_PATH "${AGILITY_DIRECTORY}" AGILITY_REAL_PATH)
    cmake_path(IS_PREFIX SDK_REAL_PATH "${AGILITY_REAL_PATH}" NORMALIZE AGILITY_INSIDE_SDK)
    if(NOT AGILITY_INSIDE_SDK OR IS_SYMLINK "${AGILITY_DIRECTORY}")
        message(FATAL_ERROR "StageFBZZSDK: refusing redirected Agility directory: ${AGILITY_DIRECTORY}")
    endif()
    file(GLOB_RECURSE STAGED_AGILITY_FILES LIST_DIRECTORIES false
        RELATIVE "${AGILITY_DIRECTORY}" "${AGILITY_DIRECTORY}/*")
    foreach(STAGED_FILE IN LISTS STAGED_AGILITY_FILES)
        set(STAGED_PATH "${AGILITY_DIRECTORY}/${STAGED_FILE}")
        if(STAGED_FILE IN_LIST AGILITY_RUNTIME_DLLS AND NOT IS_SYMLINK "${STAGED_PATH}")
            continue()
        endif()
        file(REMOVE "${STAGED_PATH}")
        if(EXISTS "${STAGED_PATH}" OR IS_SYMLINK "${STAGED_PATH}")
            message(FATAL_ERROR "StageFBZZSDK: could not remove obsolete Agility file: ${STAGED_PATH}")
        endif()
    endforeach()
    if(DX12_ENABLED)
        file(MAKE_DIRECTORY "${AGILITY_DIRECTORY}")
        foreach(AGILITY_DLL IN LISTS AGILITY_RUNTIME_DLLS)
            file(COPY_FILE "${AGILITY_ROOT}/build/native/bin/x64/${AGILITY_DLL}"
                "${AGILITY_DIRECTORY}/${AGILITY_DLL}" ONLY_IF_DIFFERENT)
        endforeach()
    endif()
endforeach()

# @note SDK/bin is authoritative even when an unchanged Editor executable skipped its POST_BUILD runtime copy.
set(EDITOR_RUNTIME_DLLS FBZZMath.dll FBZZPhysics.dll FBZZFluid.dll FBZZEngine.dll FBZZCore.dll FBZZGraphics.dll imgui.dll)
if(CONFIG STREQUAL "Debug")
    list(APPEND EDITOR_RUNTIME_DLLS assimp-vc145-mtd.dll)
else()
    list(APPEND EDITOR_RUNTIME_DLLS assimp-vc145-mt.dll)
endif()
foreach(RUNTIME_DLL IN LISTS EDITOR_RUNTIME_DLLS)
    if(NOT EXISTS "${SDK_ROOT}/bin/${CONFIG}/${RUNTIME_DLL}")
        message(FATAL_ERROR "StageFBZZSDK: installed runtime is missing: bin/${CONFIG}/${RUNTIME_DLL}")
    endif()
endforeach()
file(GLOB INSTALLED_RUNTIME_DLLS LIST_DIRECTORIES false "${SDK_ROOT}/bin/${CONFIG}/*.dll")
# @see https://cmake.org/cmake/help/latest/command/file.html#copy-file ONLY_IF_DIFFERENT compares contents rather than source timestamps.
foreach(INSTALLED_RUNTIME_DLL IN LISTS INSTALLED_RUNTIME_DLLS)
    get_filename_component(RUNTIME_DLL "${INSTALLED_RUNTIME_DLL}" NAME)
    file(COPY_FILE "${INSTALLED_RUNTIME_DLL}" "${SDK_ROOT}/tools/${CONFIG}/Editor/${RUNTIME_DLL}" ONLY_IF_DIFFERENT)
endforeach()
# @note SDK 版 Editor の告知は開発出力の POST_BUILD 履歴によらず公開済み原本から配置する。
if(EXISTS "${SDK_ROOT}/share/fbzz/licenses")
    file(COPY "${SDK_ROOT}/share/fbzz/licenses/" DESTINATION "${SDK_ROOT}/tools/${CONFIG}/Editor/EngineLicenses")
endif()

# @note 構成別の公開時刻。作業世代は毎回同じIDへ上書きされるため、IDだけでは最新性を判定できない。
# @note install/file(COPY)は内容が同じfileをcopyせずmtimeも更新しないので、manifestや
# @note binaryの時刻は公開時刻として信用できない。公開のたびに必ず書き換わるstampを置く。
string(TIMESTAMP SDK_PUBLISH_TIME "%Y-%m-%dT%H:%M:%SZ" UTC)
file(WRITE "${SDK_ROOT}/bin/${CONFIG}/published.stamp" "${SDK_PUBLISH_TIME}\n")
