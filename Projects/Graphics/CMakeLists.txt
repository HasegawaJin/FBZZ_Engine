# @file    CMakeLists.txt
# @brief   Scene に依存しない描画ライブラリと非公開 DX12 バックエンド。
# @author  Hasegawa Jin
# @date    2026-09-21
option(FBZZ_ENABLE_DX12 "Build the Direct3D 12 backend" ON)
set(DIRECTXTEX_INCLUDE "${CMAKE_SOURCE_DIR}/ThirdParty/DirectXTex/include")
set(DIRECTXTEX_LIB_DEBUG "${CMAKE_SOURCE_DIR}/ThirdParty/DirectXTex/lib/x64/Debug/DirectXTex.lib")
set(DIRECTXTEX_LIB_RELEASE "${CMAKE_SOURCE_DIR}/ThirdParty/DirectXTex/lib/x64/Release/DirectXTex.lib")
file(GLOB_RECURSE GRAPHICS_SOURCES CONFIGURE_DEPENDS src/*.cpp src/*.hpp include/*.hpp)
if(NOT FBZZ_ENABLE_DX12)
    list(FILTER GRAPHICS_SOURCES EXCLUDE REGEX "/Platform/DX12/")
endif()
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${GRAPHICS_SOURCES})
add_library(FBZZGraphics SHARED ${GRAPHICS_SOURCES})
set(bindingSource "${CMAKE_SOURCE_DIR}/Assets/Shaders/Common/Binding.hlsli")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${bindingSource}")
file(STRINGS "${bindingSource}" bindingSlots REGEX "^#define ([A-Z0-9_]+_SLOT|BINDING_COUNT_[A-Z_]+) +[0-9]+$")
foreach(binding IN LISTS bindingSlots)
    if(binding MATCHES "^#define BINDING_COUNT_([A-Z_]+) +([0-9]+)$")
        string(APPEND COUNT_SLOTS "inline constexpr uint32_t ${CMAKE_MATCH_1} = ${CMAKE_MATCH_2};\n")
        continue()
    endif()
    if(NOT binding MATCHES "^#define (CB|TEX|SB|SRV|UAV|VS_SB|SAMPLER)_([A-Z0-9_]+)_SLOT +([0-9]+)$")
        message(FATAL_ERROR "Unknown shader binding: ${binding}")
    endif()
    set(kind "${CMAKE_MATCH_1}")
    set(name "${CMAKE_MATCH_2}")
    set(slot "${CMAKE_MATCH_3}")
    if(kind MATCHES "^(TEX|SB)$")
        set(kind SRV)
    endif()
    string(APPEND ${kind}_SLOTS "inline constexpr uint32_t ${name} = ${slot};\n")
endforeach()
set(bindingInclude "${CMAKE_CURRENT_BINARY_DIR}/include")
set(bindingHeader "Graphics/Renderer/Commands/ShaderBindingSlots.hpp")
configure_file(ShaderBindingSlots.hpp.in "${bindingInclude}/${bindingHeader}" @ONLY)
install(FILES "${bindingInclude}/${bindingHeader}" DESTINATION "include/Graphics/Renderer/Commands")
set_target_properties(FBZZGraphics PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS OFF EXPORT_NAME Graphics)
target_include_directories(FBZZGraphics
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>" "$<BUILD_INTERFACE:${bindingInclude}>" "$<INSTALL_INTERFACE:include>"
    PRIVATE "${DIRECTXTEX_INCLUDE}" "${CMAKE_SOURCE_DIR}/ThirdParty/Stb")
target_compile_definitions(FBZZGraphics PRIVATE FBZZ_ENABLE_DX12=$<BOOL:${FBZZ_ENABLE_DX12}>)
target_link_libraries(FBZZGraphics PUBLIC FBZZCore FBZZMath
    PRIVATE ImGui d3d12 dxgi dxguid d3dcompiler
    "$<$<CONFIG:Debug>:${DIRECTXTEX_LIB_DEBUG}>"
    "$<$<OR:$<CONFIG:Release>,$<CONFIG:Development>>:${DIRECTXTEX_LIB_RELEASE}>")
fbzz_use_std_pch(FBZZGraphics)
fbzz_use_unity_build(FBZZGraphics EXCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/src/Renderer/Text/StbFontImpl.cpp")

if(FBZZ_ENABLE_DX12)
    # @note 診断用 DXIL は DLL へ埋め込み、実行時の Assets・GUID・DXC reflection に依存しない。
    # @see https://github.com/microsoft/DirectXShaderCompiler/blob/main/include/dxc/Support/HLSLOptions.td -Fh / -Vn.
    set(errorShaderSource "${CMAKE_CURRENT_SOURCE_DIR}/src/Renderer/Platform/DX12/ErrorMaterial.hlsl")
    # @note ErrorMaterial.hlsl が (間接的に) include する正本。DXC の -I で解決する Assets/Shaders 側のファイルで、
    # @note ここに載せないと正本を変えても埋め込み DXIL が再生成されない。include を足したら併せて足すこと。
    set(errorShaderIncludes
        "${bindingSource}"
        "${CMAKE_SOURCE_DIR}/Assets/Shaders/Common/Constants.hlsli"
        "${CMAKE_SOURCE_DIR}/Assets/Shaders/Common/CameraConstants.hlsli"
        "${CMAKE_SOURCE_DIR}/Assets/Shaders/Common/LightConstants.hlsli"
        "${CMAKE_SOURCE_DIR}/Assets/Shaders/Common/ShadowConstants.hlsli"
        "${CMAKE_SOURCE_DIR}/Assets/Shaders/Common/AdvancedGraphicsConstants.hlsli")
    foreach(variant Surface Skinned Pixel)
        if(variant STREQUAL "Pixel")
            set(errorEntry PSMain)
            set(errorProfile ps_6_8)
        else()
            set(errorEntry VSMain)
            set(errorProfile vs_6_8)
        endif()
        if(variant STREQUAL "Skinned")
            set(errorSkinned 1)
        else()
            set(errorSkinned 0)
        endif()
        set(errorHeader "${CMAKE_CURRENT_BINARY_DIR}/Error${variant}Bytecode.inl")
        string(TOUPPER "${variant}" errorVariantName)
        add_custom_command(OUTPUT "${errorHeader}"
            COMMAND "${FBZZ_DXC_EXECUTABLE}" "${errorShaderSource}"
                -E ${errorEntry} -T ${errorProfile} -HV 2021 -O3
                -D "FBZZ_ERROR_SKINNED=${errorSkinned}"
                -I "${CMAKE_SOURCE_DIR}/Assets/Shaders"
                -Fh "${errorHeader}" -Vn "ERROR_${errorVariantName}_BYTECODE"
            DEPENDS "${errorShaderSource}" ${errorShaderIncludes} "${FBZZ_DXC_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt"
            VERBATIM)
        list(APPEND errorShaderHeaders "${errorHeader}")
    endforeach()
    add_custom_target(FBZZEmbeddedShaders DEPENDS ${errorShaderHeaders})
    add_dependencies(FBZZGraphics FBZZEmbeddedShaders)
    target_sources(FBZZGraphics PRIVATE ${errorShaderHeaders})
    # @note DX 型と Agility / DXC ヘッダーは Graphics の非公開実装だけが使う。
    # @see https://devblogs.microsoft.com/directx/gettingstarted-dx12agility/ Include path ordering.
    target_include_directories(FBZZGraphics BEFORE PRIVATE
        "${FBZZ_AGILITY_ROOT}/build/native/include" "${FBZZ_DXC_ROOT}/include"
        "${CMAKE_CURRENT_BINARY_DIR}")
    configure_file("${CMAKE_SOURCE_DIR}/CMake/GraphicsRuntimeContract.hpp.in"
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsRuntimeContract.hpp" @ONLY)
    target_link_libraries(FBZZGraphics PRIVATE version)
    # @note USE_PIX enables official named events in Release as well as Debug; SDK types never escape backend sources.
    # @see https://github.com/microsoft/PixEvents Using the prebuilt runtime and pix3.h.
    target_compile_definitions(FBZZGraphics PRIVATE USE_PIX)
    target_link_libraries(FBZZGraphics PRIVATE WinPixEventRuntime)
    add_custom_command(TARGET FBZZGraphics POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:WinPixEventRuntime>"
            "$<TARGET_FILE_DIR:FBZZGraphics>/WinPixEventRuntime.dll"
        VERBATIM
    )
    fbzz_stage_agility_sdk(FBZZGraphics)
else()
    # @note Editor / Launcher 側の DXC 配置判定もこの変数を見る。
    unset(FBZZ_DXC_RUNTIME_DIRECTORY CACHE)
endif()
