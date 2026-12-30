/// @file    WaterShaderTests.cpp
/// @brief   水面の波・水深・光学・LODを実 GPU の読み戻しで検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include "../../Fixtures/EmptyOwnerFixture.hpp"
#include <TestKit/TestKit.hpp>
#include <TestKit/Graphics/ShaderPath.hpp>
#include <TestKit/Graphics/ValidationMessages.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/FroxelFogConstantsCB.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Constants/ShadowConstantsCB.hpp>
#include <Graphics/Frame/Constants/WaterConstantsCB.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterDetailNoise.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterMediumResources.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterMediumAtlasPass.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterInterfacePass.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Resources/AssetPathService.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/ShaderCapabilities.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Graphics/Frame/Constants/LightConstantsCB.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <cstring>
#include <initializer_list>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/RHI/Shaders/ShaderPathResolver.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <Core/Logger/ILogSink.hpp>
#include <Math/Scalar/MathUtils.hpp>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#pragma comment(lib, "ole32.lib")
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::tests {
namespace {

std::filesystem::path ResolveWaterShaderFile(const std::filesystem::path& requested)
{
    return testkit::ResolveShaderPath(requested, FBZZ_GRAPHICS_SHADER_ROOT);
}

struct WaterMeshTestMetadata {
    uint32_t indexCount = 0;
    uint32_t vertexStride = 0;
    uint32_t patchCount = 0;
    uint32_t reserved = 0;
};
static_assert(sizeof(WaterMeshTestMetadata) == 16);

struct MeshDispatchTestArguments {
    uint32_t groupCountX = 0;
    uint32_t groupCountY = 0;
    uint32_t groupCountZ = 0;
};
static_assert(sizeof(MeshDispatchTestArguments) == 12);

class WaterShaderTest : public testkit::Fixture, private core::ILogSink {
protected:
    static constexpr uint32_t EXTENT = 128;
    static constexpr uint32_t CELLS_X = 32;
    static constexpr uint32_t CELLS_Z = 32;
    static constexpr float WATER_X = 8.0f;
    static constexpr float WATER_Z = 6.0f;

    void SetUp() override
    {
        testkit::Fixture::SetUp();
        core::Logger::AddSink(this);
        m_comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ASSERT_TRUE(SUCCEEDED(m_comResult));
        m_window = CreateWindowExW(0, L"STATIC", L"Water shader test", WS_POPUP,
            0, 0, EXTENT, EXTENT, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(m_window, nullptr);
        m_bundle = renderer::CreateRenderer(renderer::RendererBackend::DX12, m_window, EXTENT, EXTENT);
        ASSERT_NE(m_bundle.renderer, nullptr);
        m_bundle.renderer->SetRenderWhenOccluded(true);
        // 実描画パスの相対 shader path も、起動ディレクトリに依存せず同じ正本へ解決する。
        renderer::SetShaderPathResolver(ResolveWaterShaderFile);
        m_resources = std::make_unique<renderer::ResourceManager>(*m_bundle.renderer);
        auto& resources = *m_resources;
        const auto shaderRoot = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
        m_waterShader = resources.Shaders().Load((shaderRoot / "Water/Water.hlsl").generic_string());
        m_selectionShader = resources.Shaders().Load((shaderRoot / "Water/WaterSelection.hlsl").generic_string());
        m_depthShader = resources.Shaders().Load((shaderRoot / "Pipeline/Shadow/ShadowMap.hlsl").generic_string());
        m_colorTarget = resources.RenderTargets().Create(EXTENT, EXTENT,
            renderer::RenderTargetDesc{1, renderer::Format::RGBA16F, false});
        m_selectionTarget = resources.RenderTargets().Create(EXTENT, EXTENT, renderer::CameraDepthTargetDesc(1));
        m_depthTarget = resources.RenderTargets().Create(EXTENT, EXTENT, renderer::CameraDepthTargetDesc(0));
        m_environment = resources.RenderTargets().CreateCubemap(1);
        m_colorState = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
        m_depthState = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON});
        ASSERT_TRUE(m_waterShader && m_selectionShader && m_depthShader && m_colorTarget && m_selectionTarget && m_depthTarget
            && m_environment && m_colorState && m_depthState);

        const uint8_t black[] = {0, 0, 0, 255};
        const uint8_t white[] = {255, 255, 255, 255};
        const uint8_t neutral[] = {128, 128, 128, 255};
        m_black = resources.Textures().Create(black, 1, 1);
        m_white = resources.Textures().Create(white, 1, 1);
        m_neutral = resources.Textures().Create(neutral, 1, 1);
        m_velocityField = resources.Textures().Create3D(black, 1, 1, 1);
        ASSERT_TRUE(m_black && m_white && m_neutral && m_velocityField);

        std::vector<renderer::WaterVertex> vertices;
        std::vector<uint32_t> indices;
        vertices.reserve((CELLS_X + 1) * (CELLS_Z + 1));
        indices.reserve(CELLS_X * CELLS_Z * 6);
        for (uint32_t z = 0; z <= CELLS_Z; ++z) {
            for (uint32_t x = 0; x <= CELLS_X; ++x) {
                const float u = static_cast<float>(x) / CELLS_X;
                const float v = static_cast<float>(z) / CELLS_Z;
                vertices.push_back({{(u - 0.5f) * WATER_X, 0, (v - 0.5f) * WATER_Z}, {u, v}});
            }
        }
        for (uint32_t z = 0; z < CELLS_Z; ++z) {
            for (uint32_t x = 0; x < CELLS_X; ++x) {
                const uint32_t i = z * (CELLS_X + 1) + x;
                indices.insert(indices.end(), {i, i + CELLS_X + 1, i + 1,
                    i + 1, i + CELLS_X + 1, i + CELLS_X + 2});
            }
        }
        m_vertexBuffer = resources.Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(renderer::WaterVertex),
            sizeof(renderer::WaterVertex));
        for (auto& vertex : vertices) vertex.position = {vertex.uv.x, 0, vertex.uv.y};
        m_normalizedVertexBuffer = resources.Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(renderer::WaterVertex),
            sizeof(renderer::WaterVertex));
        m_indexBuffer = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
        m_indexCount = static_cast<uint32_t>(indices.size());
        const renderer::Vertex bottom[] = {
            {{-16, -2, -16}, {0, 1, 0}, {1, 0, 0}, {0, 0}},
            {{-16, -2,  16}, {0, 1, 0}, {1, 0, 0}, {0, 1}},
            {{ 16, -2, -16}, {0, 1, 0}, {1, 0, 0}, {1, 0}},
            {{ 16, -2, -16}, {0, 1, 0}, {1, 0, 0}, {1, 0}},
            {{-16, -2,  16}, {0, 1, 0}, {1, 0, 0}, {0, 1}},
            {{ 16, -2,  16}, {0, 1, 0}, {1, 0, 0}, {1, 1}},
        };
        m_bottomBuffer = resources.Buffers().CreateVertex(bottom, sizeof(bottom), sizeof(renderer::Vertex));
        m_cameraCB = resources.Buffers().CreateConstant(sizeof(renderer::PerFrameCB));
        m_waterCB = resources.Buffers().CreateConstant(sizeof(renderer::WaterCB));
        m_effectCB = resources.Buffers().CreateConstant(sizeof(renderer::WaterEffectParams));
        m_lightCB = resources.Buffers().CreateConstant(sizeof(renderer::LightConstantsCB));
        m_shadowCB = resources.Buffers().CreateConstant(sizeof(renderer::ShadowConstantsCB));
        m_advancedCB = resources.Buffers().CreateConstant(sizeof(renderer::AdvancedGraphicsCB));
        m_objectCB = resources.Buffers().CreateConstant(sizeof(renderer::PerObjectCB));
        ASSERT_TRUE(m_vertexBuffer && m_normalizedVertexBuffer && m_indexBuffer && m_bottomBuffer && m_cameraCB && m_waterCB
            && m_effectCB && m_lightCB && m_shadowCB && m_advancedCB && m_objectCB);
    }

    void TearDown() override
    {
        m_resources.reset();
        if (m_bundle.renderer) {
            m_bundle.renderer->Shutdown();
        }
        m_bundle.imguiRenderer.reset();
        m_bundle.renderer.reset();
        renderer::SetShaderPathResolver(nullptr);
        core::Logger::RemoveSink(this);
        if (m_window) {
            DestroyWindow(m_window);
        }
        if (SUCCEEDED(m_comResult)) {
            CoUninitialize();
        }
        testkit::Fixture::TearDown();
    }

    renderer::WaterCB MakeWater() const
    {
        renderer::WaterCB water{};
        water.worldMatrix = math::Matrix4::Identity();
        water.shallowColorDepth = {1, 1, 1, 1};
        water.deepColorDepth = {1, 1, 1, 10};
        water.surfaceParams = {0, 0, 0, 5};
        water.normalParams = {WATER_X, WATER_Z, 1, 0};
        water.timeParams = {WATER_X / CELLS_X, WATER_Z / CELLS_Z, 1, 0};
        water.detailParams = {0.1f, 0, 0, 1};
        water.flowParams = {1, 0, 1, 0};
        water.crestFoamParams = {};
        water.foamColorRoughness = {0.95f, 0.98f, 1, 0.7f};
        return water;
    }

    renderer::WaterCB MakeOpticalWater() const
    {
        auto water = MakeWater();
        water.surfaceParams = {1, 0, 0, 5};
        water.shallowColorDepth = {1, 1, 1, 1};
        water.deepColorDepth = {1, 1, 1, 1};
        water.foamParams = {};
        water.crestFoamParams = {};
        water.reflectParams = {};
        water.waveControls = {0, 0, 0, 1};
        water.absorptionCoefficients = {};
        water.scatteringCoefficients = {};
        water.opticalParams = {1, 0, 0, 0};
        water.waveDepthParams = {};
        water.terrainInfoParams = {};
        return water;
    }

    renderer::LightConstantsCB MakeDarkLight() const
    {
        renderer::LightConstantsCB light{};
        light.lightDir = {0, -1, 0};
        light.lightColor = {};
        light.lightIntensity = 0;
        light.skyDimmer = 0;
        light.ambientColor = {};
        return light;
    }

    struct VisualOverrides {
        renderer::WaterEffectParams effects{};
        renderer::AdvancedGraphicsCB advanced{};
        math::Vector4 background{};
        bool environmentGradient = false;
        bool ssrEnabled = false;
        renderer::ResourceHandle<renderer::BufferTag> depthVertices;
        uint32_t depthVertexCount = 0;
        renderer::ResourceHandle<renderer::StructuredBufferTag> mediumTable;
    };

    bool SetVisualExtent(uint32_t extent)
    {
        if (extent < EXTENT || extent > 1024) {
            return false;
        }
        m_colorTarget = m_resources->RenderTargets().Create(extent, extent,
            renderer::RenderTargetDesc{1, renderer::Format::RGBA16F, false});
        m_depthTarget = m_resources->RenderTargets().Create(extent, extent, renderer::CameraDepthTargetDesc(0));
        m_bundle.renderer->Resize(extent, extent);
        m_captureExtent = extent;
        return m_colorTarget.IsValid() && m_depthTarget.IsValid();
    }

    std::vector<float> RenderOpticalWater(const renderer::Camera& camera, const renderer::WaterCB& water,
        const renderer::LightConstantsCB& light, bool hasBottom = false,
        renderer::ResourceHandle<renderer::TextureTag> sceneColor = {})
    {
        return RenderWater(camera, water, false, hasBottom, false, nullptr, nullptr, {}, 0, {}, &light, sceneColor);
    }

    bool PrepareSharedGrid(uint32_t cells)
    {
        auto& resources = *m_resources;
        std::vector<renderer::WaterVertex> vertices;
        for (uint32_t z = 0; z <= cells; ++z) {
            for (uint32_t x = 0; x <= cells; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(cells);
                const float v = static_cast<float>(z) / static_cast<float>(cells);
                vertices.push_back({{u, 0, v}, {u, v}});
            }
        }
        m_sharedVertexBuffer = resources.Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(renderer::WaterVertex),
            sizeof(renderer::WaterVertex));
        if (!m_sharedVertexBuffer) {
            return false;
        }
        for (uint8_t mask = 0; mask < 16; ++mask) {
            std::vector<uint32_t> indices;
            if (!renderer::BuildSurfacePatchIndices(cells, mask, indices)) {
                return false;
            }
            m_sharedIndexBuffers[mask] = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
            m_sharedIndexCounts[mask] = static_cast<uint32_t>(indices.size());
            if (!m_sharedIndexBuffers[mask]) {
                return false;
            }
        }
        m_sharedCells = cells;
        return true;
    }

    bool PrepareRasterStrips(uint32_t cells)
    {
        auto& resources = *m_resources;
        std::vector<uint32_t> strip;
        if (!renderer::BuildRegularSurfaceStripIndices(CELLS_X, CELLS_Z, strip)) {
            return false;
        }
        m_regularStrip.count = static_cast<uint32_t>(strip.size());
        m_regularStrip.buffer = resources.Buffers().CreateIndex(strip.data(), m_regularStrip.count);
        if (!m_regularStrip.buffer || !PrepareSharedGrid(cells)) {
            return false;
        }
        for (uint8_t mask = 0; mask < m_sharedStrips.size(); ++mask) {
            if (!renderer::BuildSurfacePatchStripIndices(cells, mask, strip)) {
                return false;
            }
            auto& buffer = m_sharedStrips[mask];
            buffer.count = static_cast<uint32_t>(strip.size());
            buffer.buffer = resources.Buffers().CreateIndex(strip.data(), buffer.count);
            if (!buffer.buffer) {
                return false;
            }
        }
        return true;
    }

    std::vector<float> RenderWater(const renderer::Camera& camera, const renderer::WaterCB& water,
        bool selection, bool hasBottom, bool normalizedVertices = false,
        const renderer::SurfacePatchSelection* patches = nullptr, const math::Vector3* ambientOverride = nullptr,
        renderer::ResourceHandle<renderer::TextureTag> rippleOverride = {}, float rippleRingStrength = 0,
        renderer::ResourceHandle<renderer::TextureTag> foamMaskOverride = {},
        const renderer::LightConstantsCB* lightOverride = nullptr,
        renderer::ResourceHandle<renderer::TextureTag> sceneColorOverride = {},
        const renderer::SurfacePatchLodSettings* morphSettings = nullptr,
        const renderer::SurfacePatchView* morphView = nullptr,
        renderer::ResourceHandle<renderer::BufferTag> vertexBufferOverride = {},
        renderer::ResourceHandle<renderer::BufferTag> indexBufferOverride = {},
        uint32_t indexCountOverride = 0,
        renderer::ResourceHandle<renderer::TextureTag> detailNoiseOverride = {}, const VisualOverrides* visual = nullptr,
        bool instancePatches = false, renderer::ResourceHandle<renderer::ShaderTag> shaderOverride = {},
        bool meshDispatch = false, bool meshIndirect = false,
        renderer::ResourceHandle<renderer::ConstantBufferTag> appearanceOverride = {})
    {
        auto& resources = *m_resources;
        auto& device = *m_bundle.renderer;
        resources.Lifetime().AdvanceFrame();
        device.BeginFrame();
        auto frame = renderer::MakeCameraFrameCB(camera, 0, 0);
        frame.waterSsrEnabled = visual && visual->ssrEnabled ? 1.0f : 0.0f;
        renderer::WaterEffectParams effects{};
        effects.rimGlowStrength = 0;
        effects.minShallowAlpha = 0;
        effects.specularStrength = 0;
        effects.rippleRingStrength = rippleRingStrength;
        if (visual) {
            effects = visual->effects;
        }
        renderer::LightConstantsCB light{};
        light.lightDir = {0, -1, 0};
        light.lightColor = {1, 1, 1};
        light.skyDimmer = 0;
        light.ambientColor = hasBottom ? math::Vector3{} : math::Vector3{1, 1, 1};
        if (ambientOverride) {
            light.ambientColor = *ambientOverride;
        }
        if (lightOverride) {
            light = *lightOverride;
        }
        renderer::ShadowConstantsCB shadow{};
        renderer::AdvancedGraphicsCB advanced{};
        if (visual) {
            advanced = visual->advanced;
        }
        renderer::PerObjectCB object{};
        object.world = object.worldInvTranspose = math::Matrix4::Identity();
        resources.Update(m_cameraCB, &frame, sizeof(frame));
        resources.Update(m_waterCB, &water, sizeof(water));
        resources.Update(m_effectCB, &effects, sizeof(effects));
        resources.Update(m_lightCB, &light, sizeof(light));
        resources.Update(m_shadowCB, &shadow, sizeof(shadow));
        resources.Update(m_advancedCB, &advanced, sizeof(advanced));
        resources.Update(m_objectCB, &object, sizeof(object));

        // 未使用の IBL も正しい Cube SRV を束縛し、宣言次元の異なる null SRV に依存しない。
        for (uint32_t face = 0; face < 6; ++face) {
            device.SetRenderTargetFace(m_environment, face, 0, resources);
            static constexpr math::Vector4 SKY_FACES[] = {
                {0.18f, 0.30f, 0.48f, 1}, {0.18f, 0.30f, 0.48f, 1},
                {0.10f, 0.24f, 0.50f, 1}, {0.04f, 0.06f, 0.08f, 1},
                {0.28f, 0.40f, 0.57f, 1}, {0.24f, 0.34f, 0.50f, 1}};
            device.Clear(visual && visual->environmentGradient ? SKY_FACES[face] : math::Vector4{});
        }
        device.SetRenderTarget(m_depthTarget, resources);
        device.ClearDepth();
        if (hasBottom) {
            renderer::DrawCall bottom;
            bottom.vertexBuffer = visual && visual->depthVertices.IsValid() ? visual->depthVertices : m_bottomBuffer;
            bottom.vertexCount = visual && visual->depthVertices.IsValid() ? visual->depthVertexCount : 6;
            bottom.shader = m_depthShader;
            bottom.pipelineState = m_depthState;
            bottom.constantBuffers[0] = m_cameraCB;
            bottom.constantBuffers[1] = m_objectCB;
            device.Submit(bottom, resources);
        }

        device.SetRenderTarget(m_colorTarget, resources);
        device.Clear(visual ? visual->background : math::Vector4{});
        renderer::DrawCall draw;
        draw.vertexBuffer = vertexBufferOverride.IsValid() ? vertexBufferOverride
            : patches ? m_sharedVertexBuffer
            : normalizedVertices ? m_normalizedVertexBuffer : m_vertexBuffer;
        draw.indexBuffer = indexBufferOverride.IsValid() ? indexBufferOverride : m_indexBuffer;
        draw.indexCount = indexCountOverride > 0 ? indexCountOverride : m_indexCount;
        draw.shader = shaderOverride.IsValid() ? shaderOverride : selection ? m_selectionShader : m_waterShader;
        draw.pipelineState = m_colorState;
        draw.constantBuffers[0] = m_cameraCB;
        draw.constantBuffers[1] = m_waterCB;
        draw.constantBuffers[2] = appearanceOverride.IsValid() ? appearanceOverride : m_effectCB;
        draw.constantBuffers[3] = m_lightCB;
        draw.constantBuffers[4] = m_shadowCB;
        draw.constantBuffers[8] = m_advancedCB;
        draw.textures[3] = foamMaskOverride.IsValid() ? foamMaskOverride : m_black;
        draw.textures[4] = detailNoiseOverride.IsValid() ? detailNoiseOverride : m_neutral;
        draw.textures[5] = resources.RenderTargets().GetDepthTexture(m_depthTarget);
        draw.textures[6] = sceneColorOverride.IsValid() ? sceneColorOverride : m_white;
        draw.textures[8] = rippleOverride.IsValid() ? rippleOverride : m_neutral;
        draw.textures[9] = resources.RenderTargets().GetDepthTexture(m_depthTarget);
        draw.textures[17] = resources.RenderTargets().GetCubemapTexture(m_environment);
        draw.textures[26] = m_velocityField;
        if (visual && visual->mediumTable.IsValid()) {
            draw.auxiliaryPsBuffers[0] = visual->mediumTable;
            draw.textures[15] = m_white;
        }
        std::vector<renderer::ResourceHandle<renderer::StructuredBufferTag>> patchBuffers;
        std::vector<renderer::ResourceHandle<renderer::StructuredBufferTag>> meshArgumentBuffers;
        if (patches) {
            std::vector<std::array<math::Vector4, 12>> instances;
            renderer::WaterCB base{};
            uint8_t batchMask = 0;
            auto flush = [&] {
                if (instances.empty()) {
                    return;
                }
                base.patchCellSize.z = 2.0f;
                resources.Update(m_waterCB, &base, sizeof(base));
                draw.instanceBuffer = resources.Buffers().CreateStructured(instances.data(),
                    static_cast<uint32_t>(instances.size()), sizeof(instances.front()));
                EXPECT_TRUE(draw.instanceBuffer.IsValid());
                patchBuffers.push_back(draw.instanceBuffer);
                draw.instanceCount = static_cast<uint32_t>(instances.size());
                draw.indexBuffer = m_sharedIndexBuffers[batchMask];
                draw.indexCount = m_sharedIndexCounts[batchMask];
                if (meshDispatch) {
                    if (!m_waterMeshMetadataCB.IsValid())
                        m_waterMeshMetadataCB = resources.Buffers().CreateConstant(sizeof(WaterMeshTestMetadata));
                    const WaterMeshTestMetadata metadata{draw.indexCount, sizeof(renderer::WaterVertex),
                        draw.instanceCount, 0};
                    EXPECT_TRUE(m_waterMeshMetadataCB.IsValid());
                    resources.Update(m_waterMeshMetadataCB, &metadata, sizeof(metadata));
                    draw.constantBuffers[13] = m_waterMeshMetadataCB;
                    draw.vsRawBuffers[0] = m_sharedVertexBuffer;
                    draw.vsRawBuffers[1] = m_sharedIndexBuffers[batchMask];
                    draw.vertexBuffer = {};
                    draw.indexBuffer = {};
                    draw.indexCount = 0;
                    if (meshIndirect) {
                        const MeshDispatchTestArguments arguments{
                            (metadata.indexCount + 95u) / 96u, metadata.patchCount, 1u};
                        const auto indirect = resources.Buffers().CreateRWStructured(&arguments, 1,
                            sizeof(arguments));
                        EXPECT_TRUE(indirect.IsValid());
                        meshArgumentBuffers.push_back(indirect);
                        draw.indirectArguments = indirect;
                        draw.indirectCommandCount = 1;
                        draw.meshGroupCountX = 1;
                        draw.meshGroupCountY = 0;
                        draw.meshGroupCountZ = 0;
                    } else {
                        draw.meshGroupCountX = (metadata.indexCount + 95u) / 96u;
                        draw.meshGroupCountY = metadata.patchCount;
                        draw.meshGroupCountZ = 1;
                    }
                }
                device.Submit(draw, resources);
                instances.clear();
            };
            for (const auto& patch : patches->patches) {
                auto constants = water;
                constants.patchRect = {patch.uvMin.x, patch.uvMin.y, patch.uvMax.x, patch.uvMax.y};
                constants.patchCellSize = {patch.cellSize.x, patch.cellSize.y, 1, static_cast<float>(m_sharedCells)};
                for (size_t boundary = 0; boundary < 4; ++boundary) {
                    const auto edge = patch.edgeCellSize[boundary];
                    const auto corner = patch.cornerCellSize[boundary];
                    constants.patchEdgeCellSize[boundary] = {edge.x, edge.y, 0, 0};
                    constants.patchCornerCellSize[boundary] = {corner.x, corner.y, 0, 0};
                }
                if (morphSettings && morphView) {
                    constants.patchMorphView = {morphView->cameraPosition.x, morphView->cameraPosition.y,
                        morphView->cameraPosition.z, morphView->projectionScalePixels};
                    constants.patchMorphForward = {morphView->cameraForward.x, morphView->cameraForward.y,
                        morphView->cameraForward.z, morphView->orthographic ? 1.0f : 0.0f};
                    constants.patchMorphMetric = {morphView->minProjectionDistance, morphSettings->targetCellPixels,
                        morphSettings->nearDistance, morphSettings->nearCellSize};
                    constants.patchMorphParams = {morphSettings->morphEnabled ? 1.0f : 0.0f,
                        morphSettings->morphTransitionWidth, static_cast<float>(patch.depth), 3.0f};
                    constants.patchMorphCellSize = {patch.morphCellSize.x, patch.morphCellSize.y, 0, 0};
                }
                if (instancePatches) {
                    if (!instances.empty() && batchMask != patch.coarseEdgeMask) {
                        flush();
                    }
                    if (instances.empty()) {
                        base = constants;
                        batchMask = patch.coarseEdgeMask;
                    }
                    std::array<math::Vector4, 12> rows{};
                    rows[0] = constants.patchRect;
                    rows[1] = constants.patchCellSize;
                    for (size_t edge = 0; edge < 4; ++edge) {
                        rows[2 + edge] = constants.patchEdgeCellSize[edge];
                        rows[6 + edge] = constants.patchCornerCellSize[edge];
                    }
                    rows[10] = constants.patchMorphParams;
                    rows[11] = constants.patchMorphCellSize;
                    instances.push_back(rows);
                } else {
                    resources.Update(m_waterCB, &constants, sizeof(constants));
                    draw.indexBuffer = m_sharedIndexBuffers[patch.coarseEdgeMask];
                    draw.indexCount = m_sharedIndexCounts[patch.coarseEdgeMask];
                    device.Submit(draw, resources);
                }
            }
            flush();
        } else {
            device.Submit(draw, resources);
        }
        device.SetRenderTarget({}, resources);
        device.EndFrame();
        for (const auto buffer : patchBuffers) resources.Release(buffer);
        for (const auto buffer : meshArgumentBuffers) resources.Release(buffer);
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(m_colorTarget, resources, pixels, width, height));
        EXPECT_EQ(width, m_captureExtent);
        EXPECT_EQ(height, m_captureExtent);
        return pixels;
    }


    struct WaterRasterMeasurement {
        renderer::RasterGeometryMode mode = renderer::RasterGeometryMode::TRIANGLE_LIST;
        bool adaptive = false;
        bool profile = false;
        int indexEntries = 0;
        int triangles = 0;
        int draws = 0;
        std::vector<double> gpuMs;
    };

    std::vector<float> RenderProductionWater(const renderer::Camera& camera, renderer::WaterCB water,
        renderer::ResourceHandle<renderer::ShaderTag> shader = {},
        renderer::ResourceHandle<renderer::ConstantBufferTag> appearance = {}, bool poisonTextures = false,
        const char* captureName = nullptr, WaterRasterMeasurement* measurement = nullptr)
    {
        auto& resources = *m_resources;
        auto& device = *m_bundle.renderer;
        renderer::RenderSettings settings;
        if (measurement) {
            settings.geometry.rasterMode = measurement->mode;
        }
        auto& common = resources.Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>();
        renderer::RenderViewResources viewRes;
        renderer::RenderViewResources viewTargets;
        auto& sceneColor = viewTargets.waterSceneColorRT;
        auto& sceneDepth = viewTargets.waterSceneDepthRT;
        common.lightCB = m_lightCB;
        resources.Lifetime().AcquireOwnedSystem<renderer::ShadowResources>().shadowCB = m_shadowCB;
        viewRes.advancedGraphicsCB = m_advancedCB;
        common.defaultPSO = m_depthState;
        resources.Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>().postprocPSO = m_colorState;
        auto light = MakeDarkLight();
        light.lightColor = {1, 1, 1};
        light.lightIntensity = 0.75f;
        light.ambientColor = {0.3f, 0.3f, 0.3f};
        const renderer::ShadowConstantsCB shadow{};
        const renderer::AdvancedGraphicsCB advanced{};
        resources.Update(m_lightCB, &light, sizeof(light));
        resources.Update(m_shadowCB, &shadow, sizeof(shadow));
        resources.Update(m_advancedCB, &advanced, sizeof(advanced));
        auto scene = std::make_shared<renderer::RenderInputs>();
        renderer::RenderWaterInput input;
        input.constants = water;
        input.constants.wvpMatrix = camera.GetGpuViewProjection();
        input.shader = shader;
        input.appearanceParameters = appearance;
        if (poisonTextures) {
            input.appearanceTextures.fill(m_white);
        }
        input.foam = m_black;
        input.detailNoise = m_neutral;
        input.ripple = m_neutral;
        input.velocityField = m_velocityField;
        input.aabbMin = {-WATER_X * 0.5f, 0, -WATER_Z * 0.5f};
        input.aabbMax = { WATER_X * 0.5f, 0,  WATER_Z * 0.5f};
        input.margin = {0.5f, 1.0f};
        renderer::RenderWaterPatch patch;
        patch.vertexBuffer = m_vertexBuffer;
        patch.indexBuffer = m_indexBuffer;
        patch.indexCount = m_indexCount;
        patch.aabbMin = input.aabbMin;
        patch.aabbMax = input.aabbMax;
        patch.strip = m_regularStrip;
        input.patches.push_back(patch);
        if (measurement && measurement->adaptive) {
            input.adaptivePatchLod = true;
            input.patchMorphEnabled = true;
            input.patchLod.cellsPerPatch = m_sharedCells;
            input.patchLod.maxDepth = 6;
            input.patchLod.maxPatches = 256;
            input.patchLod.nearCellSize = 0.06f;
            input.patchLod.nearDistance = 6.0f;
            input.patchLod.targetCellPixels = 2.0f;
            input.patchLod.morphEnabled = true;
            input.patchVertexBuffer = m_sharedVertexBuffer;
            input.patchIndexBuffers = m_sharedIndexBuffers;
            input.patchIndexCounts = m_sharedIndexCounts;
            input.patchStrips = m_sharedStrips;
        }
        scene->EditView().water.push_back(std::move(input));
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings,
            m_selectionTarget, ~0u}};
        context.viewResources = &viewRes;
        context.viewResources = &viewTargets;
        renderer::RenderPassOutputs outputs;
        context.renderInputs = scene;
        context.width = context.height = EXTENT;
        context.outputWidth = context.outputHeight = EXTENT;
        context.frustumCullingEnabled = false;
        context.occlusionCullingEnabled = false;
        context.resourceRegistry.BindTarget(renderer::resname::HDR, m_selectionTarget);
        context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, m_depthTarget);
        renderer::WaterRenderPass pass;
        constexpr uint32_t WARMUP_FRAMES = 10;
        constexpr uint32_t MEASURED_FRAMES = 40;
        constexpr uint32_t DRAIN_FRAMES = 6;
        const bool profiling = measurement && measurement->profile;
        const uint32_t frames = profiling ? WARMUP_FRAMES + MEASURED_FRAMES + DRAIN_FRAMES : 1u;
        uint64_t firstMeasuredSerial = 0, lastMeasuredSerial = 0, lastPhysicalSerial = 0;
        const auto collect = [&] {
            if (!profiling) {
                return;
            }
            device.GpuProfCollect();
            const auto& snapshot = device.GpuProfGetSnapshot();
            if (!snapshot.available || !snapshot.complete || snapshot.physicalFrameSerial == lastPhysicalSerial) {
                return;
            }
            lastPhysicalSerial = snapshot.physicalFrameSerial;
            for (const auto& sample : snapshot.passes) {
                if (!sample.available || sample.name != "WaterRasterTopology") {
                    continue;
                }

                // ウォームアップや計測後に記録した GPU パスは集計しない。
                const uint64_t frameSerial = sample.metadata.applicationFrameSerial;
                const bool inMeasurement = firstMeasuredSerial != 0
                    && frameSerial >= firstMeasuredSerial && frameSerial <= lastMeasuredSerial;
                if (!inMeasurement) {
                    continue;
                }
                EXPECT_TRUE(std::isfinite(sample.gpuMs));
                EXPECT_GE(sample.gpuMs, 0.0);
                measurement->gpuMs.push_back(sample.gpuMs);
            }
        };
        for (uint32_t frame = 0; frame < frames; ++frame) {
            resources.Lifetime().AdvanceFrame();
            device.BeginFrame();
            collect();
            device.SetRenderTarget(m_depthTarget, resources);
            device.ClearDepth();
            device.SetRenderTarget(m_selectionTarget, resources);
            device.Clear({0.04f, 0.08f, 0.12f, 0});
            device.ClearDepth();
            outputs.stats.drawCalls = outputs.stats.triangleCount = outputs.stats.vertexCount = 0;
            bool recording = false;
            if (profiling && frame >= WARMUP_FRAMES && frame < WARMUP_FRAMES + MEASURED_FRAMES) {
                renderer::GpuProfilerViewMetadata metadata;
                metadata.applicationFrameSerial = resources.Lifetime().FrameStamp();
                metadata.viewId = 1;
                metadata.sceneGeneration = metadata.planGeneration = 1;
                metadata.resourceEpoch = resources.Lifetime().CurrentEpoch().GetGeneration();
                metadata.outputId = m_selectionTarget.id;
                metadata.outputGeneration = m_selectionTarget.gen;
                metadata.width = metadata.height = EXTENT;
                if (firstMeasuredSerial == 0) {
                    firstMeasuredSerial = metadata.applicationFrameSerial;
                }
                lastMeasuredSerial = metadata.applicationFrameSerial;
                recording = device.GpuProfBeginView(metadata);
                EXPECT_TRUE(recording);
            }
            if (recording) {
                device.GpuProfBeginPass("WaterRasterTopology");
            }
            auto passResources = context.Res();
            pass.Execute(passResources, context, outputs);
            if (recording) {
                device.GpuProfEndPass("WaterRasterTopology");
                device.GpuProfEndView();
            }
            device.SetRenderTarget({}, resources);
            device.EndFrame();
            collect();
        }
        EXPECT_GT(outputs.stats.drawCalls, 0);
        EXPECT_GT(outputs.stats.triangleCount, 0);
        if (measurement) {
            measurement->indexEntries = outputs.stats.vertexCount;
            measurement->triangles = outputs.stats.triangleCount;
            measurement->draws = outputs.stats.drawCalls;
        }
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(m_selectionTarget, resources, pixels, width, height));
        EXPECT_EQ(width, EXTENT);
        EXPECT_EQ(height, EXTENT);
        collect();
        char output[MAX_PATH]{};
        const DWORD outputLength = GetEnvironmentVariableA("FBZZ_WATER_QA_OUTPUT", output, MAX_PATH);
        if (captureName && outputLength > 0 && outputLength < MAX_PATH) {
            const std::filesystem::path directory(output);
            std::error_code error;
            std::filesystem::create_directories(directory, error);
            EXPECT_FALSE(error);
            std::vector<uint8_t> png;
            EXPECT_TRUE(device.CaptureRenderTargetToPng(m_selectionTarget, resources, png, width, height));
            std::FILE* file = nullptr;
            const auto path = directory / (std::string(captureName) + ".png");
            EXPECT_EQ(_wfopen_s(&file, path.c_str(), L"wb"), 0);
            if (file) {
                EXPECT_EQ(std::fwrite(png.data(), 1, png.size(), file), png.size());
                EXPECT_EQ(std::fclose(file), 0);
            }
        }
        sceneColor.Release(resources);
        sceneDepth.Release(resources);
        return pixels;
    }

    std::vector<float> RenderSplineTriangle(const renderer::Camera& camera, const renderer::WaterCB& water,
        bool selection, bool hasBottom, renderer::ResourceHandle<renderer::BufferTag> vertexBuffer,
        renderer::ResourceHandle<renderer::BufferTag> indexBuffer,
        renderer::ResourceHandle<renderer::TextureTag> detailNoise = {})
    {
        return RenderWater(camera, water, selection, hasBottom, false, nullptr, nullptr, {}, 0, {}, nullptr, {},
            nullptr, nullptr, vertexBuffer, indexBuffer, 3, detailNoise);
    }

    bool SaveCaptureImage(const char* filename)
    {
        std::vector<uint8_t> png;
        uint32_t width = 0, height = 0;
        if (!m_bundle.renderer->CaptureRenderTargetToPng(m_colorTarget, *m_resources, png, width, height)) {
            return false;
        }
        if (width != m_captureExtent || height != m_captureExtent) {
            return false;
        }
        const auto directory = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT).parent_path().parent_path()
            / "Scratch/WaterWhitecaps";
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        if (error) {
            return false;
        }
        std::FILE* file = nullptr;
        if (_wfopen_s(&file, (directory / filename).c_str(), L"wb") != 0 || !file) {
            return false;
        }
        const bool written = std::fwrite(png.data(), 1, png.size(), file) == png.size();
        return std::fclose(file) == 0 && written;
    }

    bool SaveVisualImage(const char* filename)
    {
        char requested[16]{};
        const DWORD length = GetEnvironmentVariableA("FBZZ_WATER_VISUAL_STAGE", requested, sizeof(requested));
        if (length >= sizeof(requested)) {
            return false;
        }
        const std::string_view stage = length > 0 ? std::string_view{requested} : "current";
        if (stage != "baseline" && stage != "candidate" && stage != "final" && stage != "current") {
            return false;
        }
        auto& resources = *m_resources;
        auto& device = *m_bundle.renderer;
        if (!m_displayTarget.IsValid()) {
            const auto shaderRoot = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
            m_displayShader = resources.Shaders().Load((shaderRoot / "PostProcess/Color/Composite.hlsl").generic_string());
            m_displayTarget = resources.RenderTargets().Create(m_captureExtent, m_captureExtent,
                renderer::RenderTargetDesc{1, renderer::Format::RGBA8, false});
            m_displayPostCB = resources.Buffers().CreateConstant(sizeof(renderer::PostProcCB));
            m_displayAdvancedCB = resources.Buffers().CreateConstant(sizeof(renderer::AdvancedGraphicsCB));
            m_displayFroxelCB = resources.Buffers().CreateConstant(sizeof(renderer::FroxelFogCB));
        }
        if (!m_displayShader || !m_displayTarget || !m_displayPostCB || !m_displayAdvancedCB || !m_displayFroxelCB)
            return false;
        auto post = renderer::MakeScreenPostProcCB(m_captureExtent, m_captureExtent);
        post.exposure = 1;
        post.saturation = 1;
        post.userBrightness = 1;
        const renderer::AdvancedGraphicsCB advanced{};
        const renderer::FroxelFogCB froxel{};
        resources.Lifetime().AdvanceFrame();
        device.BeginFrame();
        resources.Update(m_displayPostCB, &post, sizeof(post));
        resources.Update(m_displayAdvancedCB, &advanced, sizeof(advanced));
        resources.Update(m_displayFroxelCB, &froxel, sizeof(froxel));
        device.SetRenderTarget(m_displayTarget, resources);
        device.Clear({0, 0, 0, 1});
        renderer::DrawCall display;
        display.shader = m_displayShader;
        display.pipelineState = m_colorState;
        display.vertexCount = 3;
        display.constantBuffers[0] = m_cameraCB;
        display.constantBuffers[3] = m_lightCB;
        display.constantBuffers[5] = m_displayPostCB;
        display.constantBuffers[8] = m_displayAdvancedCB;
        display.constantBuffers[13] = m_displayFroxelCB;
        display.textures[5] = resources.RenderTargets().GetColorTexture(m_colorTarget, 0);
        display.textures[7] = resources.RenderTargets().GetDepthTexture(m_depthTarget);
        display.textures[10] = m_black;
        display.textures[19] = m_black;
        display.textures[20] = m_black;
        display.textures[22] = m_velocityField;
        display.textures[23] = m_velocityField;
        // 表示用の取得だけに Composite の露出1・ACES・sRGB 出力を適用し、HDR ターゲットと数値読み戻しには元の値を使う。
        /// @see Assets/Shaders/PostProcess/Color/Composite.hlsl FinalOutput call and Rendering/ToneMap.hlsli.
        device.Submit(display, resources);
        device.SetRenderTarget({}, resources);
        device.EndFrame();
        std::vector<uint8_t> png;
        uint32_t width = 0, height = 0;
        if (!device.CaptureRenderTargetToPng(m_displayTarget, resources, png, width, height)
            || width != m_captureExtent || height != m_captureExtent) return false;
        const auto directory = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT).parent_path().parent_path()
            / "Scratch/WaterVisual" / stage;
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        if (error) {
            return false;
        }
        std::FILE* file = nullptr;
        if (_wfopen_s(&file, (directory / filename).c_str(), L"wb") != 0 || !file) {
            return false;
        }
        const bool written = std::fwrite(png.data(), 1, png.size(), file) == png.size();
        return std::fclose(file) == 0 && written;
    }

    renderer::ResourceHandle<renderer::TextureTag> RaisedRipple(bool withRing = false)
    {
        uint8_t raised[] = {128, 128, 255, 255};
        if (withRing) {
            raised[0] = 255;
        }
        return m_resources->Textures().Create(raised, 1, 1);
    }

    renderer::ResourceHandle<renderer::TextureTag> TerrainInfoTexture(const std::array<uint8_t, 8>& pixels)
    {
        return m_resources->Textures().Create(pixels.data(), 2, 1);
    }

    std::pair<renderer::ResourceHandle<renderer::BufferTag>, renderer::ResourceHandle<renderer::BufferTag>>
    CreateSplineTriangle(float depth, const math::Vector2& flowVelocity,
        const math::Vector3& heights = {-0.4f, 0.2f, 0.6f})
    {
        const renderer::WaterVertex vertices[] = {
            {{-4.0f, heights.x, -4.0f}, {0.0f, 0.0f}, {depth, flowVelocity.x, flowVelocity.y, 1.0f}},
            {{ 4.0f, heights.y, -4.0f}, {1.0f, 0.0f}, {depth, flowVelocity.x, flowVelocity.y, 1.0f}},
            {{ 0.0f, heights.z,  4.0f}, {0.5f, 1.0f}, {depth, flowVelocity.x, flowVelocity.y, 1.0f}},
        };
        const uint32_t indices[] = {0, 1, 2};
        auto& resources = *m_resources;
        return {
            resources.Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(renderer::WaterVertex)),
            resources.Buffers().CreateIndex(indices, 3u)
        };
    }

    renderer::ResourceHandle<renderer::TextureTag> MakeWaterDetailTexture()
    {
        constexpr uint32_t size = 8;
        std::array<uint8_t, size * size * 4> pixels{};
        for (uint32_t y = 0; y < size; ++y) {
            for (uint32_t x = 0; x < size; ++x) {
                const float phaseX = static_cast<float>(x) * math::TWO_PI / size;
                const float phaseY = static_cast<float>(y) * math::TWO_PI / size;
                const size_t offset = (y * size + x) * 4;
                pixels[offset] = static_cast<uint8_t>(127.5f + 110.0f * std::sin(phaseX));
                pixels[offset + 1] = static_cast<uint8_t>(127.5f + 110.0f * std::sin(phaseY));
                pixels[offset + 2] = static_cast<uint8_t>(127.5f + 100.0f * std::cos(phaseX + phaseY));
                pixels[offset + 3] = 255;
            }
        }
        return m_resources->Textures().Create(pixels.data(), size, size);
    }

    struct VisualWaterGrid {
        renderer::ResourceHandle<renderer::BufferTag> vertices;
        renderer::ResourceHandle<renderer::BufferTag> indices;
        uint32_t indexCount = 0;
    };

    VisualWaterGrid CreateVisualWaterGrid(uint32_t cells)
    {
        if (cells < 2 || cells > 256) {
            return {};
        }
        std::vector<renderer::WaterVertex> vertices;
        std::vector<uint32_t> indices;
        vertices.reserve((cells + 1u) * (cells + 1u));
        indices.reserve(cells * cells * 6u);
        for (uint32_t z = 0; z <= cells; ++z) {
            for (uint32_t x = 0; x <= cells; ++x) {
                const float u = static_cast<float>(x) / cells;
                const float v = static_cast<float>(z) / cells;
                vertices.push_back({{(u - 0.5f) * WATER_X, 0, (v - 0.5f) * WATER_Z}, {u, v}});
            }
        }
        for (uint32_t z = 0; z < cells; ++z) {
            for (uint32_t x = 0; x < cells; ++x) {
                const uint32_t i = z * (cells + 1u) + x;
                indices.insert(indices.end(), {i, i + cells + 1u, i + 1u,
                    i + 1u, i + cells + 1u, i + cells + 2u});
            }
        }
        return {Resources().Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(renderer::WaterVertex),
                    sizeof(renderer::WaterVertex)),
                Resources().Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size())),
                static_cast<uint32_t>(indices.size())};
    }

    std::vector<float> RenderSelectionPass(const renderer::Camera& camera, const renderer::WaterCB& water)
    {
        auto& resources = *m_resources;
        auto& device = *m_bundle.renderer;
        renderer::RenderSettings settings;
        auto& outlineMask = renderer_test::AcquireEmptyOwner<renderer::OutlineMaskResources>(resources);
        // 共通の背面カリング状態を渡し、Water が自身の両面 PSO を選ぶ統合契約を検証する。
        outlineMask.selectionMaskPso = resources.Pipelines().Create({renderer::RasterizerMode::SOLID,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON});
        EXPECT_TRUE(outlineMask.selectionMaskPso.IsValid());
        auto scene = std::make_shared<renderer::RenderInputs>();
        renderer::RenderWaterInput input;
        input.selected = true;
        input.constants = water;
        input.aabbMin = {-WATER_X * 0.5f, 0, -WATER_Z * 0.5f};
        input.aabbMax = { WATER_X * 0.5f, 0,  WATER_Z * 0.5f};
        input.ripple = m_neutral;
        input.velocityField = m_velocityField;
        renderer::RenderWaterPatch patch;
        patch.vertexBuffer = m_vertexBuffer;
        patch.indexBuffer = m_indexBuffer;
        patch.indexCount = m_indexCount;
        patch.aabbMin = input.aabbMin;
        patch.aabbMax = input.aabbMax;
        input.patches.push_back(patch);
        scene->EditView().water.push_back(std::move(input));
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings,
            m_selectionTarget, ~0u}};
        renderer::RenderPassOutputs outputs;
        context.renderInputs = scene;
        context.width = context.height = EXTENT;
        context.outputWidth = context.outputHeight = EXTENT;
        context.selectionOutlineEnabled = true;
        context.frustumCullingEnabled = false;
        context.occlusionCullingEnabled = false;
        resources.Lifetime().AdvanceFrame();
        device.BeginFrame();
        device.SetRenderTarget(m_selectionTarget, resources);
        device.Clear({0, 0, 0, 0});
        device.ClearDepth();
        renderer::WaterSelectionMaskSystem(renderer::GeometryDrawParts{renderer::PartReader{context}}, context, context.settings.ssr, outputs);
        device.SetRenderTarget({}, resources);
        device.EndFrame();
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(m_selectionTarget, resources, pixels, width, height));
        EXPECT_EQ(width, EXTENT);
        EXPECT_EQ(height, EXTENT);
        return pixels;
    }

    [[nodiscard]] renderer::ResourceManager& Resources()
    {
        return *m_resources;
    }

    std::vector<float> RenderHorizonSelection(const renderer::Camera& camera, bool horizon, bool morph,
        bool exclusions = false, std::vector<float>* mediumPixels = nullptr, math::Vector4* mediumBounds = nullptr)
    {
        auto& resources = *m_resources;
        auto& device = *m_bundle.renderer;
        renderer::RenderSettings settings;
        auto& outlineMask = renderer_test::AcquireEmptyOwner<renderer::OutlineMaskResources>(resources);
        outlineMask.selectionMaskPso = m_depthState;
        auto scene = std::make_shared<renderer::RenderInputs>();
        renderer::RenderWaterInput input;
        input.selected = true;
        input.constants = MakeWater();
        input.aabbMin = {-WATER_X * 0.5f, 0, -WATER_Z * 0.5f};
        input.aabbMax = { WATER_X * 0.5f, 0,  WATER_Z * 0.5f};
        input.adaptivePatchLod = true;
        input.patchMorphEnabled = morph;
        input.farOceanEnabled = horizon;
        input.patchLod.cellsPerPatch = m_sharedCells;
        input.patchLod.maxDepth = 7;
        input.patchLod.maxPatches = 256;
        input.patchLod.nearCellSize = 0.5f;
        input.patchLod.nearDistance = 40;
        input.patchLod.targetCellPixels = 10;
        input.patchVertexBuffer = m_sharedVertexBuffer;
        input.patchIndexBuffers = m_sharedIndexBuffers;
        input.patchIndexCounts = m_sharedIndexCounts;
        input.ripple = m_neutral;
        input.velocityField = m_velocityField;
        input.foam = m_black;
        input.detailNoise = m_neutral;
        if (exclusions) {
            input.medium.stableOwnerKey = 1;
            input.medium.worldBoundsXZ = {-WATER_X * 0.5f, -WATER_Z * 0.5f, WATER_X * 0.5f, WATER_Z * 0.5f};
            input.medium.worldToLocalRows = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}};
            input.medium.localHalfExtent = {WATER_X * 0.5f, WATER_Z * 0.5f};
            input.medium.analyticRectangle = true;
            input.medium.depthLimit = 12;
            input.medium.bottomY = -12;
            renderer::WaterMediumExclusionInput exclusion;
            exclusion.worldToLocalRows = input.medium.worldToLocalRows;
            exclusion.halfExtent = {1, 1, 1};
            input.medium.exclusions.push_back(exclusion);
        }
        scene->EditView().water.push_back(std::move(input));
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings,
            m_selectionTarget, ~0u}};
        renderer::RenderPassOutputs outputs;
        context.renderInputs = scene;
        context.width = context.height = EXTENT;
        context.selectionOutlineEnabled = true;
        context.frustumCullingEnabled = true;
        renderer::RenderViewResources viewTargets;
        context.viewResources = &viewTargets;
        resources.Lifetime().AdvanceFrame();
        device.BeginFrame();
        if (exclusions && renderer::PrepareWaterMediumResources(renderer::ViewCore{context}, context, context, viewTargets)) {
            context.resourceRegistry.BindTarget(renderer::resname::WATER_MEDIUM_ATLAS, viewTargets.waterMediumAtlasRT);
            renderer::WaterMediumAtlasPass atlasPass;
            auto passResources = context.Res();
            atlasPass.Execute(passResources, context, outputs);
        }
        device.SetRenderTarget(m_selectionTarget, resources);
        device.Clear({0, 0, 0, 0});
        device.ClearDepth();
        renderer::WaterSelectionMaskSystem(renderer::GeometryDrawParts{renderer::PartReader{context}}, context, context.settings.ssr, outputs);
        device.SetRenderTarget({}, resources);
        device.EndFrame();
        std::vector<float> pixels;
        uint32_t width = 0, height = 0;
        EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(m_selectionTarget, resources, pixels, width, height));
        EXPECT_EQ(width, EXTENT);
        EXPECT_EQ(height, EXTENT);
        if (mediumPixels && viewTargets.waterMediumAtlasRT.IsValid()) {
            EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(viewTargets.waterMediumAtlasRT, resources,
                *mediumPixels, width, height));
            EXPECT_EQ(width, 1024u);
            EXPECT_EQ(height, 1024u);
            if (mediumBounds && !viewTargets.waterMedium.bodies.empty())
                *mediumBounds = viewTargets.waterMedium.bodies.front().worldBoundsXZ;
        }
        viewTargets.waterMediumAtlasRT.Release(resources);
        viewTargets.waterInterfaceRT.Release(resources);
        viewTargets.waterMediumTablePool.ReleaseAll(resources);
        return pixels;
    }

    struct MediumAtlasCapture {
        std::vector<float> pixels;
        std::vector<float> interfacePixels;
        std::vector<float> selectionPixels;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t tileResolution = 0;
        uint32_t bodyCount = 0;
        bool emptyViewReleasedBindings = false;
    };

    MediumAtlasCapture CaptureProductionMediumAtlas(renderer::WaterCB water, bool spline,
        float depth, bool surfaceExclusion = false, bool captureInterfaceAndSelection = false,
        renderer::ResourceHandle<renderer::TextureTag> terrainInfo = {})
    {
        auto& resources = *m_resources;
        auto& device = *m_bundle.renderer;
        renderer::Camera camera;
        camera.m_position = {0, 8, 0};
        if (captureInterfaceAndSelection)
            camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
        else
            camera.LookAt({0, 0, 0});
        camera.m_projection = renderer::ProjectionMode::Orthographic;
        camera.m_orthoHeight = 16;
        camera.m_aspect = 1;
        camera.m_near = 0.1f;
        camera.m_far = 100;
        renderer::RenderSettings settings;
        auto& outlineMask = renderer_test::AcquireEmptyOwner<renderer::OutlineMaskResources>(resources);
        renderer::RenderViewResources viewTargets;
        auto scene = std::make_shared<renderer::RenderInputs>();
        renderer::RenderWaterInput input;
        input.selected = captureInterfaceAndSelection;
        input.constants = water;
        input.aabbMin = {-WATER_X * 0.5f, spline ? -0.4f : 0, -WATER_Z * 0.5f};
        input.aabbMax = { WATER_X * 0.5f, spline ? 0.6f : 0,  WATER_Z * 0.5f};
        input.margin = {0.5f, 2.0f};
        input.foam = terrainInfo.IsValid() ? terrainInfo : m_black;
        input.detailNoise = m_neutral;
        input.ripple = m_neutral;
        input.velocityField = m_velocityField;
        input.medium.stableOwnerKey = 1;
        input.medium.worldBoundsXZ = captureInterfaceAndSelection
            ? math::Vector4{-5, -5, 5, 5} : math::Vector4{-4.5f, -4.5f, 4.5f, 4.5f};
        input.medium.worldToLocalRows = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}};
        input.medium.localHalfExtent = {WATER_X * 0.5f, WATER_Z * 0.5f};
        input.medium.opticalEnabled = true;
        input.medium.analyticRectangle = !spline;
        input.medium.depthLimit = 12;
        input.medium.bottomY = -12;
        input.medium.absorptionPhaseG = {0.2f, 0.1f, 0.05f, 0};
        input.medium.scatteringLight = {0.01f, 0.02f, 0.03f, 1};
        if (surfaceExclusion) {
            renderer::WaterMediumExclusionInput exclusion;
            exclusion.worldToLocalRows = input.medium.worldToLocalRows;
            exclusion.halfExtent = {1, 1, 1};
            input.medium.exclusions.push_back(exclusion);
        }
        renderer::RenderWaterPatch patch;
        if (spline) {
            const auto geometry = CreateSplineTriangle(depth, {});
            patch.vertexBuffer = geometry.first;
            patch.indexBuffer = geometry.second;
            patch.indexCount = 3;
            input.aabbMin.z = -4;
            input.aabbMax.z = 4;
        } else {
            patch.vertexBuffer = m_vertexBuffer;
            patch.indexBuffer = m_indexBuffer;
            patch.indexCount = m_indexCount;
        }
        patch.aabbMin = input.aabbMin;
        patch.aabbMax = input.aabbMax;
        input.patches.push_back(std::move(patch));
        scene->EditView().water.push_back(std::move(input));
        renderer::RenderViewInputs context{{}, {device, resources, camera, settings,
            m_colorTarget, ~0u}};
        context.viewResources = &viewTargets;
        renderer::RenderPassOutputs outputs;
        context.renderInputs = scene;
        context.width = context.height = EXTENT;
        context.outputWidth = context.outputHeight = EXTENT;
        context.frustumCullingEnabled = false;
        context.occlusionCullingEnabled = false;
        resources.Lifetime().AdvanceFrame();
        device.BeginFrame();
        const bool prepared = renderer::PrepareWaterMediumResources(renderer::ViewCore{context}, context, context, viewTargets);
        EXPECT_TRUE(prepared);
        MediumAtlasCapture capture;
        if (prepared) {
            context.resourceRegistry.BindTarget(renderer::resname::WATER_MEDIUM_ATLAS, viewTargets.waterMediumAtlasRT);
            context.resourceRegistry.BindTarget(renderer::resname::WATER_INTERFACE, viewTargets.waterInterfaceRT);
            context.resourceRegistry.BindTarget(renderer::resname::HDR, m_depthTarget);
            capture.tileResolution = viewTargets.waterMedium.tileResolution;
            capture.bodyCount = viewTargets.waterMedium.bodyCount;
            renderer::WaterMediumAtlasPass pass;
            auto passResources = context.Res();
            pass.Execute(passResources, context, outputs);
            if (captureInterfaceAndSelection) {
                device.SetRenderTarget(m_depthTarget, resources);
                device.ClearDepth();
                renderer::WaterInterfacePass interfacePass;
                interfacePass.Execute(passResources, context, outputs);
                outlineMask.selectionMaskPso = resources.Pipelines().Create({renderer::RasterizerMode::SOLID,
                    renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON});
                EXPECT_TRUE(outlineMask.selectionMaskPso.IsValid());
                device.SetRenderTarget(m_selectionTarget, resources);
                device.Clear({0, 0, 0, 0});
                device.ClearDepth();
                context.selectionOutlineEnabled = true;
                renderer::WaterSelectionMaskSystem(renderer::GeometryDrawParts{renderer::PartReader{context}}, context, context.settings.ssr, outputs);
            }
        }
        device.SetRenderTarget({}, resources);
        device.EndFrame();
        if (prepared) {
            if (captureInterfaceAndSelection) {
                uint32_t interfaceWidth = 0, interfaceHeight = 0;
                uint32_t selectionWidth = 0, selectionHeight = 0;
                EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(viewTargets.waterInterfaceRT,
                    resources, capture.interfacePixels, interfaceWidth, interfaceHeight));
                EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(m_selectionTarget,
                    resources, capture.selectionPixels, selectionWidth, selectionHeight));
                EXPECT_EQ(interfaceWidth, EXTENT);
                EXPECT_EQ(interfaceHeight, EXTENT);
                EXPECT_EQ(selectionWidth, EXTENT);
                EXPECT_EQ(selectionHeight, EXTENT);
            }
            EXPECT_TRUE(device.CaptureRenderTargetToLinearRGBA(viewTargets.waterMediumAtlasRT,
                resources, capture.pixels, capture.width, capture.height));
            context.renderInputs = std::make_shared<renderer::RenderInputs>();
            EXPECT_FALSE(renderer::PrepareWaterMediumResources(renderer::ViewCore{context}, context, context, viewTargets));
            capture.emptyViewReleasedBindings = !context.waterMediumPlanned
                && !context.waterInterfacePlanned && !viewTargets.waterMedium.table.IsValid()
                && viewTargets.waterMedium.bodies.empty() && viewTargets.waterMedium.bodyCount == 0;
        }
        viewTargets.waterMediumAtlasRT.Release(resources);
        viewTargets.waterInterfaceRT.Release(resources);
        viewTargets.waterMediumTablePool.ReleaseAll(resources);
        return capture;
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::TextureTag> BlackTexture() const
    {
        return m_black;
    }

private:
    void OnLog(const core::LogEntry& entry) override
    {
        const auto message = testkit::ParseValidationMessage(entry.message);
        if (!message) {
            return;
        }
        // テストは Clear で入力の値を塗る。資源を作るときに伝える色 (全成分 0) と違うと消去が遅くなる、という警告だけを見逃す。
        if (message->IsClearColorMismatch()) {
            return;
        }
        // Composite.hlsl の radiance (SV_Target1) は、標本化した光源の TAA だけが読む。エンジンも使わないときは描画先を付けない。
        if (message->IsUnboundOutput(1)) {
            return;
        }
        ADD_FAILURE() << entry.message;
    }

    HWND m_window = nullptr;
    HRESULT m_comResult = E_FAIL;
protected:
    renderer::RendererBundle m_bundle;
    std::unique_ptr<renderer::ResourceManager> m_resources;
    renderer::ResourceHandle<renderer::ShaderTag> m_waterShader, m_selectionShader, m_depthShader;
    renderer::ResourceHandle<renderer::ShaderTag> m_waterMeshShader;
    renderer::ResourceHandle<renderer::ShaderTag> m_displayShader;
    renderer::ResourceHandle<renderer::RenderTargetTag> m_colorTarget, m_selectionTarget, m_depthTarget, m_environment;
    renderer::ResourceHandle<renderer::RenderTargetTag> m_displayTarget;
    renderer::ResourceHandle<renderer::PipelineStateTag> m_colorState, m_depthState;
    renderer::ResourceHandle<renderer::TextureTag> m_black, m_white, m_neutral, m_velocityField;
    renderer::ResourceHandle<renderer::BufferTag> m_vertexBuffer, m_normalizedVertexBuffer, m_indexBuffer, m_bottomBuffer;
    renderer::ResourceHandle<renderer::BufferTag> m_sharedVertexBuffer;
    std::array<renderer::ResourceHandle<renderer::BufferTag>, 16> m_sharedIndexBuffers{};
    std::array<uint32_t, 16> m_sharedIndexCounts{};
    renderer::WaterStripIndices m_regularStrip{};
    std::array<renderer::WaterStripIndices, 16> m_sharedStrips{};
    uint32_t m_sharedCells = 0;
    renderer::ResourceHandle<renderer::ConstantBufferTag> m_cameraCB, m_waterCB, m_effectCB,
        m_lightCB, m_shadowCB, m_advancedCB, m_objectCB;
    renderer::ResourceHandle<renderer::ConstantBufferTag> m_waterMeshMetadataCB;
    renderer::ResourceHandle<renderer::ConstantBufferTag> m_displayPostCB, m_displayAdvancedCB, m_displayFroxelCB;
    uint32_t m_indexCount = 0;
    uint32_t m_captureExtent = EXTENT;
};

/// @note These production tests need real Engine metadata even when run without another asset fixture.
/// @note Restore the standard Engine callbacks, not an empty service: AssetManager installs them at DLL load.
class ProductionWaterShaderTest : public WaterShaderTest {
protected:
    static renderer::AssetPathService MakeEngineAssetPathService()
    {
        renderer::AssetPathService service{};
        service.resolveAssetPath = [](const std::string& path) {
            return asset::AssetManager::ResolveAssetPath(path);
        };
        service.resolveTextureSource = [](std::string_view path, std::string& out) {
            return asset::TexDescSerializer::ResolveSourcePath(path, out);
        };
        service.normalizeTextureKey = [](std::string_view reference, std::string& out) {
            std::string spriteName;
            (void)asset::ParseSpriteReference(reference, out, spriteName);
        };
        service.resolveShaderCapabilities = asset::ResolveShaderCapabilities;
        return service;
    }

    void SetUp() override
    {
        auto service = MakeEngineAssetPathService();
        service.resolveShaderCapabilities = [](std::string_view reference) {
            return asset::ResolveShaderCapabilities(
                ResolveWaterShaderFile(std::filesystem::path(reference)).generic_string());
        };
        renderer::SetAssetPathService(service);
        WaterShaderTest::SetUp();
        // RenderProductionWater はフィクスチャの定数と PSO を持ち主へ貸す。呼ぶたびに空にすると貸した物まで返されるので、ここで 1 回だけ空にする。
        if (m_resources) {
            (void)renderer_test::AcquireEmptyOwner<renderer::CommonRenderResources>(*m_resources);
            (void)renderer_test::AcquireEmptyOwner<renderer::ShadowResources>(*m_resources);
        }
    }

    void TearDown() override
    {
        WaterShaderTest::TearDown();
        renderer::SetAssetPathService(MakeEngineAssetPathService());
    }
};

/// @brief Production raster strip matches regular and adaptive water.
TEST_F(ProductionWaterShaderTest, ProductionRasterStripMatchesRegularAndAdaptiveWater)
{
    ASSERT_TRUE(PrepareRasterStrips(16));
    renderer::Camera camera;
    camera.m_position = {0, 7, -2};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 9;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    const auto water = MakeWater();
    for (const bool adaptive : {false, true}) {
        SCOPED_TRACE(adaptive ? "adaptive" : "regular");
        WaterRasterMeasurement list;
        list.adaptive = adaptive;
        WaterRasterMeasurement strip;
        strip.adaptive = adaptive;
        strip.mode = renderer::RasterGeometryMode::TRIANGLE_STRIP;
        const auto baseline = RenderProductionWater(camera, water, {}, {}, false, nullptr, &list);
        const auto result = RenderProductionWater(camera, water, {}, {}, false, nullptr, &strip);
        ASSERT_EQ(baseline.size(), EXTENT * EXTENT * 4u);
        ASSERT_EQ(result.size(), baseline.size());
        EXPECT_EQ(list.triangles, strip.triangles);
        EXPECT_EQ(list.draws, strip.draws);
        EXPECT_LT(strip.indexEntries, list.indexEntries);
        size_t coveredPixels = 0;
        float maxDifference = 0.0f;
        for (size_t i = 0; i < baseline.size(); ++i) {
            ASSERT_TRUE(std::isfinite(baseline[i]));
            ASSERT_TRUE(std::isfinite(result[i]));
            maxDifference = (std::max)(maxDifference, std::abs(result[i] - baseline[i]));
            if (i % 4 == 3 && baseline[i] > 0.01f) {
                ++coveredPixels;
            }
        }
        EXPECT_GT(coveredPixels, 500u);
        EXPECT_LE(maxDifference, 0.002f);
    }
}

/// @brief Checks benchmark water raster list and strip.
TEST_F(ProductionWaterShaderTest, DISABLED_BenchmarkWaterRasterListAndStrip)
{
    ASSERT_TRUE(PrepareRasterStrips(16));
    renderer::Camera camera;
    camera.m_position = {0, 7, -2};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 9;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    const auto water = MakeWater();
    for (const bool adaptive : {false, true}) {
        for (const bool strip : {adaptive, !adaptive}) {
            WaterRasterMeasurement measurement;
            measurement.adaptive = adaptive;
            measurement.profile = true;
            if (strip) {
                measurement.mode = renderer::RasterGeometryMode::TRIANGLE_STRIP;
            }
            const auto pixels = RenderProductionWater(camera, water, {}, {}, false, nullptr, &measurement);
            ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
            ASSERT_GE(measurement.gpuMs.size(), 20u);
            std::sort(measurement.gpuMs.begin(), measurement.gpuMs.end());
            const auto half = measurement.gpuMs.size() / 2;
            const double median = (measurement.gpuMs[(measurement.gpuMs.size() - 1) / 2] + measurement.gpuMs[half]) / 2.0;
            std::printf("WATER_RASTER_BENCH grid=%s mode=%s extent=%u draws=%d triangles=%d index_entries=%d gpu_median_ms=%.6f gpu_samples=%zu\n",
                adaptive ? "adaptive" : "regular", strip ? "strip" : "list", EXTENT,
                measurement.draws, measurement.triangles, measurement.indexEntries, median, measurement.gpuMs.size());
        }
    }
}

/// @brief Production horizon medium atlas follows the camera above and below water.
TEST_F(WaterShaderTest, ProductionHorizonMediumAtlasFollowsTheCameraAboveAndBelowWater)
{
    ASSERT_TRUE(PrepareSharedGrid(8));
    for (const auto& position : {math::Vector3{0, -2, 0}, math::Vector3{360, -2, 360},
            math::Vector3{-360, -2, -360}, math::Vector3{360, 32, 360}}) {
        renderer::Camera camera;
        camera.m_position = position;
        camera.m_near = 0.1f;
        camera.m_far = 4000;
        camera.m_aspect = 1;
        camera.LookAt(position + math::Vector3{0, 0, 1});
        std::vector<float> atlas;
        math::Vector4 bounds{};
        RenderHorizonSelection(camera, true, true, true, &atlas, &bounds);
        ASSERT_EQ(atlas.size(), 1024u * 1024u * 4u);
        ASSERT_LT(bounds.x, position.x);
        ASSERT_GT(bounds.z, position.x);
        ASSERT_LT(bounds.y, position.z);
        ASSERT_GT(bounds.w, position.z);
        const auto x = static_cast<uint32_t>((position.x - bounds.x) / (bounds.z - bounds.x) * 512.0f);
        const auto z = static_cast<uint32_t>((position.z - bounds.y) / (bounds.w - bounds.y) * 512.0f);
        const size_t pixel = (static_cast<size_t>(z) * 1024u + x) * 4u;
        EXPECT_NEAR(atlas[pixel + 1u], 12.0f, 0.001f);
        EXPECT_NEAR(atlas[pixel + 3u], 1.0f, 0.001f);
    }
}

/// @brief Production horizon with exclusions survives leaving the finite medium.
TEST_F(WaterShaderTest, ProductionHorizonWithExclusionsSurvivesLeavingTheFiniteMedium)
{
    ASSERT_TRUE(PrepareSharedGrid(8));
    renderer::Camera camera;
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 16;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 100;
    for (const auto position : {math::Vector3{360, 32, 0}, math::Vector3{360, 32, 360},
                               math::Vector3{-360, 32, -360}}) {
        SCOPED_TRACE(position.x);
        SCOPED_TRACE(position.z);
        camera.m_position = position;
        const auto finite = RenderHorizonSelection(camera, false, true, true);
        const auto extended = RenderHorizonSelection(camera, true, true, true);
        const auto restored = RenderHorizonSelection(camera, false, true, true);
        ASSERT_EQ(extended.size(), EXTENT * EXTENT * 4u);
        ASSERT_EQ(finite.size(), extended.size());
        ASSERT_EQ(restored.size(), extended.size());
        for (size_t pixel = 0; pixel < EXTENT * EXTENT; ++pixel) {
            EXPECT_GT(extended[pixel * 4], 0.99f);
            EXPECT_FLOAT_EQ(finite[pixel * 4], 0.0f);
            EXPECT_FLOAT_EQ(restored[pixel * 4], 0.0f);
        }
    }
}

/// @brief Production horizon tracks camera and settings with morph and culling.
TEST_F(WaterShaderTest, ProductionHorizonTracksCameraAndSettingsWithMorphAndCulling)
{
    ASSERT_TRUE(PrepareSharedGrid(8));
    renderer::Camera camera;
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 16;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 100;
    for (bool morph : {false, true}) {
        for (const math::Vector3 position : {math::Vector3{0, 8, 0}, {64, 8, 0}, {64, 8, 64}, {-64, 8, -64}}) {
            SCOPED_TRACE(morph);
            SCOPED_TRACE(position.x);
            SCOPED_TRACE(position.z);
            camera.m_position = position;
            const auto finite = RenderHorizonSelection(camera, false, morph);
            const auto extended = RenderHorizonSelection(camera, true, morph);
            const auto restored = RenderHorizonSelection(camera, false, morph);
            ASSERT_EQ(extended.size(), EXTENT * EXTENT * 4u);
            ASSERT_EQ(finite.size(), extended.size());
            ASSERT_EQ(restored.size(), extended.size());
            size_t covered = 0;
            for (size_t pixel = 0; pixel < EXTENT * EXTENT; ++pixel) {
                covered += extended[pixel * 4u] > 0.5f;
                EXPECT_FLOAT_EQ(finite[pixel * 4u], restored[pixel * 4u]);
            }
            EXPECT_EQ(covered, EXTENT * EXTENT);
        }
    }
}

/// @brief Orthographic water uses the distance between surface and bottom.
TEST_F(WaterShaderTest, OrthographicWaterUsesTheDistanceBetweenSurfaceAndBottom)
{
    renderer::Camera camera;
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 4;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    // RGBA8 の中立 B=128 は +1/510m を返すため、基準面で相殺して水面を Y=0 に置く。
    water.worldMatrix.m[1][3] = -1.0f / 510.0f;
    const float expected = std::exp(-2.0f / water.deepColorDepth.w);
    for (float height : {6.0f, 10.0f}) {
        SCOPED_TRACE(height);
        camera.m_position = {0, height, 0};
        water.wvpMatrix = camera.GetGpuViewProjection() * water.worldMatrix;
        const auto pixels = RenderWater(camera, water, false, true);
        ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
        // カメラ高度を変えても、水面 Y=0 と底 Y=-2 の間だけが吸収距離になる。
        for (uint32_t y = 48; y < 80; ++y) {
            for (uint32_t x = 48; x < 80; ++x) {
                const size_t offset = (y * EXTENT + x) * 4;
                for (size_t channel = 0; channel < 3; ++channel) {
                    EXPECT_TRUE(std::isfinite(pixels[offset + channel]));
                    EXPECT_NEAR(pixels[offset + channel], expected, 0.002f);
                }
            }
        }
    }
}

/// @brief Selection mask shares focused grid waves and edge discard.
TEST_F(WaterShaderTest, SelectionMaskSharesFocusedGridWavesAndEdgeDiscard)
{
    renderer::Camera camera;
    camera.m_position = {0, 3, -6};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.gridParams = {1, 0.15f, static_cast<float>(CELLS_X), static_cast<float>(CELLS_Z)};
    water.waveShapeParams = {0.35f, 0, 0.5f, -0.5f};
    water.refractionFlowParams = {0, 0, 0.08f, 0.08f};
    water.waveDir[0] = {0.8f, 0.6f, 0.2f, 1};
    const float waveNumber = math::TWO_PI / 4.0f;
    water.waveParams[0] = {0.8f, 4.0f, std::sqrt(9.8f * waveNumber), waveNumber};
    water.reflectParams = {0, 0.4f, 0, 1};
    water.wvpMatrix = camera.GetGpuViewProjection();
    std::vector<uint8_t> previous;
    for (float time : {0.0f, 0.7f}) {
        SCOPED_TRACE(time);
        water.timeParams.w = time;
        const auto color = RenderWater(camera, water, false, false);
        const auto selection = RenderWater(camera, water, true, false);
        ASSERT_EQ(color.size(), EXTENT * EXTENT * 4u);
        ASSERT_EQ(selection.size(), color.size());
        std::vector<uint8_t> coverage(EXTENT * EXTENT);
        size_t mismatches = 0, visible = 0, changed = 0;
        for (size_t pixel = 0; pixel < coverage.size(); ++pixel) {
            ASSERT_TRUE(std::isfinite(color[pixel * 4]));
            ASSERT_TRUE(std::isfinite(selection[pixel * 4]));
            coverage[pixel] = color[pixel * 4] > 0.5f ? 1 : 0;
            const bool selected = selection[pixel * 4] > 0.5f;
            mismatches += selected != (coverage[pixel] != 0);
            visible += selected;
            if (!previous.empty()) {
                changed += coverage[pixel] != previous[pixel];
            }
        }
        EXPECT_EQ(mismatches, 0u);
        EXPECT_GT(visible, 1000u);
        EXPECT_LT(visible, coverage.size() - 1000u);
        // 静止した矩形同士の一致を合格にせず、波の時間変化でシルエットが動いたことも要求する。
        if (!previous.empty()) {
            EXPECT_GT(changed, 64u);
        }
        previous = std::move(coverage);
    }
}

/// @brief Project appearance uses its own reflected buffer and matches indexed and instanced geometry.
TEST_F(WaterShaderTest, ProjectAppearanceUsesItsOwnReflectedBufferAndMatchesIndexedAndInstancedGeometry)
{
    auto& resources = Resources();
    const auto shader = resources.Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
        / "Water/Examples/WaterToonExample.hlsl").generic_string());
    ASSERT_TRUE(shader.IsValid());
    const auto* loaded = resources.Get(shader);
    ASSERT_NE(loaded, nullptr);
    const renderer::ShaderDescriptor descriptor = loaded->GetDescriptor();
    ASSERT_GT(descriptor.cbufferSize, sizeof(renderer::WaterEffectParams));
    ASSERT_NE(descriptor.FindVar("depthBands"), nullptr);
    ASSERT_FALSE(descriptor.textures.empty());
    renderer::Material material;
    material.shader = shader;
    material.paramData.assign(descriptor.cbufferSize, uint8_t{0});
    const auto write = [&](const char* name, std::initializer_list<float> values) {
        const auto* variable = descriptor.FindVar(name);
        EXPECT_NE(variable, nullptr);
        if (!variable || variable->ValueCount() != values.size()) {
            return;
        }
        uint32_t index = 0;
        for (const float value : values) {
            const uint64_t offset = variable->ValueOffset(index++);
            if (offset + sizeof(value) <= material.paramData.size())
                std::memcpy(material.paramData.data() + offset, &value, sizeof(value));
        }
    };
    write("shallowTint", {0.1f, 0.25f, 0.8f});
    write("deepTint", {0.1f, 0.25f, 0.8f});
    write("depthRange", {6});
    write("depthBands", {4});
    write("textureScale", {0.2f});
    write("highlightThreshold", {0.95f});
    material.Upload(resources, descriptor);
    ASSERT_TRUE(material.paramsBuffer.IsValid());
    ASSERT_TRUE(PrepareSharedGrid(4));
    renderer::SurfacePatchSurface surface;
    surface.localMin = {-4, -3};
    surface.localMax = {4, 3};
    surface.minHeight = -0.5f;
    surface.maxHeight = 0.5f;
    renderer::SurfacePatchLodSettings settings;
    settings.cellsPerPatch = 4;
    settings.maxDepth = 3;
    settings.nearCellSize = 0.125f;
    renderer::SurfacePatchView view;
    view.cameraPosition = {0, 1, -1};
    view.orthographic = true;
    view.projectionScalePixels = 0.001f;
    renderer::SurfacePatchSelection patches;
    ASSERT_TRUE(renderer::SelectSurfacePatches(surface, settings, view, patches));
    ASSERT_GT(patches.patches.size(), 1u);
    renderer::Camera camera;
    camera.m_position = {0, 7, -2};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 9;
    camera.m_aspect = 1;
    camera.m_far = 30;
    auto water = MakeWater();
    water.wvpMatrix = camera.GetGpuViewProjection();
    water.waveDir[0] = {0.8f, 0.6f, 0.2f, 1};
    const float waveNumber = math::TWO_PI / 1.1f;
    water.waveParams[0] = {0.2f, 1.1f, std::sqrt(9.8f * waveNumber), waveNumber};
    const auto render = [&](bool instanced) {
        return RenderWater(camera, water, false, false, false, &patches,
            nullptr, {}, 0, {}, nullptr, {}, &settings, &view, {}, {}, 0, {}, nullptr,
            instanced, shader, false, false, material.paramsBuffer);
    };
    const auto indexed = render(false);
    const auto instanced = render(true);
    ASSERT_EQ(indexed.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(indexed.size(), instanced.size());
    double difference = 0, blueEnergy = 0;
    for (size_t index = 0; index < indexed.size(); ++index) {
        ASSERT_TRUE(std::isfinite(instanced[index]));
        difference += std::abs(indexed[index] - instanced[index]);
        if (index % 4u == 2u) {
            blueEnergy += instanced[index];
        }
    }
    EXPECT_LT(difference, 0.1);
    EXPECT_GT(blueEnergy, 100.0);
    write("shallowTint", {0.8f, 0.05f, 0.02f});
    write("deepTint", {0.8f, 0.05f, 0.02f});
    material.Upload(resources, descriptor);
    const auto red = render(true);
    ASSERT_EQ(red.size(), indexed.size());
    double tintDifference = 0;
    for (size_t index = 0; index < red.size(); ++index) tintDifference += std::abs(red[index] - indexed[index]);
    EXPECT_GT(tintDifference, 100.0);
}

/// @brief Production rejects unknown water deformation and isolates its material bindings.
TEST_F(ProductionWaterShaderTest, ProductionRejectsUnknownWaterDeformationAndIsolatesItsMaterialBindings)
{
    auto& resources = Resources();
    ASSERT_TRUE(resources.Shaders().GetCapabilities(m_waterShader).SupportsWaterGeometry());
    renderer::Camera camera;
    camera.m_position = {0, 7, -2};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 9;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.wvpMatrix = camera.GetGpuViewProjection();
    water.shallowColorDepth = {0.1f, 0.3f, 0.5f, 1};
    water.deepColorDepth = {0.02f, 0.08f, 0.15f, 10};
    const auto baseline = RenderProductionWater(camera, water, {}, {}, false, "SharedWaterBaseline");
    ASSERT_EQ(baseline.size(), EXTENT * EXTENT * 4u);
    size_t visible = 0;
    for (size_t pixel = 0; pixel < baseline.size() / 4; ++pixel) {
        for (size_t channel = 0; channel < 4; ++channel) ASSERT_TRUE(std::isfinite(baseline[pixel * 4 + channel]));
        visible += baseline[pixel * 4 + 3] > 0.01f;
    }
    EXPECT_GT(visible, 500u);
    EXPECT_LT(visible, EXTENT * EXTENT - 500u);
    testkit::TempDir temporary("water_unsupported_deformation");
    ASSERT_TRUE(temporary.IsValid());
    const auto directory = temporary.File("Assets/Shaders");
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    ASSERT_FALSE(error);
    std::array<float, 32> poison{};
    poison.fill(37.0f);
    poison[0] = 0.95f;
    poison[1] = 0.02f;
    poison[2] = 0.8f;
    poison[3] = 1;
    poison[4] = 0.6f;
    poison[5] = poison[6] = poison[7] = 0;
    const auto poisonBuffer = resources.Buffers().CreateConstant(sizeof(poison));
    ASSERT_TRUE(poisonBuffer.IsValid());
    resources.Update(poisonBuffer, poison.data(), sizeof(poison));
    const char* shaderSource = R"HLSL(
cbuffer MaterialConstants : register(b2) { float4 rogueTint; float4 rogueOffset; };
struct Input { float3 position : POSITION; float2 uv : TEXCOORD0; };
struct Pixel { float4 position : SV_Position; };
Pixel VSMain(Input v) { Pixel p; p.position = float4(v.position.x / 4.0 + rogueOffset.x, v.position.z / 3.0, 0.5, 1); return p; }
float4 PSMain(Pixel p) : SV_Target0 { return rogueTint; }
)HLSL";
    struct Declaration {
        const char* name;
        const char* vertex;
        const char* surface;
    };
    const Declaration declarations[] = {
        {"Undeclared", nullptr, nullptr},
        {"WrongVertex", "standard_surface_v1", "water_v1"},
        {"WrongSurface", "water_surface_v1", "unlit_v1"},
    };
    for (size_t index = 0; index < std::size(declarations); ++index) {
        const auto& declaration = declarations[index];
        SCOPED_TRACE(declaration.name);
        const auto source = directory / (std::string(declaration.name) + ".hlsl");
        {
            std::ofstream file(source);
            ASSERT_TRUE(file);
            file << shaderSource;
        }
        if (declaration.vertex) {
            std::ofstream meta(source.string() + ".meta");
            ASSERT_TRUE(meta);
            meta << "[meta]\nguid = '7d8b7199bbab4000a02924e50b97d10" << (index + 1)
                 << "'\n[shader]\nversion = 1\nvertex = '" << declaration.vertex
                 << "'\nsurface = '" << declaration.surface
                 << "'\nopacity = 'custom'\nvariants = 'none'\npreview = 'water'\n";
        }
        const auto shader = resources.Shaders().Load(source.generic_string());
        ASSERT_TRUE(shader.IsValid());
        const auto capabilities = resources.Shaders().GetCapabilities(shader);
        ASSERT_FALSE(capabilities.SupportsWaterGeometry());
        if (index == 1) {
            EXPECT_EQ(capabilities.vertex, renderer::ShaderVertexContract::STANDARD_SURFACE);
        }
        if (index == 2) {
            EXPECT_EQ(capabilities.surface, renderer::ShaderSurfaceContract::UNLIT);
        }
        if (index == 0) {
            const auto raw = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {}, nullptr, {},
                nullptr, nullptr, {}, {}, 0, {}, nullptr, false, shader, false, false, poisonBuffer);
            ASSERT_EQ(raw.size(), baseline.size());
            double colorDifference = 0;
            for (size_t pixel = 0; pixel < raw.size() / 4; ++pixel)
                colorDifference += std::abs(raw[pixel * 4] - baseline[pixel * 4])
                    + std::abs(raw[pixel * 4 + 2] - baseline[pixel * 4 + 2]);
            EXPECT_GT(colorDifference, 100.0);
        }
        const auto fallback = RenderProductionWater(camera, water, shader, poisonBuffer, true, declaration.name);
        ASSERT_EQ(fallback.size(), baseline.size());
        float maximumError = 0;
        for (size_t offset = 0; offset < fallback.size(); ++offset) {
            ASSERT_TRUE(std::isfinite(fallback[offset]));
            maximumError = std::max(maximumError, std::abs(fallback[offset] - baseline[offset]));
        }
        EXPECT_LE(maximumError, 0.00001f);
    }
    RecordProperty("productionWaterFallback", "undeclared/wrong vertex/wrong surface preserve shared pixels and isolate custom b2/textures");
}

/// @brief Production declared appearance preserves its reflected parameters.
TEST_F(ProductionWaterShaderTest, ProductionDeclaredAppearancePreservesItsReflectedParameters)
{
    auto& resources = Resources();
    const auto shader = resources.Shaders().Load((std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT)
        / "Water/Examples/WaterToonExample.hlsl").generic_string());
    ASSERT_TRUE(shader.IsValid());
    ASSERT_TRUE(resources.Shaders().GetCapabilities(shader).SupportsWaterGeometry());
    const auto* loaded = resources.Get(shader);
    ASSERT_NE(loaded, nullptr);
    const renderer::ShaderDescriptor descriptor = loaded->GetDescriptor();
    ASSERT_GT(descriptor.cbufferSize, sizeof(renderer::WaterEffectParams));
    renderer::Material material;
    material.shader = shader;
    material.paramData.assign(descriptor.cbufferSize, uint8_t{0});
    const auto write = [&](const char* name, std::initializer_list<float> values) {
        const auto* variable = descriptor.FindVar(name);
        EXPECT_NE(variable, nullptr);
        if (!variable || variable->ValueCount() != values.size()) {
            return;
        }
        uint32_t element = 0;
        for (const float value : values) {
            const uint64_t offset = variable->ValueOffset(element++);
            if (offset + sizeof(value) <= material.paramData.size())
                std::memcpy(material.paramData.data() + offset, &value, sizeof(value));
        }
    };
    write("shallowTint", {0.05f, 0.2f, 0.9f});
    write("deepTint", {0.05f, 0.2f, 0.9f});
    write("depthRange", {6});
    write("depthBands", {4});
    write("textureScale", {0.2f});
    write("highlightThreshold", {0.95f});
    material.Upload(resources, descriptor);
    ASSERT_TRUE(material.paramsBuffer.IsValid());
    renderer::Camera camera;
    camera.m_position = {0, 7, -2};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 9;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    const auto water = MakeWater();
    const auto blue = RenderProductionWater(camera, water, shader, material.paramsBuffer, false, "DeclaredToonBlue");
    write("shallowTint", {0.9f, 0.04f, 0.02f});
    write("deepTint", {0.9f, 0.04f, 0.02f});
    material.Upload(resources, descriptor);
    const auto red = RenderProductionWater(camera, water, shader, material.paramsBuffer, false, "DeclaredToonRed");
    ASSERT_EQ(blue.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(red.size(), blue.size());
    double tintDifference = 0, alphaDifference = 0;
    size_t visible = 0;
    for (size_t pixel = 0; pixel < red.size() / 4; ++pixel) {
        for (size_t channel = 0; channel < 3; ++channel) {
            ASSERT_TRUE(std::isfinite(red[pixel * 4 + channel]));
            tintDifference += std::abs(red[pixel * 4 + channel] - blue[pixel * 4 + channel]);
        }
        alphaDifference += std::abs(red[pixel * 4 + 3] - blue[pixel * 4 + 3]);
        visible += red[pixel * 4 + 3] > 0.01f;
    }
    EXPECT_GT(visible, 500u);
    EXPECT_GT(tintDifference, 100.0);
    EXPECT_LT(alphaDifference, 0.001);
    RecordProperty("productionWaterAppearance", "declared shared geometry retains custom pixel shader and reflected b2");
}

/// @brief Whole shared patch preserves the legacy uniform grid output.
TEST_F(WaterShaderTest, WholeSharedPatchPreservesTheLegacyUniformGridOutput)
{
    renderer::Camera camera;
    camera.m_position = {1, 8, -0.4f};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 9.5f;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.worldMatrix.m[0][0] = 0.9f;
    water.worldMatrix.m[2][2] = 1.15f;
    water.worldMatrix.m[0][3] = 1;
    water.worldMatrix.m[2][3] = -0.4f;
    water.normalParams.x = WATER_X * 0.9f;
    water.normalParams.y = WATER_Z * 1.15f;
    water.timeParams = {water.normalParams.x / CELLS_X, water.normalParams.y / CELLS_Z, 1, 0.31f};
    water.refractionFlowParams = {0, 0, 0.06f, 0.06f};
    water.waveShapeParams = {0.2f, 0, 0, 0};
    water.waveDir[0] = {0.8f, 0.6f, 0.2f, 1};
    const float waveNumber = math::TWO_PI / 3.2f;
    water.waveParams[0] = {0.15f, 3.2f, std::sqrt(9.8f * waveNumber), waveNumber};
    water.reflectParams = {0, 0.3f, 0, 1};
    water.wvpMatrix = camera.GetGpuViewProjection() * water.worldMatrix;
    const auto uniform = RenderWater(camera, water, false, true);
    ASSERT_EQ(uniform.size(), EXTENT * EXTENT * 4u);

    water.patchRect = {0, 0, 1, 1};
    water.patchCellSize = {water.timeParams.x, water.timeParams.y, 1, static_cast<float>(CELLS_X)};
    for (size_t boundary = 0; boundary < 4; ++boundary) {
        water.patchEdgeCellSize[boundary] = {water.timeParams.x, water.timeParams.y, 0, 0};
        water.patchCornerCellSize[boundary] = water.patchEdgeCellSize[boundary];
    }
    // 正規化 VB をそのまま描けば水域が [0,1]m へ縮むため、旧 VB の位置を偶然使う実装は一致しない。
    const auto shared = RenderWater(camera, water, false, true, true);
    ASSERT_EQ(shared.size(), uniform.size());
    float maximumDifference = 0;
    size_t mismatches = 0, visible = 0;
    for (size_t pixel = 0; pixel < EXTENT * EXTENT; ++pixel) {
        const bool uniformCovered = uniform[pixel * 4] > 0.5f;
        const bool sharedCovered = shared[pixel * 4] > 0.5f;
        mismatches += uniformCovered != sharedCovered;
        visible += uniformCovered;
        for (size_t channel = 0; channel < 4; ++channel) {
            const size_t offset = pixel * 4 + channel;
            ASSERT_TRUE(std::isfinite(uniform[offset]));
            ASSERT_TRUE(std::isfinite(shared[offset]));
            maximumDifference = (std::max)(maximumDifference, std::abs(uniform[offset] - shared[offset]));
        }
    }
    EXPECT_EQ(mismatches, 0u);
    EXPECT_GT(visible, 5000u);
    EXPECT_LT(visible, EXTENT * EXTENT - 1000u);
    EXPECT_LE(maximumDifference, 0.001f);
}

/// @brief Mixed patch LODs keep the wavy surface watertight and selectable.
TEST_F(WaterShaderTest, MixedPatchLodsKeepTheWavySurfaceWatertightAndSelectable)
{
    constexpr uint32_t cells = 4;
    ASSERT_TRUE(PrepareSharedGrid(cells));
    renderer::SurfacePatchSurface surface;
    surface.localMin = {-WATER_X * 0.5f, -WATER_Z * 0.5f};
    surface.localMax = { WATER_X * 0.5f,  WATER_Z * 0.5f};
    surface.worldMatrix.m[1][2] = 0.15f;
    surface.minHeight = -0.4f;
    surface.maxHeight = 0.4f;
    surface.horizontalDisplacement = 0.15f;
    renderer::SurfacePatchLodSettings settings;
    settings.cellsPerPatch = cells;
    settings.maxDepth = 4;
    settings.maxPatches = 256;
    settings.nearDistance = 1.2f;
    settings.nearCellSize = 0.125f;
    renderer::SurfacePatchView view;
    view.cameraPosition = {-2.7f, 0, -1.1f};
    view.orthographic = true;
    view.projectionScalePixels = 0.001f;
    renderer::SurfacePatchSelection patches;
    ASSERT_TRUE(renderer::SelectSurfacePatches(surface, settings, view, patches));
    ASSERT_GT(patches.patches.size(), 1u);
    size_t stitched = 0;
    uint32_t minimumDepth = settings.maxDepth, maximumDepth = 0;
    for (const auto& patch : patches.patches) {
        stitched += patch.coarseEdgeMask != 0;
        minimumDepth = (std::min)(minimumDepth, patch.depth);
        maximumDepth = (std::max)(maximumDepth, patch.depth);
    }
    ASSERT_GT(stitched, 0u);
    ASSERT_GT(maximumDepth, minimumDepth);

    renderer::Camera camera;
    camera.m_position = {0, 7, -2};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 9;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.worldMatrix = surface.worldMatrix;
    water.normalParams.y = WATER_Z * std::sqrt(1.0f + 0.15f * 0.15f);
    water.wvpMatrix = camera.GetGpuViewProjection() * water.worldMatrix;
    water.waveDir[0] = {0.8f, 0.6f, 0.45f, 1};
    const float waveNumber = math::TWO_PI / 1.1f;
    water.waveParams[0] = {0.2f, 1.1f, std::sqrt(9.8f * waveNumber), waveNumber};
    water.reflectParams = {0, 0.2f, 0, 1};
    for (float time : {0.0f, 0.31f}) {
        SCOPED_TRACE(time);
        water.timeParams.w = time;
        const auto color = RenderWater(camera, water, false, false, false, &patches);
        const auto selection = RenderWater(camera, water, true, false, false, &patches);
        ASSERT_EQ(color.size(), EXTENT * EXTENT * 4u);
        ASSERT_EQ(selection.size(), color.size());
        size_t mismatches = 0, holes = 0;
        for (uint32_t y = 0; y < EXTENT; ++y) {
            for (uint32_t x = 0; x < EXTENT; ++x) {
                const size_t offset = (y * EXTENT + x) * 4;
                ASSERT_TRUE(std::isfinite(color[offset]));
                ASSERT_TRUE(std::isfinite(selection[offset]));
                const bool covered = color[offset] > 0.5f;
                const bool selected = selection[offset] > 0.5f;
                mismatches += covered != selected;
                // 外周から 1m 以上内側の ROI は波の水平移動後も水域内で、継ぎ目の背景露出だけを数える。
                if (x >= 24 && x < 104 && y >= 42 && y < 86) {
                    holes += !selected;
                }
            }
        }
        EXPECT_EQ(mismatches, 0u);
        EXPECT_EQ(holes, 0u);
    }
}

/// @brief Instanced patch runs preserve wave morph color and selection pixels.
TEST_F(WaterShaderTest, InstancedPatchRunsPreserveWaveMorphColorAndSelectionPixels)
{
    ASSERT_TRUE(PrepareSharedGrid(4));
    renderer::SurfacePatchSurface surface;
    surface.localMin = {-4, -4};
    surface.localMax = {4, 4};
    surface.minHeight = -0.5f;
    surface.maxHeight = 0.5f;
    renderer::SurfacePatchLodSettings settings;
    settings.cellsPerPatch = 4;
    settings.maxDepth = 3;
    settings.nearDistance = 2;
    settings.nearCellSize = 0.125f;
    settings.morphEnabled = true;
    renderer::SurfacePatchView view;
    view.cameraPosition = {-2.7f, 0.5f, -1.1f};
    view.cameraForward = {0, 0, 1};
    view.orthographic = true;
    view.projectionScalePixels = 0.001f;
    renderer::SurfacePatchSelection patches;
    ASSERT_TRUE(renderer::SelectSurfacePatches(surface, settings, view, patches));
    ASSERT_GT(patches.patches.size(), 4u);
    bool hasRun = false;
    for (size_t index = 1; index < patches.patches.size(); ++index)
        hasRun |= patches.patches[index - 1].coarseEdgeMask == patches.patches[index].coarseEdgeMask;
    ASSERT_TRUE(hasRun);
    renderer::Camera camera;
    camera.m_position = {0, 7, -2};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 9;
    camera.m_aspect = 1;
    camera.m_far = 30;
    auto water = MakeWater();
    water.wvpMatrix = camera.GetGpuViewProjection();
    water.waveDir[0] = {0.8f, 0.6f, 0.45f, 1};
    const float waveNumber = math::TWO_PI / 1.1f;
    water.waveParams[0] = {0.2f, 1.1f, std::sqrt(9.8f * waveNumber), waveNumber};
    water.reflectParams = {0, 0.2f, 0, 1};
    for (float time : {0.0f, 0.31f}) {
        water.timeParams.w = time;
        for (bool selection : {false, true}) {
            SCOPED_TRACE(selection);
            const auto reference = RenderWater(camera, water, selection, false, false, &patches,
                nullptr, {}, 0, {}, nullptr, {}, &settings, &view);
            const auto batched = RenderWater(camera, water, selection, false, false, &patches,
                nullptr, {}, 0, {}, nullptr, {}, &settings, &view, {}, {}, 0, {}, nullptr, true);
            ASSERT_EQ(reference.size(), EXTENT * EXTENT * 4u);
            ASSERT_EQ(batched.size(), reference.size());
            size_t visible = 0;
            float maximumDifference = 0;
            for (size_t offset = 0; offset < reference.size(); ++offset) {
                ASSERT_TRUE(std::isfinite(batched[offset]));
                maximumDifference = (std::max)(maximumDifference, std::abs(batched[offset] - reference[offset]));
                if (offset % 4u == 0u) {
                    visible += reference[offset] > 0.5f;
                }
            }
            EXPECT_GT(visible, 1000u);
            EXPECT_LE(maximumDifference, 0.001f);
        }
    }
}

/// @brief Mesh shader matches indexed water for stitched morph patches and dispatch modes.
TEST_F(WaterShaderTest, MeshShaderMatchesIndexedWaterForStitchedMorphPatchesAndDispatchModes)
{
    auto& device = *m_bundle.renderer;
    if (!device.SupportsMeshShaders()) {
        GTEST_SKIP();
    }
    const bool supportsIndirect = device.SupportsIndirectDraw();
    const auto shaderRoot = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
    m_waterMeshShader = m_resources->Shaders().Load((shaderRoot / "Water/WaterMesh.ms.hlsl").generic_string());
    ASSERT_TRUE(m_waterMeshShader.IsValid());
    ASSERT_TRUE(PrepareSharedGrid(4));

    renderer::SurfacePatchSurface surface;
    surface.localMin = {-WATER_X * 0.5f, -WATER_Z * 0.5f};
    surface.localMax = {WATER_X * 0.5f, WATER_Z * 0.5f};
    surface.minHeight = -0.5f;
    surface.maxHeight = 0.5f;
    surface.horizontalDisplacement = 0.15f;
    renderer::SurfacePatchLodSettings settings;
    settings.cellsPerPatch = 4;
    settings.maxDepth = 3;
    settings.maxPatches = 256;
    settings.nearDistance = 1.2f;
    settings.nearCellSize = 0.125f;
    settings.morphEnabled = true;
    renderer::SurfacePatchView view;
    view.cameraPosition = {-2.7f, 0.5f, -1.1f};
    view.cameraForward = {0, 0, 1};
    view.viewportHeight = EXTENT;
    view.projectionScalePixels = 0.001f;
    view.minProjectionDistance = 0.1f;

    for (bool orthographic : {true, false}) {
        SCOPED_TRACE(orthographic ? "orthographic" : "perspective");
        view.orthographic = orthographic;
        renderer::SurfacePatchSelection patches;
        ASSERT_TRUE(renderer::SelectSurfacePatches(surface, settings, view, patches));
        ASSERT_FALSE(patches.patches.empty());
        size_t stitchedPatchCount = 0;
        for (const auto& patch : patches.patches) stitchedPatchCount += patch.coarseEdgeMask != 0;
        if (orthographic) {
            ASSERT_GT(stitchedPatchCount, 0u);
        }

        renderer::Camera camera;
        camera.m_position = {0, 7, -2};
        camera.LookAt({0, 0, 0});
        camera.m_projection = orthographic ? renderer::ProjectionMode::Orthographic
            : renderer::ProjectionMode::Perspective;
        camera.m_orthoHeight = 9;
        camera.m_fovY = 60;
        camera.m_aspect = 1;
        camera.m_near = 0.1f;
        camera.m_far = 30;
        auto water = MakeWater();
        water.wvpMatrix = camera.GetGpuViewProjection() * water.worldMatrix;
        water.waveDir[0] = {0.8f, 0.6f, 0.45f, 1};
        const float waveNumber = math::TWO_PI / 1.1f;
        water.waveParams[0] = {0.2f, 1.1f, std::sqrt(9.8f * waveNumber), waveNumber};
        water.reflectParams = {0, 0.2f, 0, 1};

        for (float time : {0.0f, 0.31f}) {
            SCOPED_TRACE(time);
            water.timeParams.w = time;
            const auto indexed = RenderWater(camera, water, false, false, false, &patches,
                nullptr, {}, 0, {}, nullptr, {}, &settings, &view);
            const auto directMesh = RenderWater(camera, water, false, false, false, &patches,
                nullptr, {}, 0, {}, nullptr, {}, &settings, &view, {}, {}, 0, {}, nullptr, true,
                m_waterMeshShader, true, false);
            const auto indirectMesh = supportsIndirect
                ? RenderWater(camera, water, false, false, false, &patches,
                    nullptr, {}, 0, {}, nullptr, {}, &settings, &view, {}, {}, 0, {}, nullptr, true,
                    m_waterMeshShader, true, true)
                : std::vector<float>{};
            ASSERT_EQ(indexed.size(), static_cast<size_t>(EXTENT) * EXTENT * 4u);
            ASSERT_EQ(directMesh.size(), indexed.size());
            if (supportsIndirect) {
                ASSERT_EQ(indirectMesh.size(), indexed.size());
            }

            size_t visible = 0;
            float directDifference = 0;
            float indirectDifference = 0;
            for (size_t offset = 0; offset < indexed.size(); ++offset) {
                ASSERT_TRUE(std::isfinite(indexed[offset]));
                ASSERT_TRUE(std::isfinite(directMesh[offset]));
                directDifference = (std::max)(directDifference, std::abs(indexed[offset] - directMesh[offset]));
                if (supportsIndirect) {
                    ASSERT_TRUE(std::isfinite(indirectMesh[offset]));
                    indirectDifference = (std::max)(indirectDifference,
                        std::abs(indexed[offset] - indirectMesh[offset]));
                }
                if (offset % 4u == 0u) {
                    visible += indexed[offset] > 0.5f;
                }
            }
            EXPECT_GT(visible, 1000u);
            EXPECT_LE(directDifference, 0.001f);
            if (supportsIndirect) {
                EXPECT_LE(indirectDifference, 0.001f);
            }
        }
    }
}

/// @brief Selection pass keeps mirrored water despite the shared backface culling state.
TEST_F(WaterShaderTest, SelectionPassKeepsMirroredWaterDespiteTheSharedBackfaceCullingState)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 9;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.worldMatrix.m[0][0] = -1;
    water.waveDir[0] = {0.8f, 0.6f, 0.25f, 1};
    const float waveNumber = math::TWO_PI / 3.0f;
    water.waveParams[0] = {0.3f, 3.0f, std::sqrt(9.8f * waveNumber), waveNumber};
    water.reflectParams = {0, 0.2f, 0, 1};
    water.timeParams.w = 0.4f;
    water.refractionFlowParams = {0, 0, 0.06f, 0.06f};
    water.wvpMatrix = camera.GetGpuViewProjection() * water.worldMatrix;
    const auto color = RenderWater(camera, water, false, false);
    const auto selection = RenderSelectionPass(camera, water);
    ASSERT_EQ(color.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(selection.size(), color.size());
    size_t mismatches = 0, visible = 0;
    for (size_t pixel = 0; pixel < EXTENT * EXTENT; ++pixel) {
        ASSERT_TRUE(std::isfinite(color[pixel * 4]));
        ASSERT_TRUE(std::isfinite(selection[pixel * 4]));
        const bool covered = color[pixel * 4] > 0.5f;
        const bool selected = selection[pixel * 4] > 0.5f;
        mismatches += covered != selected;
        visible += selected;
    }
    EXPECT_EQ(mismatches, 0u);
    EXPECT_GT(visible, 1000u);
    EXPECT_LT(visible, EXTENT * EXTENT - 1000u);
}

/// @brief Checks small waves whiten their crests and preserve the trough color.
TEST_F(WaterShaderTest, SmallWavesWhitenTheirCrestsAndPreserveTheTroughColor)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 6;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.shallowColorDepth = {0.04f, 0.10f, 0.12f, 1};
    water.deepColorDepth = {0.04f, 0.10f, 0.12f, 10};
    water.foamParams = {0.3f, 0.5f, 1, 0.5f};
    water.waveDir[0] = {1, 0, 0.05f, 1};
    const float waveNumber = math::TWO_PI / 3.0f;
    water.waveParams[0] = {0.03f, 3.0f, std::sqrt(9.8f * waveNumber), waveNumber};
    water.reflectParams = {0, 0, 0, 0.03f};
    water.wvpMatrix = camera.GetGpuViewProjection();
    const auto before = RenderWater(camera, water, false, false);
    ASSERT_EQ(before.size(), EXTENT * EXTENT * 4u);
    EXPECT_TRUE(SaveCaptureImage("SmallWaveBefore.png"));
    water.crestFoamParams = {0.25f, 0.15f, 0.9f, 0};
    const auto after = RenderWater(camera, water, false, false);
    ASSERT_EQ(after.size(), before.size());
    EXPECT_TRUE(SaveCaptureImage("SmallWaveAfter.png"));
    double crestBefore = 0, crestAfter = 0;
    float troughDifference = 0;
    size_t crestSamples = 0, troughSamples = 0;
    for (uint32_t y = 32; y < 96; ++y) {
        for (uint32_t x = 32; x < 96; ++x) {
            const float worldX = (static_cast<float>(x) + 0.5f) / EXTENT * camera.m_orthoHeight
                - camera.m_orthoHeight * 0.5f;
            const float height = std::sin(worldX * waveNumber);
            const size_t offset = (y * EXTENT + x) * 4;
            for (size_t channel = 0; channel < 3; ++channel) {
                ASSERT_TRUE(std::isfinite(before[offset + channel]));
                ASSERT_TRUE(std::isfinite(after[offset + channel]));
                if (height > 0.7f) {
                    crestBefore += before[offset + channel];
                    crestAfter += after[offset + channel];
                    ++crestSamples;
                } else if (height < -0.5f) {
                    troughDifference = (std::max)(troughDifference,
                        std::abs(before[offset + channel] - after[offset + channel]));
                    ++troughSamples;
                }
            }
        }
    }
    ASSERT_GT(crestSamples, 100u);
    ASSERT_GT(troughSamples, 100u);
    EXPECT_GT(crestAfter / crestSamples, crestBefore / crestSamples + 0.3);
    EXPECT_GT(crestAfter / crestSamples, 0.45);
    EXPECT_LE(troughDifference, 0.001f);
    water.foamParams.z = 0;
    const auto independent = RenderWater(camera, water, false, false);
    ASSERT_EQ(independent.size(), after.size());
    float independentDifference = 0;
    for (size_t pixel = 0; pixel < EXTENT * EXTENT; ++pixel) {
        for (size_t channel = 0; channel < 3; ++channel) {
            const size_t offset = pixel * 4 + channel;
            independentDifference = (std::max)(independentDifference, std::abs(independent[offset] - after[offset]));
        }
    }
    // 岸・渦・地形の泡が無い条件では、岸の強度を 0 にしても波頭の白化は変わらない。
    EXPECT_LE(independentDifference, 0.001f);
}

/// @brief Past crests leave a weaker moving trail and foam needs light.
TEST_F(WaterShaderTest, PastCrestsLeaveAWeakerMovingTrailAndFoamNeedsLight)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 6;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.shallowColorDepth = {0.04f, 0.10f, 0.12f, 1};
    water.deepColorDepth = {0.04f, 0.10f, 0.12f, 10};
    water.foamParams = {0.3f, 0.5f, 1, 0.5f};
    water.waveDir[0] = {1, 0, 0.05f, 1};
    const float waveNumber = math::TWO_PI / 3.0f;
    const float omega = std::sqrt(9.8f * waveNumber);
    water.waveParams[0] = {0.03f, 3.0f, omega, waveNumber};
    water.reflectParams = {0, 0, 0, 0.03f};
    water.crestFoamParams = {0.25f, 0.15f, 0.9f, 0};
    water.wvpMatrix = camera.GetGpuViewProjection();
    const auto instant = RenderWater(camera, water, false, false);
    water.crestFoamParams.w = 1.2f;
    const auto trail = RenderWater(camera, water, false, false);
    ASSERT_EQ(instant.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(trail.size(), instant.size());
    double oldCrestTrail = 0, oldCrestInstant = 0, freshCrest = 0;
    size_t oldSamples = 0, freshSamples = 0;
    for (uint32_t y = 32; y < 96; ++y) {
        for (uint32_t x = 32; x < 96; ++x) {
            const float worldX = (static_cast<float>(x) + 0.5f) / EXTENT * camera.m_orthoHeight
                - camera.m_orthoHeight * 0.5f;
            const float phase = worldX * waveNumber;
            const size_t offset = (y * EXTENT + x) * 4;
            // 現在は谷でも 0.6s 前に山だった粒だけを取り、瞬間の白波と履歴を区別する。
            const bool pastOnly = std::sin(phase) < -0.5f && std::sin(phase + omega * 0.6f) > 0.7f;
            for (size_t channel = 0; channel < 3; ++channel) {
                if (pastOnly) {
                    oldCrestTrail += trail[offset + channel];
                    oldCrestInstant += instant[offset + channel];
                    ++oldSamples;
                } else if (std::sin(phase) > 0.7f) {
                    freshCrest += trail[offset + channel];
                    ++freshSamples;
                }
            }
        }
    }
    ASSERT_GT(oldSamples, 50u);
    ASSERT_GT(freshSamples, 50u);
    EXPECT_GT(oldCrestTrail / oldSamples, oldCrestInstant / oldSamples + 0.05);
    EXPECT_LT(oldCrestTrail / oldSamples, freshCrest / freshSamples - 0.1);

    water.timeParams.w = 0.31f;
    const auto moved = RenderWater(camera, water, false, false);
    ASSERT_EQ(moved.size(), trail.size());
    size_t changed = 0;
    for (uint32_t y = 32; y < 96; ++y) {
        for (uint32_t x = 32; x < 96; ++x) {
            const size_t offset = (y * EXTENT + x) * 4;
            changed += std::abs(moved[offset] - trail[offset]) > 0.1f;
        }
    }
    EXPECT_GT(changed, 100u);
    const math::Vector3 darkness{};
    const auto dark = RenderWater(camera, water, false, false, false, nullptr, &darkness);
    ASSERT_EQ(dark.size(), trail.size());
    float brightest = 0;
    for (uint32_t y = 32; y < 96; ++y) {
        for (uint32_t x = 32; x < 96; ++x) {
            const size_t offset = (y * EXTENT + x) * 4;
            for (size_t channel = 0; channel < 3; ++channel) {
                ASSERT_TRUE(std::isfinite(dark[offset + channel]));
                brightest = (std::max)(brightest, dark[offset + channel]);
            }
        }
    }
    EXPECT_LE(brightest, 0.0001f);
}

/// @brief Horizon breaker foam fades in at the crest coverage threshold.
TEST_F(WaterShaderTest, HorizonBreakerFoamFadesInAtTheCrestCoverageThreshold)
{
    constexpr float AMPLITUDE = 2.0f;
    constexpr float WAVELENGTH = 32.0f;
    constexpr float CREST_HEIGHT = 0.55f;
    const float phase = std::asin(CREST_HEIGHT);
    renderer::Camera camera;
    camera.m_position = {AMPLITUDE * std::cos(phase), 10.0f, 0.0f};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 2.0f;
    camera.m_aspect = 1.0f;
    camera.m_near = 0.1f;
    camera.m_far = 30.0f;

    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1.0f;
    water.reflectParams.w = AMPLITUDE;
    water.waveControls.x = 1.0f;
    water.waveDir[0] = {1.0f, 0.0f, 1.0f, 1.0f};
    water.waveParams[0] = {AMPLITUDE, WAVELENGTH, 0.0f, math::TWO_PI / WAVELENGTH};
    water.wavePhasePacked[0].x = phase;
    water.wvpMatrix = camera.GetGpuViewProjection();
    water.crestFoamParams = {0.66f, 0.2f, 0.9f, 0.0f};

    // Hold the displaced crest and its compression fixed while exposing the onset of foam coverage.
    const auto belowThreshold = RenderWater(camera, water, false, false);
    water.crestFoamParams.x = 0.54f;
    const auto justAboveThreshold = RenderWater(camera, water, false, false);
    water.crestFoamParams.x = 0.3f;
    const auto fullCoverage = RenderWater(camera, water, false, false);
    ASSERT_EQ(belowThreshold.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(justAboveThreshold.size(), belowThreshold.size());
    ASSERT_EQ(fullCoverage.size(), belowThreshold.size());

    const size_t center = (EXTENT / 2u * EXTENT + EXTENT / 2u) * 4u;
    EXPECT_GT(belowThreshold[center + 3u], 0.9f);
    EXPECT_NEAR(justAboveThreshold[center], belowThreshold[center], 0.03f);
    EXPECT_GT(fullCoverage[center], belowThreshold[center] + 0.10f);
}

/// @brief Far ocean patches remove the finite edge discard and remain selectable.
TEST_F(WaterShaderTest, FarOceanPatchesRemoveTheFiniteEdgeDiscardAndRemainSelectable)
{
    renderer::Camera camera;
    camera.m_position = {4.15f, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 1;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.patchRect = {0.98f, 0.4f, 1.05f, 0.6f};
    water.patchCellSize = {WATER_X * 0.07f / CELLS_X, WATER_Z * 0.2f / CELLS_Z,
        1, static_cast<float>(CELLS_X)};
    for (size_t boundary = 0; boundary < 4; ++boundary) {
        water.patchEdgeCellSize[boundary] = {water.patchCellSize.x, water.patchCellSize.y, 0, 0};
        water.patchCornerCellSize[boundary] = water.patchEdgeCellSize[boundary];
    }
    water.refractionFlowParams = {0, 0, 0.08f, 0.08f};
    water.wvpMatrix = camera.GetGpuViewProjection();
    const auto finite = RenderWater(camera, water, false, false, true);
    water.farOceanParams = {1, 1, 0.15f, 0};
    const auto farPixels = RenderWater(camera, water, false, false, true);
    const auto selected = RenderWater(camera, water, true, false, true);
    ASSERT_EQ(finite.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(farPixels.size(), finite.size());
    ASSERT_EQ(selected.size(), finite.size());
    size_t newlyVisible = 0, mismatches = 0, outsideVisible = 0;
    for (uint32_t y = 0; y < EXTENT; ++y) {
        for (uint32_t x = 0; x < EXTENT; ++x) {
            const size_t offset = (y * EXTENT + x) * 4;
            const bool shown = farPixels[offset] > 0.5f;
            newlyVisible += shown && finite[offset] <= 0.5f;
            mismatches += shown != (selected[offset] > 0.5f);
            // ROI は有限水域 X=4m の外で、隣接 far パッチの矩形内にある。
            if (x >= 60 && x < 90 && y >= 32 && y < 96) {
                outsideVisible += shown;
            }
        }
    }
    EXPECT_GT(newlyVisible, 2000u);
    EXPECT_EQ(mismatches, 0u);
    EXPECT_EQ(outsideVisible, 30u * 64u);
}

/// @brief Far ocean stops repeating the clamped ripple outside the water body.
TEST_F(WaterShaderTest, FarOceanStopsRepeatingTheClampedRippleOutsideTheWaterBody)
{
    renderer::Camera camera;
    camera.m_position = {4.3f, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 1;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.patchRect = {0.98f, 0.4f, 1.08f, 0.6f};
    water.patchCellSize = {WATER_X * 0.10f / CELLS_X, WATER_Z * 0.2f / CELLS_Z,
        1, static_cast<float>(CELLS_X)};
    for (size_t boundary = 0; boundary < 4; ++boundary) {
        water.patchEdgeCellSize[boundary] = {water.patchCellSize.x, water.patchCellSize.y, 0, 0};
        water.patchCornerCellSize[boundary] = water.patchEdgeCellSize[boundary];
    }
    water.farOceanParams = {1, 1, 0.15f, 0};
    water.wvpMatrix = camera.GetGpuViewProjection();
    const math::Vector3 ambient{1, 1, 1};
    const auto neutral = RenderWater(camera, water, false, true, true, nullptr, &ambient, {}, 1);
    const auto ripple = RaisedRipple(true);
    ASSERT_TRUE(ripple.IsValid());
    const auto faded = RenderWater(camera, water, false, true, true, nullptr, &ambient, ripple, 1);
    water.farOceanParams.z = 1000;
    const auto repeated = RenderWater(camera, water, false, true, true, nullptr, &ambient, ripple, 1);
    ASSERT_EQ(neutral.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(faded.size(), neutral.size());
    ASSERT_EQ(repeated.size(), neutral.size());
    float maximumDifference = 0;
    double neutralRed = 0, repeatedRed = 0;
    size_t samples = 0;
    for (uint32_t y = 32; y < 96; ++y) {
        for (uint32_t x = 64; x < 96; ++x) {
            const size_t offset = (y * EXTENT + x) * 4;
            // X>4.3m は 0.15m の減衰帯を越えるため、波紋の頂点高さと白輪が消える。
            for (size_t channel = 0; channel < 3; ++channel) {
                ASSERT_TRUE(std::isfinite(faded[offset + channel]));
                maximumDifference = (std::max)(maximumDifference,
                    std::abs(faded[offset + channel] - neutral[offset + channel]));
            }
            neutralRed += neutral[offset];
            repeatedRed += repeated[offset];
            ++samples;
        }
    }
    EXPECT_LE(maximumDifference, 0.001f);
    // 大きい減衰幅では clamp した B=1 の偽の高さが吸収を変え、白輪が残る実装では照明色も変わる。
    EXPECT_GT(std::abs(neutralRed / samples - repeatedRed / samples), 0.02);
}

/// @brief Packed terrain depth keeps byte carries smooth and rejects missing or dry bottoms.
TEST_F(WaterShaderTest, PackedTerrainDepthKeepsByteCarriesSmoothAndRejectsMissingOrDryBottoms)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 6;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.shallowColorDepth = {0.04f, 0.10f, 0.12f, 1};
    water.deepColorDepth = {0.04f, 0.10f, 0.12f, 10};
    water.foamParams = {0.85f, 0.03f, 1, 0.5f};
    water.waveDir[0] = {1, 0, 0, 1};
    const float waveNumber = math::TWO_PI / 1000.0f;
    const float omega = std::sqrt(9.8f * waveNumber);
    water.waveParams[0] = {0.8f, 1000.0f, omega, waveNumber};
    water.reflectParams = {0, 0, 0, 0.8f};
    water.timeParams.w = -math::PI * 0.5f / omega;
    water.wvpMatrix = camera.GetGpuViewProjection();
    // 32767/32768 の境目は G=127,B=255 から G=128,B=0 へ桁上がりする。
    const auto carry = TerrainInfoTexture({0, 127, 255, 1, 0, 128, 0, 1});
    const auto missing = TerrainInfoTexture({255, 128, 0, 0, 255, 128, 0, 0});
    const auto dry = TerrainInfoTexture({255, 0, 0, 3, 255, 0, 0, 3});
    ASSERT_TRUE(carry && missing && dry);
    // SceneDepth は背景のまま。水底情報が無ければ岸の泡を出す可視ジオメトリは無い。
    const auto withoutInfo = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, carry);
    water.terrainInfoParams = {1, 100, 2, 1};
    const auto shore = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, carry);
    const auto noBottom = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, missing);
    const auto dryBottom = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, dry);
    ASSERT_EQ(withoutInfo.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(shore.size(), withoutInfo.size());
    ASSERT_EQ(noBottom.size(), withoutInfo.size());
    ASSERT_EQ(dryBottom.size(), withoutInfo.size());
    double baseline = 0, litShore = 0;
    float shorelineVariation = 0, invalidBottomDifference = 0;
    size_t samples = 0;
    const size_t reference = (64u * EXTENT + 64u) * 4u;
    for (uint32_t y = 48; y < 80; ++y) {
        for (uint32_t x = 48; x < 80; ++x) {
            const size_t offset = (y * EXTENT + x) * 4;
            for (size_t channel = 0; channel < 3; ++channel) {
                ASSERT_TRUE(std::isfinite(shore[offset + channel]));
                ASSERT_TRUE(std::isfinite(noBottom[offset + channel]));
                ASSERT_TRUE(std::isfinite(dryBottom[offset + channel]));
                baseline += withoutInfo[offset + channel];
                litShore += shore[offset + channel];
                shorelineVariation = (std::max)(shorelineVariation,
                    std::abs(shore[offset + channel] - shore[reference + channel]));
                invalidBottomDifference = (std::max)(invalidBottomDifference,
                    (std::max)(std::abs(noBottom[offset + channel] - withoutInfo[offset + channel]),
                        std::abs(dryBottom[offset + channel] - withoutInfo[offset + channel])));
                ++samples;
            }
        }
    }
    EXPECT_GT(litShore / samples, baseline / samples + 0.4);
    // 実水深は約0.8mで閾値0.85mの内側。byteを先に補間・丸めると偽の水深差が帯を切る。
    EXPECT_LE(shorelineVariation, 0.002f);
    EXPECT_LE(invalidBottomDifference, 0.001f);
}

/// @brief Clipped terrain depth does not whiten deep water with a shallow physical depth limit.
TEST_F(WaterShaderTest, ClippedTerrainDepthDoesNotWhitenDeepWaterWithAShallowPhysicalDepthLimit)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 6;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.shallowColorDepth = {0.04f, 0.10f, 0.12f, 1};
    water.deepColorDepth = {0.04f, 0.10f, 0.12f, 10};
    water.foamParams = {0.3f, 0.5f, 1, 0.5f};
    water.wvpMatrix = camera.GetGpuViewProjection();
    const auto baseline = RenderWater(camera, water, false, false);
    const auto clipped = TerrainInfoTexture({0, 255, 255, 5, 0, 255, 255, 5});
    ASSERT_TRUE(clipped.IsValid());
    water.terrainInfoParams = {1, 0.1f, 2, 1};
    const auto actual = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, clipped);
    ASSERT_EQ(actual.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(actual.size(), baseline.size());
    float maximumDifference = 0;
    for (uint32_t y = 32; y < 96; ++y) {
        for (uint32_t x = 32; x < 96; ++x) {
            const size_t offset = (y * EXTENT + x) * 4;
            for (size_t channel = 0; channel < 3; ++channel) {
                ASSERT_TRUE(std::isfinite(actual[offset + channel]));
                maximumDifference = (std::max)(maximumDifference,
                    std::abs(actual[offset + channel] - baseline[offset + channel]));
            }
        }
    }
    EXPECT_LE(maximumDifference, 0.001f);
}

/// @brief Additional wave count and phase offsets change projected coverage.
TEST_F(WaterShaderTest, AdditionalWaveCountAndPhaseOffsetsChangeProjectedCoverage)
{
    renderer::Camera camera;
    camera.m_position = {0, 2, -6};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.waveControls = {0, 0, 0, 1};
    water.waveShapeParams.x = 0;
    water.reflectParams.y = 0.9f;
    water.waveDir[4] = {1, 0, 0, 1};
    const float waveNumber = math::TWO_PI / 1000.0f;
    water.waveParams[4] = {0.8f, 1000.0f, 0, waveNumber};
    water.wavePhasePacked[1].x = 0;
    water.wvpMatrix = camera.GetGpuViewProjection();

    const auto countZero = RenderWater(camera, water, true, false);
    water.waveControls.x = 4;
    const auto countFour = RenderWater(camera, water, true, false);
    water.waveControls.x = 5;
    const auto phaseZero = RenderWater(camera, water, true, false);
    water.wavePhasePacked[1].x = math::PI * 0.5f;
    const auto phaseQuarterTurn = RenderWater(camera, water, true, false);
    ASSERT_EQ(countZero.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(countFour.size(), countZero.size());
    ASSERT_EQ(phaseZero.size(), countZero.size());
    ASSERT_EQ(phaseQuarterTurn.size(), countZero.size());

    struct CoverageStats {
        size_t visible = 0;
        double centerY = 0;
    };
    const auto measure = [](const std::vector<float>& pixels) {
        CoverageStats stats;
        double ySum = 0;
        for (uint32_t y = 0; y < EXTENT; ++y) {
            for (uint32_t x = 0; x < EXTENT; ++x) {
                const size_t offset = (y * EXTENT + x) * 4;
                if (pixels[offset] > 0.5f) {
                    ++stats.visible;
                    ySum += static_cast<double>(y) + 0.5;
                }
            }
        }
        if (stats.visible > 0) {
            stats.centerY = ySum / static_cast<double>(stats.visible);
        }
        return stats;
    };
    size_t zeroFourMismatches = 0;
    size_t countFiveMismatches = 0;
    size_t phaseMismatches = 0;
    for (size_t pixel = 0; pixel < EXTENT * EXTENT; ++pixel) {
        const size_t offset = pixel * 4;
        zeroFourMismatches += (countZero[offset] > 0.5f) != (countFour[offset] > 0.5f);
        countFiveMismatches += (countZero[offset] > 0.5f) != (phaseQuarterTurn[offset] > 0.5f);
        phaseMismatches += (phaseZero[offset] > 0.5f) != (phaseQuarterTurn[offset] > 0.5f);
    }
    const auto flat = measure(countZero);
    const auto ignoredFifth = measure(countFour);
    const auto fifthWave = measure(phaseQuarterTurn);
    const auto zeroPhase = measure(phaseZero);
    EXPECT_GT(flat.visible, 1000u);
    EXPECT_EQ(flat.visible, ignoredFifth.visible);
    EXPECT_EQ(zeroFourMismatches, 0u);
    EXPECT_GT(countFiveMismatches, 100u);
    EXPECT_GT(phaseMismatches, 100u);
    EXPECT_GT(std::abs(fifthWave.centerY - zeroPhase.centerY), 8.0);
}

/// @brief Coefficient optics uses zero extinction and RGB Beer lambert transmission.
TEST_F(WaterShaderTest, CoefficientOpticsUsesZeroExtinctionAndRgbBeerLambertTransmission)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.deepColorDepth.w = 10;
    water.worldMatrix.m[1][3] = -1;
    water.wvpMatrix = camera.GetGpuViewProjection() * water.worldMatrix;
    const auto darkLight = MakeDarkLight();
    const auto averageCenter = [](const std::vector<float>& pixels) {
        std::array<double, 3> average{};
        size_t samples = 0;
        for (uint32_t y = 48; y < 80; ++y) {
            for (uint32_t x = 48; x < 80; ++x) {
                const size_t offset = (y * EXTENT + x) * 4;
                for (size_t channel = 0; channel < 3; ++channel)
                    average[channel] += pixels[offset + channel];
                ++samples;
            }
        }
        for (auto& channel : average) channel /= static_cast<double>(samples);
        return average;
    };

    const auto zeroExtinction = RenderOpticalWater(camera, water, darkLight, true);
    ASSERT_EQ(zeroExtinction.size(), EXTENT * EXTENT * 4u);
    const auto clearMean = averageCenter(zeroExtinction);
    for (double channel : clearMean) EXPECT_NEAR(channel, 1.0, 0.002);

    const std::array<float, 3> sigmaA = {0.2f, 0.4f, 0.6f};
    water.absorptionCoefficients = {sigmaA[0], sigmaA[1], sigmaA[2], 0};
    const auto oneMeter = RenderOpticalWater(camera, water, darkLight, true);
    ASSERT_EQ(oneMeter.size(), zeroExtinction.size());
    const auto oneMeterMean = averageCenter(oneMeter);
    for (size_t channel = 0; channel < sigmaA.size(); ++channel)
        EXPECT_NEAR(oneMeterMean[channel], std::exp(-sigmaA[channel]), 0.003);

    water.worldMatrix.m[1][3] = 0;
    water.wvpMatrix = camera.GetGpuViewProjection() * water.worldMatrix;
    const auto twoMeters = RenderOpticalWater(camera, water, darkLight, true);
    ASSERT_EQ(twoMeters.size(), zeroExtinction.size());
    const auto twoMeterMean = averageCenter(twoMeters);
    for (size_t channel = 0; channel < sigmaA.size(); ++channel) {
        EXPECT_NEAR(twoMeterMean[channel], std::exp(-2.0f * sigmaA[channel]), 0.003);
        EXPECT_LT(twoMeterMean[channel], oneMeterMean[channel]);
    }
}

/// @brief Horizon refraction uses Snell distance and falls back outside the search budget.
TEST_F(WaterShaderTest, HorizonRefractionUsesSnellDistanceAndFallsBackOutsideTheSearchBudget)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, -6};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1;
    water.absorptionCoefficients = {0.2f, 0.4f, 0.6f, 0};
    water.wvpMatrix = camera.GetGpuViewProjection();
    const auto dark = MakeDarkLight();
    water.refractionFlowParams.x = 0;
    const auto straight = RenderOpticalWater(camera, water, dark, true);
    water.refractionFlowParams.x = 0.00001f;
    const auto rejected = RenderOpticalWater(camera, water, dark, true);
    water.refractionFlowParams.x = 1;
    const auto bent = RenderOpticalWater(camera, water, dark, true);
    ASSERT_EQ(straight.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(rejected.size(), straight.size());
    ASSERT_EQ(bent.size(), straight.size());

    const float incidentCosine = std::abs(camera.GetForward().y);
    const float transmittedCosine = std::sqrt(1.0f - (1.0f - incidentCosine * incidentCosine) / (1.333f * 1.333f));
    const std::array<float, 3> absorption{0.2f, 0.4f, 0.6f};
    const size_t center = (EXTENT / 2 * EXTENT + EXTENT / 2) * 4u;
    for (size_t channel = 0; channel < absorption.size(); ++channel) {
        EXPECT_NEAR(straight[center + channel], std::exp(-absorption[channel] * 2.0f / incidentCosine), 0.004f);
        EXPECT_NEAR(bent[center + channel], std::exp(-absorption[channel] * 2.0f / transmittedCosine), 0.012f);
        EXPECT_NEAR(rejected[center + channel], straight[center + channel], 0.001f);
        EXPECT_GT(bent[center + channel], straight[center + channel] + 0.02f);
    }
}

/// @brief Horizon refraction rejects foreground color from adjacent texels.
TEST_F(WaterShaderTest, HorizonRefractionRejectsForegroundColorFromAdjacentTexels)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, -6};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1;
    water.absorptionCoefficients.z = 0.6f;
    water.wvpMatrix = camera.GetGpuViewProjection();
    const auto dark = MakeDarkLight();

    // The center ray samples depth at rows 74 then 72. Color filtering at its final hit also reaches row 73.
    constexpr uint32_t FOREGROUND_ROW = 73;
    const float pixelSize = camera.m_orthoHeight / static_cast<float>(EXTENT);
    const auto viewCenter = camera.m_position + camera.GetForward() * 4.0f;
    const auto top = viewCenter + camera.GetUp() * (0.5f * camera.m_orthoHeight - FOREGROUND_ROW * pixelSize);
    const auto bottom = top - camera.GetUp() * pixelSize;
    const auto right = camera.GetRight() * 4.0f;
    const renderer::Vertex depthGeometry[] = {
        {{-16, -2, -16}, {0, 1, 0}, {1, 0, 0}, {0, 0}},
        {{-16, -2, 16}, {0, 1, 0}, {1, 0, 0}, {0, 1}},
        {{16, -2, -16}, {0, 1, 0}, {1, 0, 0}, {1, 0}},
        {{16, -2, -16}, {0, 1, 0}, {1, 0, 0}, {1, 0}},
        {{-16, -2, 16}, {0, 1, 0}, {1, 0, 0}, {0, 1}},
        {{16, -2, 16}, {0, 1, 0}, {1, 0, 0}, {1, 1}},
        {top - right, {}, {}, {}},
        {bottom - right, {}, {}, {}},
        {top + right, {}, {}, {}},
        {top + right, {}, {}, {}},
        {bottom - right, {}, {}, {}},
        {bottom + right, {}, {}, {}}
    };
    VisualOverrides visual;
    visual.depthVertices = Resources().Buffers().CreateVertex(depthGeometry, sizeof(depthGeometry), sizeof(renderer::Vertex));
    visual.depthVertexCount = static_cast<uint32_t>(std::size(depthGeometry));
    ASSERT_TRUE(visual.depthVertices);

    std::vector<uint8_t> color(EXTENT * EXTENT * 4u);
    for (uint32_t y = 0; y < EXTENT; ++y) {
        for (uint32_t x = 0; x < EXTENT; ++x) {
            const size_t offset = (y * EXTENT + x) * 4u;
            color[offset] = y == FOREGROUND_ROW ? 255 : 0;
            color[offset + 2] = 255;
            color[offset + 3] = 255;
        }
    }
    const auto sceneColor = Resources().Textures().Create(color.data(), EXTENT, EXTENT);
    ASSERT_TRUE(sceneColor);

    const size_t center = (EXTENT / 2 * EXTENT + EXTENT / 2) * 4u;
    for (float strength : {1.0f, 0.024f}) {
        SCOPED_TRACE(strength);
        water.refractionFlowParams.x = strength;
        const auto continuous = RenderOpticalWater(camera, water, dark, true, sceneColor);
        const auto foreground = RenderWater(camera, water, false, true, false, nullptr, nullptr, {}, 0, {},
            &dark, sceneColor, nullptr, nullptr, {}, {}, 0, {}, &visual);
        ASSERT_EQ(continuous.size(), EXTENT * EXTENT * 4u);
        ASSERT_EQ(foreground.size(), continuous.size());
        EXPECT_GT(continuous[center], 0.05f);
        EXPECT_NEAR(foreground[center], 0.0f, 0.001f);
        EXPECT_NEAR(foreground[center + 2], continuous[center + 2], 0.001f);
    }
}

/// @brief Horizon transmission uses dielectric fresnel at normal and oblique incidence.
TEST_F(WaterShaderTest, HorizonTransmissionUsesDielectricFresnelAtNormalAndObliqueIncidence)
{
    renderer::Camera camera;
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 60;
    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1;
    water.surfaceParams = {1, 1, 0.4f, 2};
    const auto dark = MakeDarkLight();
    const size_t center = (EXTENT / 2 * EXTENT + EXTENT / 2) * 4u;
    constexpr float WATER_IOR = 1.333f;
    for (float horizontalDistance : {0.0f, 16.0f}) {
        camera.m_position = {0, 6, -horizontalDistance};
        if (horizontalDistance > 0.0f) {
            camera.LookAt({0, 0, 0});
        } else {
            camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
        }
        water.wvpMatrix = camera.GetGpuViewProjection();
        const auto pixels = RenderOpticalWater(camera, water, dark, true);
        ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
        const float cosine = std::abs(camera.GetForward().y);
        const float transmittedCosine = std::sqrt(1.0f - (1.0f - cosine * cosine) / (WATER_IOR * WATER_IOR));
        const float s = (cosine - WATER_IOR * transmittedCosine) / (cosine + WATER_IOR * transmittedCosine);
        const float p = (WATER_IOR * cosine - transmittedCosine) / (WATER_IOR * cosine + transmittedCosine);
        EXPECT_NEAR(pixels[center], 1.0f - 0.5f * (s * s + p * p), 0.003f);
    }
}

/// @brief Checks horizon direct scatter accounts for the incident and outgoing Beer paths.
TEST_F(WaterShaderTest, HorizonDirectScatterAccountsForTheIncidentAndOutgoingBeerPaths)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1;
    water.absorptionCoefficients = {0.4f, 0.2f, 0.05f, 0};
    water.scatteringCoefficients = {0.1f, 0.1f, 0.1f, 0};
    water.wvpMatrix = camera.GetGpuViewProjection();
    auto sunlight = MakeDarkLight();
    sunlight.lightColor = {1, 1, 1};
    sunlight.lightIntensity = 1;
    constexpr std::array<float, 3> EXTINCTION{0.5f, 0.3f, 0.15f};
    constexpr float WATER_IOR = 1.333f;
    const size_t center = (EXTENT / 2 * EXTENT + EXTENT / 2) * 4u;
    for (float sunCosine : {1.0f, 0.35f}) {
        sunlight.lightDir = {-std::sqrt(1.0f - sunCosine * sunCosine), -sunCosine, 0};
        const auto pixels = RenderOpticalWater(camera, water, sunlight, true, BlackTexture());
        ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
        const float waterCosine = std::sqrt(1.0f - (1.0f - sunCosine * sunCosine) / (WATER_IOR * WATER_IOR));
        const float s = (sunCosine - WATER_IOR * waterCosine) / (sunCosine + WATER_IOR * waterCosine);
        const float p = (WATER_IOR * sunCosine - waterCosine) / (WATER_IOR * sunCosine + waterCosine);
        const float beam = (1.0f - 0.5f * (s * s + p * p)) * sunCosine / waterCosine;
        const float scale = 1.0f + 1.0f / waterCosine;
        for (size_t channel = 0; channel < EXTINCTION.size(); ++channel) {
            const float extinction = EXTINCTION[channel] * scale;
            const float expected = 0.25f * beam * (0.1f / extinction) * (1.0f - std::exp(-extinction * 2.0f));
            EXPECT_NEAR(pixels[center + channel], expected, 0.002f);
        }
    }
}

/// @brief Horizon deep bottom and open water have matching scattering at grazing incidence.
TEST_F(WaterShaderTest, HorizonDeepBottomAndOpenWaterHaveMatchingScatteringAtGrazingIncidence)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, -60};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 1200;
    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1;
    water.absorptionCoefficients = {0.1f, 0.1f, 0.1f, 0};
    water.scatteringCoefficients = {0.2f, 0.2f, 0.2f, 0};
    water.opticalParams.y = 0.65f;
    water.wvpMatrix = camera.GetGpuViewProjection();
    auto sunlight = MakeDarkLight();
    sunlight.lightColor = {1, 1, 1};
    sunlight.lightIntensity = 4;
    sunlight.lightDir = {0, -0.5f, -std::sqrt(0.75f)};

    // Keep one half of the opaque depth buffer clear at the edge of an optically deep bottom.
    const renderer::Vertex deepBottom[] = {
        {{-600, -35, -600}, {}, {}, {}},
        {{-600, -35, 600}, {}, {}, {}},
        {{0, -35, -600}, {}, {}, {}},
        {{0, -35, -600}, {}, {}, {}},
        {{-600, -35, 600}, {}, {}, {}},
        {{0, -35, 600}, {}, {}, {}}
    };
    VisualOverrides visual;
    visual.effects.specularStrength = 0;
    visual.depthVertices = Resources().Buffers().CreateVertex(deepBottom, sizeof(deepBottom), sizeof(renderer::Vertex));
    visual.depthVertexCount = static_cast<uint32_t>(std::size(deepBottom));
    ASSERT_TRUE(visual.depthVertices);
    const auto pixels = RenderWater(camera, water, false, true, false, nullptr, nullptr, {}, 0, {},
        &sunlight, BlackTexture(), nullptr, nullptr, {}, {}, 0, {}, &visual);
    ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
    const size_t bottom = (EXTENT / 2 * EXTENT + EXTENT / 2 - 1) * 4u;
    const size_t open = bottom + 4u;
    EXPECT_GT(pixels[open], 0.01f);
    for (size_t channel = 0; channel < 3; ++channel)
        EXPECT_NEAR(pixels[bottom + channel], pixels[open + channel], 0.002f);
}

/// @brief Checks horizon scattering brightens the sunward swell face.
TEST_F(WaterShaderTest, HorizonScatteringBrightensTheSunwardSwellFace)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1;
    water.absorptionCoefficients = {0.3f, 0.1f, 0.03f, 0};
    water.scatteringCoefficients = {0.01f, 0.03f, 0.05f, 0};
    water.waveControls.x = 1;
    water.waveDir[0] = {1, 0, 0, 1};
    constexpr float WAVELENGTH = 12.0f;
    water.waveParams[0] = {1.4f, WAVELENGTH, 1, math::TWO_PI / WAVELENGTH};
    water.wvpMatrix = camera.GetGpuViewProjection();
    auto light = MakeDarkLight();
    light.lightColor = {1, 1, 1};
    light.lightIntensity = 1;
    const auto black = BlackTexture();
    const size_t center = (EXTENT / 2 * EXTENT + EXTENT / 2) * 4u;

    for (float phase : {0.0f, math::PI}) {
        water.wavePhasePacked[0].x = phase;
        light.lightDir = {0.8f, -0.6f, 0};
        const auto fromWest = RenderOpticalWater(camera, water, light, false, black);
        light.lightDir.x = -light.lightDir.x;
        const auto fromEast = RenderOpticalWater(camera, water, light, false, black);
        ASSERT_EQ(fromWest.size(), EXTENT * EXTENT * 4u);
        ASSERT_EQ(fromEast.size(), fromWest.size());
        const float westMinusEast = fromWest[center + 2] - fromEast[center + 2];
        EXPECT_GT(phase == 0.0f ? westMinusEast : -westMinusEast, 0.01f);
    }
}

/// @brief Horizon reflection retains long wave phase beyond the ripple filter.
TEST_F(WaterShaderTest, HorizonReflectionRetainsLongWavePhaseBeyondTheRippleFilter)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1;
    water.surfaceParams.y = 1;
    water.reflectParams.x = 1;
    water.detailParams = {64, 0, 0, 0.82f};
    water.waveControls = {1, 0, 0, 1};
    water.waveDir[0] = {1, 0, 0, 1};
    constexpr float WAVELENGTH = 12.0f;
    water.waveParams[0] = {1.4f, WAVELENGTH, 1, math::TWO_PI / WAVELENGTH};
    water.wvpMatrix = camera.GetGpuViewProjection();
    const auto dark = MakeDarkLight();
    VisualOverrides visual;
    visual.effects = {};
    visual.effects.specularStrength = 0.0f;
    visual.advanced.iblIntensity = 1.0f;
    // Amplify the reflected signal above the render target's half-float quantization.
    visual.advanced.iblSpecularScale = 4.0f;
    visual.environmentGradient = true;
    const auto render = [&] {
        return RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {},
            &dark, {}, nullptr, nullptr, {}, {}, 0, {}, &visual);
    };
    const auto first = render();
    water.wavePhasePacked[0].x = math::PI * 0.5f;
    const auto second = render();
    ASSERT_EQ(first.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(second.size(), first.size());
    double sumDifference = 0.0;
    for (uint32_t y = 48; y < 80; ++y)
        for (uint32_t x = 48; x < 80; ++x) {
            const size_t offset = (static_cast<size_t>(y) * EXTENT + x) * 4u;
            sumDifference += std::abs(first[offset + 2] - second[offset + 2]);
        }
    EXPECT_GT(sumDifference / (32 * 32), 0.001);
}

/// @brief Horizon open water scattering is independent of the legacy depth tint distance.
TEST_F(WaterShaderTest, HorizonOpenWaterScatteringIsIndependentOfTheLegacyDepthTintDistance)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1;
    water.absorptionCoefficients = {0.18f, 0.055f, 0.025f, 0};
    water.scatteringCoefficients = {0.009f, 0.025f, 0.04f, 0};
    water.wvpMatrix = camera.GetGpuViewProjection();
    auto ambient = MakeDarkLight();
    ambient.ambientColor = {0.2f, 0.3f, 0.4f};
    const auto shortTint = RenderOpticalWater(camera, water, ambient);
    water.deepColorDepth.w = 20;
    const auto longTint = RenderOpticalWater(camera, water, ambient);
    ASSERT_EQ(shortTint.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(longTint.size(), shortTint.size());
    const size_t center = (EXTENT / 2 * EXTENT + EXTENT / 2) * 4u;
    EXPECT_NEAR(shortTint[center + 2], 0.2f * 0.04f / 0.065f, 0.003f);
    EXPECT_NEAR(shortTint[center + 2], longTint[center + 2], 0.001f);
}

/// @brief Orthographic coefficient optics keeps equal depth across the plane and camera heights.
TEST_F(WaterShaderTest, OrthographicCoefficientOpticsKeepsEqualDepthAcrossThePlaneAndCameraHeights)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.deepColorDepth.w = 10;
    water.absorptionCoefficients = {0.15f, 0.3f, 0.45f, 0};
    const auto darkLight = MakeDarkLight();
    const auto read = [&](uint32_t x, uint32_t y, size_t channel) {
        return [x, y, channel](const std::vector<float>& pixels) {
            return pixels[(y * EXTENT + x) * 4 + channel];
        };
    };
    const std::array<uint32_t, 3> sampleX = {36, 64, 92};
    const std::array<float, 3> absorption = {
        water.absorptionCoefficients.x, water.absorptionCoefficients.y, water.absorptionCoefficients.z};
    std::array<std::array<float, 3>, 2> heights{};
    for (size_t heightIndex = 0; heightIndex < heights.size(); ++heightIndex) {
        camera.m_position.y = heightIndex == 0 ? 6.0f : 10.0f;
        water.wvpMatrix = camera.GetGpuViewProjection();
        const auto pixels = RenderOpticalWater(camera, water, darkLight, true);
        ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
        for (size_t channel = 0; channel < 3; ++channel) {
            const float center = read(64, 64, channel)(pixels);
            heights[heightIndex][channel] = center;
            for (uint32_t x : sampleX) EXPECT_NEAR(read(x, 64, channel)(pixels), center, 0.003f);
            const float sigma = absorption[channel];
            EXPECT_NEAR(center, std::exp(-2.0f * sigma), 0.003f);
        }
    }
    for (size_t channel = 0; channel < 3; ++channel)
        EXPECT_NEAR(heights[0][channel], heights[1][channel], 0.003f);

    water = MakeOpticalWater();
    water.deepColorDepth.w = 2;
    water.scatteringCoefficients = {0.8f, 0.8f, 0.8f, 0};
    water.opticalParams.y = -0.8f;
    auto sunlight = MakeDarkLight();
    sunlight.lightColor = {1, 1, 1};
    sunlight.lightIntensity = 1;
    std::array<std::array<float, 3>, 2> phaseHeights{};
    // Water shades the upper surface volume; submerged camera transport is owned and tested by Composite plus VolumetricLight.
    for (size_t heightIndex = 0; heightIndex < phaseHeights.size(); ++heightIndex) {
        camera.m_position.y = heightIndex == 0 ? 6.0f : 10.0f;
        water.wvpMatrix = camera.GetGpuViewProjection();
        const auto phasePixels = RenderOpticalWater(camera, water, sunlight, false, BlackTexture());
        ASSERT_EQ(phasePixels.size(), EXTENT * EXTENT * 4u);
        for (size_t channel = 0; channel < 3; ++channel) {
            const float center = read(64, 64, channel)(phasePixels);
            phaseHeights[heightIndex][channel] = center;
            EXPECT_GT(center, 1.0f);
            for (uint32_t x : {16u, 112u}) EXPECT_NEAR(read(x, 64, channel)(phasePixels), center, 0.01f);
        }
    }
    for (size_t channel = 0; channel < 3; ++channel)
        EXPECT_NEAR(phaseHeights[0][channel], phaseHeights[1][channel], 0.01f);
}

/// @brief Henyey greenstein scattering tracks forward and backward light.
TEST_F(WaterShaderTest, HenyeyGreensteinScatteringTracksForwardAndBackwardLight)
{
    renderer::Camera camera;
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.scatteringCoefficients = {0.8f, 0.8f, 0.8f, 0};
    water.opticalParams.y = 0.8f;
    auto sunlight = MakeDarkLight();
    sunlight.lightColor = {1, 1, 1};
    sunlight.lightIntensity = 1;
    const auto averageCenter = [](const std::vector<float>& pixels) {
        double red = 0;
        size_t samples = 0;
        for (uint32_t y = 48; y < 80; ++y) {
            for (uint32_t x = 48; x < 80; ++x) {
                red += pixels[(y * EXTENT + x) * 4];
                ++samples;
            }
        }
        return red / static_cast<double>(samples);
    };

    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    water.wvpMatrix = camera.GetGpuViewProjection();
    const auto backward = RenderOpticalWater(camera, water, sunlight, false, BlackTexture());
    ASSERT_EQ(backward.size(), EXTENT * EXTENT * 4u);

    // The above-water view is opposite the incident sun ray; negative g favors that phase without asking Water to shade a submerged camera path.
    water.opticalParams.y = -0.8f;
    const auto forward = RenderOpticalWater(camera, water, sunlight, false, BlackTexture());
    ASSERT_EQ(forward.size(), backward.size());
    const double backwardMean = averageCenter(backward);
    const double forwardMean = averageCenter(forward);
    EXPECT_GT(forwardMean, backwardMean * 4.0 + 0.05);
}

/// @brief Coefficient optics does not emit light into a black scene.
TEST_F(WaterShaderTest, CoefficientOpticsDoesNotEmitLightIntoABlackScene)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.scatteringCoefficients = {1, 1, 1, 0};
    water.opticalParams.y = 0.8f;
    water.wvpMatrix = camera.GetGpuViewProjection();
    const auto pixels = RenderOpticalWater(camera, water, MakeDarkLight(), false, BlackTexture());
    ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
    float brightest = 0;
    for (uint32_t y = 48; y < 80; ++y) {
        for (uint32_t x = 48; x < 80; ++x) {
            const size_t offset = (y * EXTENT + x) * 4;
            for (size_t channel = 0; channel < 3; ++channel) {
                ASSERT_TRUE(std::isfinite(pixels[offset + channel]));
                brightest = (std::max)(brightest, pixels[offset + channel]);
            }
        }
    }
    EXPECT_LE(brightest, 0.001f);
}

/// @brief Rectangle without bottom rejects background transmission and keeps lit scattering.
TEST_F(WaterShaderTest, RectangleWithoutBottomRejectsBackgroundTransmissionAndKeepsLitScattering)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.deepColorDepth.w = 20;
    water.absorptionCoefficients = {0.18f, 0.055f, 0.025f, 0};
    water.scatteringCoefficients = {0.009f, 0.025f, 0.04f, 0};
    water.opticalParams.y = 0.45f;
    water.wvpMatrix = camera.GetGpuViewProjection();
    const uint8_t red[] = {255, 0, 0, 255};
    const uint8_t blue[] = {0, 0, 255, 255};
    const auto redBackground = Resources().Textures().Create(red, 1, 1);
    const auto blueBackground = Resources().Textures().Create(blue, 1, 1);
    ASSERT_TRUE(redBackground && blueBackground);
    auto ambient = MakeDarkLight();
    ambient.ambientColor = {0.2f, 0.3f, 0.4f};
    const auto redPixels = RenderOpticalWater(camera, water, ambient, false, redBackground);
    const auto bluePixels = RenderOpticalWater(camera, water, ambient, false, blueBackground);
    const auto unlitPixels = RenderOpticalWater(camera, water, MakeDarkLight(), false, redBackground);
    ASSERT_EQ(redPixels.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(bluePixels.size(), redPixels.size());
    ASSERT_EQ(unlitPixels.size(), redPixels.size());
    float maximumDifference = 0;
    float unlitMaximum = 0;
    std::array<double, 3> litSum{};
    size_t samples = 0;
    for (uint32_t y = 48; y < 80; ++y) {
        for (uint32_t x = 48; x < 80; ++x) {
            const size_t offset = (y * EXTENT + x) * 4;
            EXPECT_GT(redPixels[offset + 3], 0.99f);
            for (size_t channel = 0; channel < 3; ++channel) {
                ASSERT_TRUE(std::isfinite(redPixels[offset + channel]));
                ASSERT_TRUE(std::isfinite(bluePixels[offset + channel]));
                ASSERT_TRUE(std::isfinite(unlitPixels[offset + channel]));
                maximumDifference = (std::max)(maximumDifference,
                    std::abs(redPixels[offset + channel] - bluePixels[offset + channel]));
                unlitMaximum = (std::max)(unlitMaximum, unlitPixels[offset + channel]);
                litSum[channel] += redPixels[offset + channel];
            }
            ++samples;
        }
    }
    EXPECT_LE(maximumDifference, 0.001f);
    EXPECT_LE(unlitMaximum, 0.001f);
    for (double channel : litSum) EXPECT_GT(channel / static_cast<double>(samples), 0.001);
    water.surfaceParams = {1, 1, 1, 5};
    water.reflectParams.x = 1;
    VisualOverrides sky;
    sky.effects.specularStrength = 0;
    sky.effects.rippleRingStrength = 0;
    sky.advanced.iblIntensity = 1;
    sky.advanced.iblDiffuseScale = 1;
    sky.advanced.iblSpecularScale = 1;
    sky.environmentGradient = true;
    const auto darkness = MakeDarkLight();
    const auto redReflection = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {},
        &darkness, redBackground, nullptr, nullptr, {}, {}, 0, {}, &sky);
    const auto blueReflection = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {},
        &darkness, blueBackground, nullptr, nullptr, {}, {}, 0, {}, &sky);
    ASSERT_EQ(redReflection.size(), redPixels.size());
    ASSERT_EQ(blueReflection.size(), redPixels.size());
    const size_t center = (EXTENT / 2 * EXTENT + EXTENT / 2) * 4;
    for (size_t channel = 0; channel < 3; ++channel) {
        ASSERT_TRUE(std::isfinite(redReflection[center + channel]));
        ASSERT_TRUE(std::isfinite(blueReflection[center + channel]));
        EXPECT_GT(redReflection[center + channel], 0.02f);
        EXPECT_NEAR(redReflection[center + channel], blueReflection[center + channel], 0.001f);
    }
}

/// @brief Checks underwater normal view transmits air through the Snell window without self emission.
TEST_F(WaterShaderTest, UnderwaterNormalViewTransmitsAirThroughTheSnellWindowWithoutSelfEmission)
{
    renderer::Camera camera;
    camera.m_position = {0, -6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, -math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 4;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.surfaceParams = {1, 1, 0.02f, 5};
    water.wvpMatrix = camera.GetGpuViewProjection();
    const uint8_t air[] = {200, 150, 80, 255};
    const auto airColor = Resources().Textures().Create(air, 1, 1);
    ASSERT_TRUE(airColor);
    const auto dark = MakeDarkLight();
    const auto window = RenderOpticalWater(camera, water, dark, false, airColor);
    ASSERT_EQ(window.size(), EXTENT * EXTENT * 4u);
    const size_t center = (EXTENT / 2 * EXTENT + EXTENT / 2) * 4u;
    for (size_t channel = 0; channel < 3; ++channel) {
        ASSERT_TRUE(std::isfinite(window[center + channel]));
        EXPECT_NEAR(window[center + channel], static_cast<float>(air[channel]) / 255.0f * 0.98f, 0.02f);
    }
    const uint8_t white[] = {255, 255, 255, 255};
    const auto whiteAir = Resources().Textures().Create(white, 1, 1);
    ASSERT_TRUE(whiteAir);
    std::array<float, 3> transmission{};
    const std::array<float, 3> cosines = {0.75f, 0.70f, 0.66f};
    camera.m_orthoHeight = 0.1f;
    for (size_t i = 0; i < cosines.size(); ++i) {
        SCOPED_TRACE(cosines[i]);
        const float sine = std::sqrt(1.0f - cosines[i] * cosines[i]);
        camera.m_position = {0, -1, -sine / cosines[i]};
        camera.LookAt({0, 0, 0});
        water.wvpMatrix = camera.GetGpuViewProjection();
        const auto critical = RenderOpticalWater(camera, water, dark, false, whiteAir);
        ASSERT_EQ(critical.size(), window.size());
        transmission[i] = critical[center];
        ASSERT_TRUE(std::isfinite(transmission[i]));
    }
    EXPECT_GT(transmission[0], transmission[1] + 0.05f);
    EXPECT_GT(transmission[1], 0.1f);
    EXPECT_LE(transmission[2], 0.001f);
    camera.m_position = {0, -6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, -math::PI * 0.5f);
    camera.m_orthoHeight = 4;
    water.wvpMatrix = camera.GetGpuViewProjection();
    water.scatteringCoefficients = {0.5f, 0.7f, 0.9f, 0};
    const auto black = RenderOpticalWater(camera, water, dark, false, BlackTexture());
    ASSERT_EQ(black.size(), window.size());
    for (uint32_t y = 48; y < 80; ++y)
        for (uint32_t x = 48; x < 80; ++x)
            for (size_t channel = 0; channel < 3; ++channel) {
                const float value = black[(y * EXTENT + x) * 4u + channel];
                ASSERT_TRUE(std::isfinite(value));
                EXPECT_LE(value, 0.001f);
            }
}

/// @brief Underwater grazing view totally reflects and rejects air color transmission.
TEST_F(WaterShaderTest, UnderwaterGrazingViewTotallyReflectsAndRejectsAirColorTransmission)
{
    renderer::Camera camera;
    camera.m_position = {0, -1, -6};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 0.5f;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.surfaceParams = {1, 1, 0.02f, 5};
    water.reflectParams.x = 1;
    water.wvpMatrix = camera.GetGpuViewProjection();
    const uint8_t red[] = {255, 0, 0, 255};
    const uint8_t blue[] = {0, 0, 255, 255};
    const auto redAir = Resources().Textures().Create(red, 1, 1);
    const auto blueAir = Resources().Textures().Create(blue, 1, 1);
    ASSERT_TRUE(redAir && blueAir);
    VisualOverrides visual;
    visual.effects.rimGlowStrength = 0;
    visual.effects.minShallowAlpha = 0;
    visual.effects.specularStrength = 0;
    visual.effects.rippleRingStrength = 0;
    visual.advanced.iblIntensity = 1;
    visual.advanced.iblDiffuseScale = 1;
    visual.advanced.iblSpecularScale = 1;
    visual.environmentGradient = true;
    const auto dark = MakeDarkLight();
    for (float horizon : {0.0f, 1.0f}) {
        SCOPED_TRACE(horizon);
        water.farOceanParams.x = horizon;
        const auto redPixels = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {},
            &dark, redAir, nullptr, nullptr, {}, {}, 0, {}, &visual);
        const auto bluePixels = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {},
            &dark, blueAir, nullptr, nullptr, {}, {}, 0, {}, &visual);
        ASSERT_EQ(redPixels.size(), EXTENT * EXTENT * 4u);
        ASSERT_EQ(bluePixels.size(), redPixels.size());
        for (uint32_t y = 48; y < 80; ++y)
            for (uint32_t x = 48; x < 80; ++x) {
                const size_t offset = (y * EXTENT + x) * 4u;
                EXPECT_GT(redPixels[offset + 3], 0.9f);
                for (size_t channel = 0; channel < 3; ++channel) {
                    ASSERT_TRUE(std::isfinite(redPixels[offset + channel]));
                    ASSERT_TRUE(std::isfinite(bluePixels[offset + channel]));
                    EXPECT_GT(redPixels[offset + channel], 0.005f);
                    EXPECT_NEAR(redPixels[offset + channel], bluePixels[offset + channel], 0.001f);
                }
            }
    }
}

/// @brief Checks horizon terrain foam favors breaking crests over the trough.
TEST_F(WaterShaderTest, HorizonTerrainFoamFavorsBreakingCrestsOverTheTrough)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1;
    water.terrainInfoParams = {1, 8, 2, 1};
    water.foamParams = {1.65f, 0.4f, 1, 0.5f};
    water.reflectParams.w = 0.45f;
    water.waveControls = {1, 0, 0, 1};
    const float waveNumber = math::TWO_PI / 8.0f;
    const float omega = std::sqrt(9.8f * waveNumber);
    water.waveDir[0] = {1, 0, 0.55f, 1};
    water.waveParams[0] = {0.45f, 8, omega, waveNumber};
    water.wavePhasePacked[0].x = math::PI * 0.5f;
    water.wvpMatrix = camera.GetGpuViewProjection();
    const uint16_t word = static_cast<uint16_t>(std::round((0.95f / 8 + 1) * 0.5f * 65535));
    const auto high = static_cast<uint8_t>(word >> 8u);
    const auto low = static_cast<uint8_t>(word);
    const auto terrain = TerrainInfoTexture({0, high, low, 1, 0, high, low, 1});
    ASSERT_TRUE(terrain);
    auto light = MakeDarkLight();
    light.ambientColor = {1, 1, 1};
    const auto crest = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, terrain, &light);
    water.timeParams.w = math::PI / omega;
    const auto trough = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, terrain, &light);
    water.foamParams.z = 0;
    const auto noFoam = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, terrain, &light);
    ASSERT_EQ(crest.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(trough.size(), crest.size());
    ASSERT_EQ(noFoam.size(), crest.size());
    const size_t center = (EXTENT / 2 * EXTENT + EXTENT / 2) * 4u;
    EXPECT_GT(crest[center], trough[center] + 0.05f);
    EXPECT_GT(trough[center], noFoam[center] + 0.02f);
    EXPECT_LE(noFoam[center], 0.001f);
}

/// @brief Horizon retreat keeps foam from past breakers with offshore whitecaps disabled.
TEST_F(WaterShaderTest, HorizonRetreatKeepsFoamFromPastBreakersWithOffshoreWhitecapsDisabled)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1;
    water.terrainInfoParams = {1, 8, 2, 1};
    water.foamParams = {1.65f, 0.4f, 1, 0.5f};
    water.reflectParams.w = 0.45f;
    water.waveControls = {1, 0, 0, 1};
    const float waveNumber = math::TWO_PI / 8.0f;
    const float omega = std::sqrt(9.8f * waveNumber);
    water.waveDir[0] = {1, 0, 0, 1};
    water.waveParams[0] = {0.45f, 8, omega, waveNumber};
    water.wavePhasePacked[0].x = math::PI * 0.5f;
    water.wvpMatrix = camera.GetGpuViewProjection();
    const uint16_t word = static_cast<uint16_t>(std::round((0.95f / 8 + 1) * 0.5f * 65535));
    const auto high = static_cast<uint8_t>(word >> 8u);
    const auto low = static_cast<uint8_t>(word);
    const auto terrain = TerrainInfoTexture({0, high, low, 1, 0, high, low, 1});
    ASSERT_TRUE(terrain);
    auto light = MakeDarkLight();
    light.ambientColor = {1, 1, 1};
    water.crestFoamParams = {0.5f, 0.2f, 0.0f, 2.0f * math::PI / omega};
    water.timeParams.w = math::PI / omega;
    const auto trailing = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, terrain, &light);
    water.crestFoamParams.w = 0.0f;
    const auto instant = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, terrain, &light);
    water.crestFoamParams.w = 0.01f;
    const auto expired = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, terrain, &light);
    ASSERT_EQ(trailing.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(instant.size(), trailing.size());
    ASSERT_EQ(expired.size(), trailing.size());
    const size_t center = (EXTENT / 2 * EXTENT + EXTENT / 2) * 4u;
    EXPECT_GT(trailing[center], instant[center] + 0.02f);
    EXPECT_NEAR(expired[center], instant[center], 0.001f);
}

/// @brief Horizon shore foam uses nearby opaque depth when terrain atlas is coarse.
TEST_F(WaterShaderTest, HorizonShoreFoamUsesNearbyOpaqueDepthWhenTerrainAtlasIsCoarse)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1;
    water.terrainInfoParams = {1, 8, 2, 1};
    water.foamParams = {0.5f, 0.35f, 1, 0.5f};
    water.worldMatrix.m[1][3] = -1.8f;
    water.wvpMatrix = camera.GetGpuViewProjection() * water.worldMatrix;
    const uint16_t word = static_cast<uint16_t>(std::round((3.0f / 8 + 1) * 0.5f * 65535));
    const auto high = static_cast<uint8_t>(word >> 8u);
    const auto low = static_cast<uint8_t>(word);
    const auto terrain = TerrainInfoTexture({0, high, low, 1, 0, high, low, 1});
    ASSERT_TRUE(terrain);
    auto light = MakeDarkLight();
    light.ambientColor = {1, 1, 1};
    const auto nearby = RenderWater(camera, water, false, true, false, nullptr, nullptr, {}, 0, terrain, &light, m_black);
    const auto background = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, terrain, &light, m_black);
    water.farOceanParams.x = 0;
    const auto finite = RenderWater(camera, water, false, true, false, nullptr, nullptr, {}, 0, terrain, &light, m_black);
    ASSERT_EQ(nearby.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(background.size(), nearby.size());
    ASSERT_EQ(finite.size(), nearby.size());
    const size_t center = (EXTENT / 2 * EXTENT + EXTENT / 2) * 4u;
    EXPECT_GT(nearby[center], 0.03f);
    EXPECT_LE(background[center], 0.001f);
    EXPECT_LE(finite[center], 0.001f);
}

/// @brief Terrain depth ignores legacy mask red while fallback still produces lit foam.
TEST_F(WaterShaderTest, TerrainDepthIgnoresLegacyMaskRedWhileFallbackStillProducesLitFoam)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.surfaceParams.x = 1;
    water.waveControls = {0, 0, 0, 1};
    water.shallowColorDepth = {0.02f, 0.05f, 0.10f, 1};
    water.deepColorDepth = {0.02f, 0.05f, 0.10f, 10};
    water.foamParams = {0.3f, 0.5f, 1, 0.5f};
    water.terrainInfoParams = {1, 8, 2, 1};
    water.wvpMatrix = camera.GetGpuViewProjection();
    const auto redZero = TerrainInfoTexture({0, 160, 0, 1, 0, 160, 0, 1});
    const auto redOne = TerrainInfoTexture({255, 160, 0, 1, 255, 160, 0, 1});
    ASSERT_TRUE(redZero && redOne);
    auto light = MakeDarkLight();
    light.ambientColor = {1, 1, 1};
    const auto fieldZero = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, redZero, &light);
    const auto fieldOne = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, redOne, &light);
    water.terrainInfoParams.x = 0;
    const auto fallbackZero = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, redZero, &light);
    const auto fallbackOne = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, redOne, &light);
    ASSERT_EQ(fieldZero.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(fieldOne.size(), fieldZero.size());
    ASSERT_EQ(fallbackZero.size(), fieldZero.size());
    ASSERT_EQ(fallbackOne.size(), fieldZero.size());
    float fieldDifference = 0;
    double fallbackBrightening = 0;
    size_t samples = 0;
    for (uint32_t y = 48; y < 80; ++y) {
        for (uint32_t x = 48; x < 80; ++x) {
            const size_t offset = (y * EXTENT + x) * 4;
            for (size_t channel = 0; channel < 3; ++channel) {
                ASSERT_TRUE(std::isfinite(fieldZero[offset + channel]));
                ASSERT_TRUE(std::isfinite(fieldOne[offset + channel]));
                ASSERT_TRUE(std::isfinite(fallbackZero[offset + channel]));
                ASSERT_TRUE(std::isfinite(fallbackOne[offset + channel]));
                fieldDifference = (std::max)(fieldDifference,
                    std::abs(fieldZero[offset + channel] - fieldOne[offset + channel]));
                fallbackBrightening += fallbackOne[offset + channel] - fallbackZero[offset + channel];
                ++samples;
            }
        }
    }
    EXPECT_LE(fieldDifference, 0.001f);
    EXPECT_GT(fallbackBrightening / static_cast<double>(samples), 0.2);
}

/// @brief Sharp SSR hit fades monotonically to environment with roughness.
TEST_F(WaterShaderTest, SharpSsrHitFadesMonotonicallyToEnvironmentWithRoughness)
{
    renderer::Camera camera;
    camera.m_position = {0, 2, -6};
    camera.LookAt({0, 0, 0});
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.surfaceParams = {1, 1, 1, 5};
    water.wvpMatrix = camera.GetGpuViewProjection();
    const renderer::Vertex depthGeometry[] = {
        {{-16, -2, -16}, {0, 1, 0}, {1, 0, 0}, {0, 0}},
        {{-16, -2, 16}, {0, 1, 0}, {1, 0, 0}, {0, 1}},
        {{16, -2, -16}, {0, 1, 0}, {1, 0, 0}, {1, 0}},
        {{16, -2, -16}, {0, 1, 0}, {1, 0, 0}, {1, 0}},
        {{-16, -2, 16}, {0, 1, 0}, {1, 0, 0}, {0, 1}},
        {{16, -2, 16}, {0, 1, 0}, {1, 0, 0}, {1, 1}},
        {{-8, 0, 2}, {0, 0, -1}, {1, 0, 0}, {0, 0}},
        {{-8, 5, 2}, {0, 0, -1}, {1, 0, 0}, {0, 1}},
        {{8, 0, 2}, {0, 0, -1}, {1, 0, 0}, {1, 0}},
        {{8, 0, 2}, {0, 0, -1}, {1, 0, 0}, {1, 0}},
        {{-8, 5, 2}, {0, 0, -1}, {1, 0, 0}, {0, 1}},
        {{8, 5, 2}, {0, 0, -1}, {1, 0, 0}, {1, 1}}
    };
    const uint8_t red[] = {255, 0, 0, 255};
    const auto sceneColor = Resources().Textures().Create(red, 1, 1);
    ASSERT_TRUE(sceneColor);
    VisualOverrides visual;
    visual.effects.rimGlowStrength = 0;
    visual.effects.minShallowAlpha = 0;
    visual.effects.specularStrength = 0;
    visual.effects.rippleRingStrength = 0;
    visual.effects.skyReflectTint[0] = 0;
    visual.effects.skyReflectTint[1] = 0;
    visual.effects.skyReflectTint[2] = 1;
    visual.advanced.ssrMaxDistance = 10;
    visual.advanced.ssrThickness = 0.08f;
    visual.advanced.ssrSteps = 32;
    visual.advanced.ssrIntensity = 1;
    visual.ssrEnabled = true;
    visual.depthVertices = Resources().Buffers().CreateVertex(depthGeometry, sizeof(depthGeometry), sizeof(renderer::Vertex));
    visual.depthVertexCount = 12;
    ASSERT_TRUE(visual.depthVertices);
    auto light = MakeDarkLight();
    light.ambientColor = {1, 1, 1};
    const auto centerMean = [](const std::vector<float>& pixels) {
        std::array<double, 3> mean{};
        for (uint32_t y = 60; y < 68; ++y)
            for (uint32_t x = 60; x < 68; ++x)
                for (size_t channel = 0; channel < 3; ++channel)
                    mean[channel] += pixels[(y * EXTENT + x) * 4 + channel] / 64.0;
        return mean;
    };
    std::array<std::array<double, 3>, 4> means{};
    const std::array<float, 4> roughnesses = {0, 0.25f, 0.6f, 1};
    for (size_t i = 0; i < roughnesses.size(); ++i) {
        SCOPED_TRACE(roughnesses[i]);
        water.detailParams.w = 1.0f - roughnesses[i];
        const auto pixels = RenderWater(camera, water, false, true, false, nullptr, nullptr, {}, 0, {},
            &light, sceneColor, nullptr, nullptr, {}, {}, 0, {}, &visual);
        ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
        means[i] = centerMean(pixels);
        for (double channel : means[i]) ASSERT_TRUE(std::isfinite(channel));
    }
    for (size_t i = 1; i < means.size(); ++i) {
        EXPECT_LT(means[i][0], means[i - 1][0] - 0.05);
        EXPECT_GT(means[i][2], means[i - 1][2] + 0.05);
    }
    visual.ssrEnabled = false;
    const auto fallback = RenderWater(camera, water, false, true, false, nullptr, nullptr, {}, 0, {},
        &light, sceneColor, nullptr, nullptr, {}, {}, 0, {}, &visual);
    ASSERT_EQ(fallback.size(), EXTENT * EXTENT * 4u);
    const auto fallbackMean = centerMean(fallback);
    for (size_t channel = 0; channel < 3; ++channel) EXPECT_NEAR(means.back()[channel], fallbackMean[channel], 0.001);
    // The red wall hit keeps the shader's valid edge-confidence fade; the blue environment remains its independent fallback.
    EXPECT_GT(means[0][0], fallbackMean[0] + 0.3);
    EXPECT_LT(means[0][2], fallbackMean[2] - 0.3);
    water.detailParams.w = 1;
    visual.ssrEnabled = true;
    visual.advanced.ssrIntensity = 0.5f;
    const auto halfIntensity = RenderWater(camera, water, false, true, false, nullptr, nullptr, {}, 0, {},
        &light, sceneColor, nullptr, nullptr, {}, {}, 0, {}, &visual);
    ASSERT_EQ(halfIntensity.size(), EXTENT * EXTENT * 4u);
    const auto halfMean = centerMean(halfIntensity);
    for (size_t channel = 0; channel < 3; ++channel)
        EXPECT_NEAR(halfMean[channel], (means[0][channel] + fallbackMean[channel]) * 0.5, 0.001);
}

/// @brief Detail nyquist cutoff is continuous and filtered slopes still broaden sunlight.
TEST_F(WaterShaderTest, DetailNyquistCutoffIsContinuousAndFilteredSlopesStillBroadenSunlight)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.surfaceParams.z = 0.02f;
    water.normalParams.w = 1;
    // Moderate baseline roughness keeps the center-lobe comparison outside the shared BRDF's tiny-denominator floor.
    water.detailParams = {8, 0, 1, 0.75f};
    VisualOverrides visual;
    visual.effects.rimGlowStrength = 0;
    visual.effects.minShallowAlpha = 0;
    visual.effects.specularStrength = 1;
    visual.effects.rippleRingStrength = 0;
    auto sunlight = MakeDarkLight();
    sunlight.lightDir = {0, -1, 0};
    sunlight.lightColor = {1, 1, 1};
    sunlight.lightIntensity = 1;
    const uint8_t gradient[] = {255, 128, 128, 255};
    const auto detailNoise = Resources().Textures().Create(gradient, 1, 1);
    ASSERT_TRUE(detailNoise);
    std::array<double, 3> means{};
    const auto centerMean = [](const std::vector<float>& pixels) {
        double sum = 0;
        for (uint32_t y = 48; y < 80; ++y)
            for (uint32_t x = 48; x < 80; ++x)
                sum += pixels[(y * EXTENT + x) * 4];
        return sum / 1024.0;
    };
    const std::array<float, 3> heights = {7.999f, 8, 8.001f};
    for (size_t i = 0; i < heights.size(); ++i) {
        camera.m_orthoHeight = heights[i];
        water.wvpMatrix = camera.GetGpuViewProjection();
        const auto pixels = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {},
            &sunlight, {}, nullptr, nullptr, {}, {}, 0, detailNoise, &visual);
        ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
        means[i] = centerMean(pixels);
        ASSERT_TRUE(std::isfinite(means[i]));
        EXPECT_GT(means[i], 0.0001);
    }
    EXPECT_NEAR(means[0], means[1], 0.001);
    EXPECT_NEAR(means[1], means[2], 0.001);
    water.detailParams.z = 0;
    const auto unfiltered = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {},
        &sunlight, {}, nullptr, nullptr, {}, {}, 0, detailNoise, &visual);
    ASSERT_EQ(unfiltered.size(), EXTENT * EXTENT * 4u);
    const double smoothMean = centerMean(unfiltered);
    ASSERT_TRUE(std::isfinite(smoothMean));
    EXPECT_GT(smoothMean, means[2] * 2.0);
    sunlight.lightDir = {-0.6f, -0.8f, 0};
    const auto smoothOffAxis = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {},
        &sunlight, {}, nullptr, nullptr, {}, {}, 0, detailNoise, &visual);
    water.detailParams.z = 1;
    const auto filteredOffAxis = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {},
        &sunlight, {}, nullptr, nullptr, {}, {}, 0, detailNoise, &visual);
    ASSERT_EQ(smoothOffAxis.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(filteredOffAxis.size(), smoothOffAxis.size());
    const double smoothTail = centerMean(smoothOffAxis);
    const double filteredTail = centerMean(filteredOffAxis);
    ASSERT_TRUE(std::isfinite(smoothTail));
    ASSERT_TRUE(std::isfinite(filteredTail));
    EXPECT_GT(filteredTail, smoothTail + 0.001);
}

/// @brief Wave slope remains continuous across fine and coarse patch boundaries.
TEST_F(WaterShaderTest, WaveSlopeRemainsContinuousAcrossFineAndCoarsePatchBoundaries)
{
    renderer::Camera camera;
    camera.m_position = {0, 8, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = WATER_Z;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.wvpMatrix = camera.GetGpuViewProjection();
    water.patchRect = {0, 0, 1, 1};
    water.patchCellSize = {WATER_X / CELLS_X, WATER_Z / CELLS_Z, 1, CELLS_X};
    for (auto& edge : water.patchEdgeCellSize) edge = {8, 8, 0, 0};
    for (auto& corner : water.patchCornerCellSize) corner = {8, 8, 0, 0};
    constexpr float amplitude = 0.025f;
    constexpr float wavelength = 8;
    constexpr float waveNumber = math::TWO_PI / wavelength;
    testkit::TempDir temporary("water_wave_lod_slope");
    ASSERT_TRUE(temporary.IsValid());
    const auto sourceRoot = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
    const auto copiedRoot = temporary.File("Assets/Shaders");
    std::error_code error;
    std::filesystem::create_directories(copiedRoot, error);
    ASSERT_FALSE(error);
    // Runtime include discovery requires an asset root; all production includes remain unchanged in the temporary copy.
    for (const auto* directory : {"Common", "Platform", "Rendering", "Water"}) {
        std::filesystem::copy(sourceRoot / directory, copiedRoot / directory,
            std::filesystem::copy_options::recursive, error);
        ASSERT_FALSE(error);
    }
    const auto probe = copiedRoot / "WaterWaveLodSlope.hlsl";
    std::filesystem::copy_file(sourceRoot.parent_path().parent_path()
        / "Projects/Tests/Graphics/Fixtures/WaterWaveLodSlope.hlsl", probe, error);
    ASSERT_FALSE(error);
    const auto shader = Resources().Shaders().Load(probe.generic_string());
    ASSERT_TRUE(shader);

    // Check ungrouped and obliquely grouped waves across the coarse Z edge.
    for (uint32_t waveIndex : {0u, 7u, 15u}) {
        SCOPED_TRACE(waveIndex);
        for (auto& direction : water.waveDir) direction = {};
        const float grouping = waveIndex == 0 ? 0.0f : 0.85f;
        const float groupK = waveNumber * (0.09f + 0.035f * static_cast<float>(waveIndex & 3u));
        const float groupRotation = (waveIndex & 1u) != 0 ? -0.55f : 0.55f;
        const float groupDirectionX = std::cos(groupRotation);
        const float groupDirectionZ = std::sin(groupRotation);
        water.reflectParams.y = grouping;
        water.waveControls = {static_cast<float>(waveIndex + 1), 0, 0, 1};
        water.waveDir[waveIndex] = {1, 0, 0, 1};
        water.waveParams[waveIndex] = {amplitude, wavelength, 0, waveNumber};
        const auto pixels = RenderWater(camera, water, false, false, true, nullptr, nullptr, {}, 0, {},
            nullptr, {}, nullptr, nullptr, {}, {}, 0, {}, nullptr, false, shader);
        ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
        float maximumError = 0;
        size_t samples = 0;
        for (uint32_t y = 1; y < EXTENT - 1; ++y) {
            for (uint32_t x = 16; x < EXTENT - 16; ++x) {
                const size_t pixel = (static_cast<size_t>(y) * EXTENT + x) * 4u;
                if (pixels[pixel + 3] < 0.5f) {
                    continue;
                }
                const float baseX = pixels[pixel + 1];
                const float baseZ = pixels[pixel + 2];
                const float phase = waveNumber * baseX;
                const float groupPhase = groupK * (groupDirectionX * baseX + groupDirectionZ * baseZ);
                const float envelope = 1.0f + grouping * std::sin(groupPhase);
                const float envelopeSlope = grouping * groupK * groupDirectionX * std::cos(groupPhase);
                const float expected = amplitude * (waveNumber * std::cos(phase) * envelope
                    + std::sin(phase) * envelopeSlope);
                ASSERT_TRUE(std::isfinite(pixels[pixel]));
                maximumError = (std::max)(maximumError, std::abs(pixels[pixel] - expected));
                ++samples;
            }
        }
        EXPECT_GT(samples, 10000u);
        // Allow finite-grid normal interpolation and pixel filtering; the prior boundary calculation exceeds 36% of peak slope.
        RecordProperty("maximumRelativeSlopeError", std::to_string(maximumError / (amplitude * waveNumber)));
        EXPECT_LT(maximumError, amplitude * waveNumber * 0.06f);
    }
}

/// @brief Ocean optics comparison produces controlled high resolution captures.
TEST_F(WaterShaderTest, OceanOpticsComparisonProducesControlledHighResolutionCaptures)
{
    constexpr uint32_t visualExtent = 512;
    constexpr uint32_t visualCells = 128;
    ASSERT_TRUE(SetVisualExtent(visualExtent));
    const auto grid = CreateVisualWaterGrid(visualCells);
    ASSERT_TRUE(grid.vertices && grid.indices);
    const auto noise = renderer::GetWaterDetailNoise(Resources());
    ASSERT_TRUE(noise.texture);
    renderer::Camera camera;
    camera.m_position = {0, 12, -35};
    camera.LookAt({0, 0, 6});
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 300;
    auto water = MakeWater();
    water.worldMatrix.m[0][0] = 10;
    water.worldMatrix.m[2][2] = 80.0f / WATER_Z;
    water.normalParams = {80, 80, noise.derivativeScale, 1};
    water.timeParams = {80.0f / visualCells, 80.0f / visualCells, noise.invTileCells, 1.35f};
    water.shallowColorDepth = {0.035f, 0.38f, 0.32f, 3.17f};
    water.deepColorDepth = {0.014f, 0.078f, 0.092f, 8};
    water.surfaceParams = {0.9f, 1, 0.02f, 5};
    water.detailParams = {0.37f, 0.6f, 1, 0.94f};
    water.flowParams = {1, 0, 2, 0.5f};
    water.refractionFlowParams = {0.02f, 0.69f, 0.01f, 0.01f};
    water.foamParams = {1.48f, 0.5f, 0.55f, 0.55f};
    water.crestFoamParams = {0.25f, 0.15f, 0.9f, 1.2f};
    water.sssParams = {0.045f, 0.34f, 0.25f, 0.4f};
    water.reflectParams = {1, 0, 0, 0};
    water.waveControls = {4, 0, 0, 1};
    const std::array<float, 4> amplitudes = {4.47f, 6, 5.36f, 2.28f};
    const std::array<float, 4> wavelengths = {14, 80, 9, 18};
    water.waveDir[0] = {0.27f, 0.10f, 0.4f, 1};
    water.waveDir[1] = {-0.13f, 0.45f, 0.12f, 1};
    water.waveDir[2] = {0.29f, -0.70f, 0.25f, 1};
    water.waveDir[3] = {-0.66f, 0.27f, 0.2f, 1};
    float waveHeightSum = 0;
    for (size_t i = 0; i < wavelengths.size(); ++i) {
        const float waveNumber = math::TWO_PI / wavelengths[i];
        const float amplitude = amplitudes[i] * 0.11f;
        const float directionLength = std::sqrt(water.waveDir[i].x * water.waveDir[i].x
            + water.waveDir[i].y * water.waveDir[i].y);
        water.waveDir[i].x /= directionLength;
        water.waveDir[i].y /= directionLength;
        water.waveParams[i] = {amplitude, wavelengths[i], std::sqrt(9.8f * waveNumber), waveNumber};
        waveHeightSum += amplitude;
    }
    water.reflectParams.w = waveHeightSum;
    water.wvpMatrix = camera.GetGpuViewProjection() * water.worldMatrix;
    auto light = MakeDarkLight();
    light.lightDir = math::Vector3{0.2f, -0.75f, 0.6f}.Normalized();
    light.lightColor = {1, 0.96f, 0.88f};
    light.lightIntensity = 1;
    light.skyDimmer = 1;
    light.ambientColor = {0.10f, 0.18f, 0.28f};
    VisualOverrides visual;
    visual.effects.rimGlowStrength = 0.06f;
    visual.effects.minShallowAlpha = 0.48f;
    visual.effects.specularStrength = 0.9f;
    visual.effects.skyReflectTint[0] = 0;
    visual.effects.skyReflectTint[1] = 0.348f;
    visual.effects.skyReflectTint[2] = 0.511f;
    visual.effects.rippleRingStrength = 0;
    visual.advanced.iblIntensity = 1;
    visual.advanced.iblDiffuseScale = 1;
    visual.advanced.iblSpecularScale = 1;
    visual.environmentGradient = true;
    visual.background = {0.18f, 0.30f, 0.48f, 1};
    // Same candidate shader, geometry, sky, sunlight and fixed time compare the prior legacy optical preset with the coefficient preset.
    const auto legacy = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {},
        &light, {}, nullptr, nullptr, grid.vertices, grid.indices, grid.indexCount, noise.texture, &visual);
    ASSERT_EQ(legacy.size(), visualExtent * visualExtent * 4u);
    ASSERT_TRUE(SaveVisualImage("LegacyOcean.png"));
    water.opticalParams = {1, 0.45f, 0, 0};
    water.absorptionCoefficients = {0.18f, 0.055f, 0.025f, 0};
    water.scatteringCoefficients = {0.009f, 0.025f, 0.04f, 0};
    water.detailParams.z = 0.65f;
    water.detailParams.w = 0.90f;
    water.crestFoamParams = {0.5f, 0.2f, 0.6f, 1.2f};
    water.foamColorRoughness.w = 0.78f;
    const auto coefficient = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {},
        &light, {}, nullptr, nullptr, grid.vertices, grid.indices, grid.indexCount, noise.texture, &visual);
    ASSERT_EQ(coefficient.size(), legacy.size());
    ASSERT_TRUE(SaveVisualImage("CoefficientOcean.png"));
    double difference = 0;
    double luminance = 0;
    size_t changed = 0;
    for (size_t pixel = 0; pixel < visualExtent * visualExtent; ++pixel) {
        float pixelDifference = 0;
        for (size_t channel = 0; channel < 3; ++channel) {
            const size_t offset = pixel * 4 + channel;
            ASSERT_TRUE(std::isfinite(legacy[offset]));
            ASSERT_TRUE(std::isfinite(coefficient[offset]));
            ASSERT_GE(coefficient[offset], 0);
            const float delta = std::abs(coefficient[offset] - legacy[offset]);
            difference += delta;
            luminance += coefficient[offset];
            pixelDifference = (std::max)(pixelDifference, delta);
        }
        changed += pixelDifference > 0.01f;
    }
    EXPECT_GT(changed, visualExtent * visualExtent / 20u);
    EXPECT_GT(difference / (visualExtent * visualExtent * 3u), 0.005);
    EXPECT_GT(luminance / (visualExtent * visualExtent * 3u), 0.005);
}

/// @brief Shallow terrain depth fades wave geometry and preserves dry missing and clipped semantics.
TEST_F(WaterShaderTest, ShallowTerrainDepthFadesWaveGeometryAndPreservesDryMissingAndClippedSemantics)
{
    renderer::Camera camera;
    camera.m_position = {0, 2, -6};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.waveControls = {1, 0, 0, 1};
    water.waveShapeParams.x = 0;
    water.reflectParams.y = 0;
    water.waveDir[0] = {1, 0, 0.7f, 1};
    const float waveNumber = math::TWO_PI / 4.0f;
    water.waveParams[0] = {0.8f, 4.0f, std::sqrt(9.8f * waveNumber), waveNumber};
    water.wavePhasePacked[0].x = math::PI * 0.5f;
    water.wvpMatrix = camera.GetGpuViewProjection();

    const auto noBottom = TerrainInfoTexture({0, 128, 0, 0, 0, 128, 0, 0});
    const auto dryBottom = TerrainInfoTexture({0, 128, 0, 3, 0, 128, 0, 3});
    const auto clippedDeepBottom = TerrainInfoTexture({0, 255, 255, 5, 0, 255, 255, 5});
    const auto partialDepth = TerrainInfoTexture({0, 134, 102, 1, 0, 134, 102, 1});
    ASSERT_TRUE(noBottom && dryBottom && clippedDeepBottom && partialDepth);

    const auto legacyWater = RenderWater(camera, water, true, false);
    auto flatWater = water;
    flatWater.waveControls.x = 0;
    const auto flat = RenderWater(camera, flatWater, true, false);
    auto fieldWater = water;
    fieldWater.terrainInfoParams = {1, 10, 2, 1};
    fieldWater.waveDepthParams = {2, 1, 0, 0};
    const auto missingField = RenderWater(camera, fieldWater, true, false,
        false, nullptr, nullptr, {}, 0, noBottom);
    const auto dryField = RenderWater(camera, fieldWater, true, false,
        false, nullptr, nullptr, {}, 0, dryBottom);
    const auto clippedField = RenderWater(camera, fieldWater, true, false,
        false, nullptr, nullptr, {}, 0, clippedDeepBottom);
    const auto partialField = RenderWater(camera, fieldWater, true, false,
        false, nullptr, nullptr, {}, 0, partialDepth);
    ASSERT_EQ(legacyWater.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(flat.size(), legacyWater.size());
    ASSERT_EQ(missingField.size(), legacyWater.size());
    ASSERT_EQ(dryField.size(), legacyWater.size());
    ASSERT_EQ(clippedField.size(), legacyWater.size());
    ASSERT_EQ(partialField.size(), legacyWater.size());

    const auto coverageDifference = [](const std::vector<float>& first, const std::vector<float>& second) {
        size_t different = 0;
        for (size_t pixel = 0; pixel < EXTENT * EXTENT; ++pixel)
            different += (first[pixel * 4] > 0.5f) != (second[pixel * 4] > 0.5f);
        return different;
    };
    const size_t waveCoverage = coverageDifference(legacyWater, flat);
    const size_t partialFromFlat = coverageDifference(partialField, flat);
    EXPECT_GT(waveCoverage, 100u);
    EXPECT_EQ(coverageDifference(missingField, legacyWater), 0u);
    EXPECT_EQ(coverageDifference(clippedField, legacyWater), 0u);
    EXPECT_EQ(coverageDifference(dryField, flat), 0u);
    EXPECT_GT(partialFromFlat, 10u);
    EXPECT_LT(partialFromFlat, waveCoverage);
    EXPECT_GT(coverageDifference(partialField, legacyWater), 10u);
}

/// @brief Checks mixed patch morph changes wave coverage and keeps color and selection aligned.
TEST_F(WaterShaderTest, MixedPatchMorphChangesWaveCoverageAndKeepsColorAndSelectionAligned)
{
    constexpr uint32_t cells = 4;
    ASSERT_TRUE(PrepareSharedGrid(cells));
    renderer::Camera camera;
    // Morph-expanded bounds include the entire interior camera; an exterior corner view exercises dense near and coarse far leaves.
    camera.m_position = {-4.5f, 1.8f, -3.5f};
    camera.LookAt({0, 0, 0});
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 9;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;

    renderer::SurfacePatchSurface surface;
    surface.localMin = {-WATER_X * 0.5f, -WATER_Z * 0.5f};
    surface.localMax = {WATER_X * 0.5f, WATER_Z * 0.5f};
    surface.minHeight = -0.6f;
    surface.maxHeight = 0.6f;
    surface.horizontalDisplacement = 0.5f;
    renderer::SurfacePatchLodSettings settings;
    settings.cellsPerPatch = cells;
    settings.maxDepth = 4;
    settings.maxPatches = 256;
    settings.morphEnabled = true;
    settings.morphTransitionWidth = 0.25f;
    settings.targetCellPixels = 24;
    settings.nearDistance = 1.2f;
    settings.nearCellSize = 0.125f;
    renderer::SurfacePatchView view;
    view.cameraPosition = camera.m_position;
    view.cameraForward = camera.GetForward();
    view.projectionScalePixels = static_cast<float>(EXTENT) / camera.m_orthoHeight;
    view.minProjectionDistance = camera.m_near;
    view.orthographic = true;
    renderer::SurfacePatchSelection patches;
    ASSERT_TRUE(renderer::SelectSurfacePatches(surface, settings, view, patches));
    ASSERT_GT(patches.patches.size(), 1u);
    uint32_t minimumDepth = settings.maxDepth;
    uint32_t maximumDepth = 0;
    for (const auto& patch : patches.patches) {
        minimumDepth = (std::min)(minimumDepth, patch.depth);
        maximumDepth = (std::max)(maximumDepth, patch.depth);
    }
    ASSERT_LT(minimumDepth, maximumDepth);

    auto water = MakeWater();
    water.waveControls = {1, 0, 0, 1};
    water.waveShapeParams.x = 0;
    water.waveDir[0] = {0.8f, 0.6f, 0.45f, 1};
    const float waveNumber = math::TWO_PI / 1.1f;
    water.waveParams[0] = {0.55f, 1.1f, std::sqrt(9.8f * waveNumber), waveNumber};
    water.wavePhasePacked[0].x = 0.37f;
    water.worldMatrix = surface.worldMatrix;
    water.normalParams.y = WATER_Z;
    water.wvpMatrix = camera.GetGpuViewProjection() * water.worldMatrix;
    auto unmorphedSettings = settings;
    unmorphedSettings.morphEnabled = false;

    const auto unmorphed = RenderWater(camera, water, true, false, false, &patches, nullptr, {}, 0, {}, nullptr, {},
        &unmorphedSettings, &view);
    const auto color = RenderWater(camera, water, false, false, false, &patches, nullptr, {}, 0, {}, nullptr, {},
        &settings, &view);
    const auto selection = RenderWater(camera, water, true, false, false, &patches, nullptr, {}, 0, {}, nullptr, {},
        &settings, &view);
    ASSERT_EQ(color.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(selection.size(), color.size());
    ASSERT_EQ(unmorphed.size(), color.size());
    size_t visible = 0;
    size_t colorSelectionMismatches = 0;
    size_t morphCoverageChanges = 0;
    for (size_t pixel = 0; pixel < EXTENT * EXTENT; ++pixel) {
        const size_t offset = pixel * 4;
        ASSERT_TRUE(std::isfinite(color[offset]));
        ASSERT_TRUE(std::isfinite(selection[offset]));
        ASSERT_TRUE(std::isfinite(unmorphed[offset]));
        const bool colorCovered = color[offset] > 0.5f;
        const bool selected = selection[offset] > 0.5f;
        visible += selected;
        colorSelectionMismatches += selected != colorCovered;
        morphCoverageChanges += selected != (unmorphed[offset] > 0.5f);
    }
    EXPECT_GT(visible, 1000u);
    EXPECT_LT(visible, EXTENT * EXTENT - 1000u);
    EXPECT_EQ(colorSelectionMismatches, 0u);
    EXPECT_GT(morphCoverageChanges, 8u);
}

/// @brief Spline triangle keeps its authored footprint in color and selection.
TEST_F(WaterShaderTest, SplineTriangleKeepsItsAuthoredFootprintInColorAndSelection)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeWater();
    water.surfaceParams = {1, 0, 0, 5};
    water.waveControls = {0, 0, 0, 1};
    water.normalParams = {8, 8, 1, 0};
    water.wvpMatrix = camera.GetGpuViewProjection();
    // Spline vertices bypass these rectangle-only paths even when their authored settings are enabled.
    water.gridParams = {1, 0.25f, 8, 8};
    water.patchRect = {0.25f, 0.25f, 0.75f, 0.75f};
    water.patchCellSize = {0.5f, 0.5f, 1, 4};
    water.patchMorphParams = {1, 0.25f, 4, 3};
    const auto buffers = CreateSplineTriangle(4.0f, {});
    ASSERT_TRUE(buffers.first && buffers.second);

    const auto color = RenderSplineTriangle(camera, water, false, false, buffers.first, buffers.second);
    const auto selection = RenderSplineTriangle(camera, water, true, false, buffers.first, buffers.second);
    ASSERT_EQ(color.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(selection.size(), color.size());
    size_t visible = 0;
    size_t colorSelectionMismatches = 0;
    for (size_t pixel = 0; pixel < EXTENT * EXTENT; ++pixel) {
        const size_t offset = pixel * 4;
        ASSERT_TRUE(std::isfinite(color[offset]));
        ASSERT_TRUE(std::isfinite(selection[offset]));
        const bool selected = selection[offset] > 0.5f;
        visible += selected;
        colorSelectionMismatches += selected != (color[offset] > 0.5f);
    }
    EXPECT_GT(visible, 1000u);
    EXPECT_LT(visible, EXTENT * EXTENT - 1000u);
    EXPECT_EQ(colorSelectionMismatches, 0u);
    Resources().Release(buffers.first);
    Resources().Release(buffers.second);
}

/// @brief 波の傾きと川底方向の基準勾配を合成した法線へ、鏡面反射の中心が向く。
TEST_F(WaterShaderTest, SplineSunReflectionRetainsBaseSlopeAndVertexWaveDerivatives)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    const auto mesh = CreateSplineTriangle(5.0f, {});
    ASSERT_TRUE(mesh.first && mesh.second);
    constexpr float WAVELENGTH = 4.0f;
    constexpr float WAVE_NUMBER = math::TWO_PI / WAVELENGTH;
    constexpr float AMPLITUDE = 0.18f;
    constexpr float STEEPNESS = 0.65f;
    constexpr float PHASE = 0.6f;
    constexpr float SLOPE_X = 0.6f / 8.0f;
    constexpr float SLOPE_Z = 0.7f / 8.0f;
    const float derivativeX = 1.0f - STEEPNESS * AMPLITUDE * WAVE_NUMBER * std::sin(PHASE);
    const float derivativeY = AMPLITUDE * WAVE_NUMBER * std::cos(PHASE);
    const auto reflectionNormal = [](float slopeX, float slopeZ) {
        return math::Vector3{-slopeX, 1, -slopeZ}.Normalized();
    };
    const auto restNormal = reflectionNormal(SLOPE_X, SLOPE_Z);
    const auto waveNormal = reflectionNormal((SLOPE_X + derivativeY) / derivativeX, SLOPE_Z);
    const auto waveOnlyNormal = reflectionNormal(derivativeY / derivativeX, 0);
    auto water = MakeOpticalWater();
    water.wvpMatrix = camera.GetGpuViewProjection();
    water.surfaceParams.z = 0.02f;
    water.detailParams.w = 0.8f;
    water.waveDir[0] = {1, 0, STEEPNESS, 1};
    water.waveParams[0] = {AMPLITUDE, WAVELENGTH, std::sqrt(9.81f * WAVE_NUMBER), WAVE_NUMBER};
    water.wavePhasePacked[0].x = PHASE;
    auto light = MakeDarkLight();
    light.lightColor = {1, 1, 1};
    light.lightIntensity = 1;
    VisualOverrides visual;
    visual.effects.specularStrength = 1;
    const auto render = [&](bool wave, const math::Vector3& normal) {
        water.waveControls.x = wave ? 1.0f : 0.0f;
        light.lightDir = math::Vector3::UP - normal * (2.0f * normal.y);
        return RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {}, &light, m_black,
            nullptr, nullptr, mesh.first, mesh.second, 3, {}, &visual);
    };
    const auto rest = render(false, restNormal);
    const auto aligned = render(true, waveNormal);
    const auto triangleOnly = render(true, restNormal);
    const auto waveOnly = render(true, waveOnlyNormal);
    ASSERT_EQ(rest.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(aligned.size(), rest.size());
    ASSERT_EQ(triangleOnly.size(), rest.size());
    ASSERT_EQ(waveOnly.size(), rest.size());
    const size_t center = (static_cast<size_t>(EXTENT / 2) * EXTENT + EXTENT / 2) * 4;
    EXPECT_GT(rest[center], 0.01f);
    EXPECT_GT(aligned[center], rest[center] * 0.60f);
    EXPECT_GT(aligned[center], 3.0f * triangleOnly[center]);
    EXPECT_GT(aligned[center], 2.0f * waveOnly[center]);
    Resources().Release(mesh.first);
    Resources().Release(mesh.second);
}

/// @brief 流れに沿う細長い筋は、太陽の反射を流れと直交する方向に広げる。
TEST_F(WaterShaderTest, SplineSunGlintWidensAcrossTheCurrent)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    const auto along = CreateSplineTriangle(5.0f, {2.2f, 0}, {});
    const auto across = CreateSplineTriangle(5.0f, {0, 2.2f}, {});
    const auto still = CreateSplineTriangle(5.0f, {}, {});
    ASSERT_TRUE(along.first && along.second && across.first && across.second && still.first && still.second);
    auto water = MakeOpticalWater();
    water.wvpMatrix = camera.GetGpuViewProjection();
    water.surfaceParams.z = 0.02f;
    water.normalParams.z = 0.0f;
    water.normalParams.w = 1.0f;
    // 細波の傾きと高さをゼロにし、筋による粗さの補正を除いた同じ粗さで反射幅を測る。
    water.detailParams = {0.08f, 0, 1, 0.75f};
    auto light = MakeDarkLight();
    light.lightDir = math::Vector3{-0.25f, -0.968246f, 0}.Normalized();
    light.lightColor = {1, 1, 1};
    light.lightIntensity = 1;
    VisualOverrides visual;
    visual.effects.specularStrength = 1;
    const auto render = [&](const auto& mesh) {
        return RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {}, &light, m_black,
            nullptr, nullptr, mesh.first, mesh.second, 3, m_black, &visual);
    };
    const auto narrow = render(along);
    const auto wide = render(across);
    const auto isotropic = render(still);
    ASSERT_EQ(narrow.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(wide.size(), narrow.size());
    ASSERT_EQ(isotropic.size(), narrow.size());
    const size_t center = (static_cast<size_t>(EXTENT / 2) * EXTENT + EXTENT / 2) * 4;
    EXPECT_GT(isotropic[center], 1.3f * narrow[center]);
    EXPECT_GT(wide[center], 1.3f * isotropic[center]);

    // 法線方向の反射では流れによる異方性がピークを変えないことを確認する。
    light.lightDir = {0, -1, 0};
    water.detailParams.x = 0.01f;
    water.detailParams.w = 0.96f;
    const auto calmPeak = render(still);
    const auto movingPeak = render(along);
    ASSERT_EQ(calmPeak.size(), narrow.size());
    ASSERT_EQ(movingPeak.size(), narrow.size());
    EXPECT_GT(calmPeak[center], 0.001f);
    EXPECT_NEAR(movingPeak[center], calmPeak[center], 0.02f * calmPeak[center]);

    for (const auto& mesh : {along, across, still}) {
        Resources().Release(mesh.first);
        Resources().Release(mesh.second);
    }
}

/// @brief Checks spline depth caps optical path and authored flow advects surface detail.
TEST_F(WaterShaderTest, SplineDepthCapsOpticalPathAndAuthoredFlowAdvectsSurfaceDetail)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;

    auto opticalWater = MakeOpticalWater();
    opticalWater.deepColorDepth.w = 10;
    opticalWater.absorptionCoefficients = {0.2f, 0.4f, 0.6f, 0};
    const float absorption[3] = {0.2f, 0.4f, 0.6f};
    opticalWater.wvpMatrix = camera.GetGpuViewProjection();
    const auto shallowMesh = CreateSplineTriangle(1.0f, {});
    const auto deepMesh = CreateSplineTriangle(5.0f, {});
    ASSERT_TRUE(shallowMesh.first && shallowMesh.second && deepMesh.first && deepMesh.second);
    const auto darkLight = MakeDarkLight();
    const auto shallow = RenderWater(camera, opticalWater, false, false, false, nullptr, nullptr, {}, 0, {},
        &darkLight, {}, nullptr, nullptr, shallowMesh.first, shallowMesh.second, 3);
    const auto deep = RenderWater(camera, opticalWater, false, false, false, nullptr, nullptr, {}, 0, {},
        &darkLight, {}, nullptr, nullptr, deepMesh.first, deepMesh.second, 3);
    ASSERT_EQ(shallow.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(deep.size(), shallow.size());
    const size_t center = (static_cast<size_t>(EXTENT / 2) * EXTENT + EXTENT / 2) * 4;
    for (size_t channel = 0; channel < 3; ++channel) {
        EXPECT_NEAR(shallow[center + channel], std::exp(-absorption[channel]), 0.02f);
        EXPECT_NEAR(deep[center + channel], std::exp(-5.0f * absorption[channel]), 0.02f);
        EXPECT_LT(deep[center + channel], shallow[center + channel]);
    }

    auto flowWater = MakeOpticalWater();
    flowWater.surfaceParams = {1, 1, 0.04f, 1};
    flowWater.normalParams = {8, 8, 1, 1};
    flowWater.detailParams = {0.5f, 0, 2, 1};
    flowWater.deepColorDepth.w = 10;
    const auto flowMesh = CreateSplineTriangle(5.0f, {2.0f, 0.0f});
    const auto detailNoise = MakeWaterDetailTexture();
    ASSERT_TRUE(flowMesh.first && flowMesh.second && detailNoise);
    flowWater.timeParams.w = 0;
    flowWater.wvpMatrix = camera.GetGpuViewProjection();
    const auto still = RenderSplineTriangle(camera, flowWater, false, true,
        flowMesh.first, flowMesh.second, detailNoise);
    flowWater.timeParams.w = 1.25f;
    const auto advected = RenderSplineTriangle(camera, flowWater, false, true,
        flowMesh.first, flowMesh.second, detailNoise);
    ASSERT_EQ(advected.size(), still.size());
    float maximumDifference = 0;
    for (uint32_t y = 32; y < 96; ++y) {
        for (uint32_t x = 32; x < 96; ++x) {
            const size_t offset = (static_cast<size_t>(y) * EXTENT + x) * 4;
            for (size_t channel = 0; channel < 3; ++channel) {
                ASSERT_TRUE(std::isfinite(still[offset + channel]));
                ASSERT_TRUE(std::isfinite(advected[offset + channel]));
                maximumDifference = (std::max)(maximumDifference,
                    std::abs(still[offset + channel] - advected[offset + channel]));
            }
        }
    }
    EXPECT_GT(maximumDifference, 0.01f);
    Resources().Release(shallowMesh.first);
    Resources().Release(shallowMesh.second);
    Resources().Release(deepMesh.first);
    Resources().Release(deepMesh.second);
    Resources().Release(flowMesh.first);
    Resources().Release(flowMesh.second);
    Resources().Release(detailNoise);
}
/// @brief 流速から求めた世界座標の移動を各オクターブの回転前に適用する。
TEST_F(WaterShaderTest, SplineDetailTravelsAtTheAuthoredWorldVelocityBeforeOctaveRotation)
{
    testkit::TempDir temporary("water_detail_flow");
    ASSERT_TRUE(temporary.IsValid());
    const auto sourceRoot = std::filesystem::path(FBZZ_GRAPHICS_SHADER_ROOT);
    const auto copiedRoot = temporary.File("Assets/Shaders");
    std::error_code error;
    std::filesystem::create_directories(copiedRoot, error);
    ASSERT_FALSE(error) << error.message();
    for (const auto* directory : {"Common", "Platform", "Rendering", "Water"}) {
        std::filesystem::copy(sourceRoot / directory, copiedRoot / directory,
            std::filesystem::copy_options::recursive, error);
        ASSERT_FALSE(error) << error.message();
    }
    const auto probe = copiedRoot / "WaterSurfaceSyncRaster.hlsl";
    std::filesystem::copy_file(sourceRoot.parent_path().parent_path()
        / "Projects/Tests/Graphics/Fixtures/WaterSurfaceSyncRaster.hlsl", probe, error);
    ASSERT_FALSE(error) << error.message();
    auto& resources = Resources();
    const auto shader = resources.Shaders().Load(probe.generic_string());
    const auto optionsBuffer = resources.Buffers().CreateConstant(sizeof(math::Vector4));
    const auto noise = MakeWaterDetailTexture();
    ASSERT_TRUE(shader && optionsBuffer && noise);

    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;
    auto water = MakeOpticalWater();
    water.normalParams = {8, 8, 1, 1};
    water.detailParams = {0.5f, 0, 2, 1};
    water.flowParams.z = 2.0f;
    water.wvpMatrix = camera.GetGpuViewProjection();

    struct SamplePhase {
        float time; ///< シェーダーへ渡す経過時間 [s]。
        float firstTravel; ///< 1 番目の標本位置へ世界流速を掛ける時間差 [s]。
        float secondTravel; ///< 2 番目の標本位置へ世界流速を掛ける時間差 [s]。
        float firstWeight; ///< 1 番目の標本の滑らかな混合重み [0,1]。
    };
    // 1.6 s 周期から、折り返し前後の非対称な組を選ぶ。時間差と重みは参照側で指定する。
    constexpr SamplePhase PHASES[]{{0.20f, 0.60f, -0.20f, 0.15625f},
                                   {1.10f, -0.30f, 0.50f, 0.68359375f}};
    constexpr float ADVECT = 1.0f;
    constexpr float NO_ADVECTION = 2.0f;
    constexpr float TOLERANCE = 0.005f;
    for (const auto velocity : std::array<math::Vector2, 2>{{{2.0f, 0.0f}, {0.0f, -2.0f}}}) {
        SCOPED_TRACE(velocity.x);
        SCOPED_TRACE(velocity.y);
        const auto mesh = CreateSplineTriangle(5.0f, velocity, {});
        ASSERT_TRUE(mesh.first && mesh.second);
        const auto capture = [&](float mode, math::Vector2 offset) {
            const math::Vector4 options{0, mode, offset.x, offset.y};
            resources.Update(optionsBuffer, &options, sizeof(options));
            return RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, {}, nullptr, {},
                nullptr, nullptr, mesh.first, mesh.second, 3, noise, nullptr, false, shader, false, false, optionsBuffer);
        };
        water.timeParams.w = 0.0f;
        const auto stationary = capture(NO_ADVECTION, {});
        ASSERT_EQ(stationary.size(), EXTENT * EXTENT * 4u);
        for (const auto& phase : PHASES) {
            SCOPED_TRACE(phase.time);
            water.timeParams.w = phase.time;
            const auto moving = capture(ADVECT, {});
            const auto first = capture(NO_ADVECTION, velocity * phase.firstTravel);
            const auto second = capture(NO_ADVECTION, velocity * phase.secondTravel);
            ASSERT_EQ(moving.size(), stationary.size());
            ASSERT_EQ(first.size(), stationary.size());
            ASSERT_EQ(second.size(), stationary.size());

            // 二つの移流なしの標本を CPU で合成し、両軸の勾配が移流した位置で一致することを確かめる。
            float maximumDifference = 0.0f;
            float maximumMovement = 0.0f;
            for (uint32_t y = 48; y < 80; ++y) {
                for (uint32_t x = 48; x < 80; ++x) {
                    const size_t pixel = (static_cast<size_t>(y) * EXTENT + x) * 4u;
                    ASSERT_FLOAT_EQ(moving[pixel + 3], 1.0f);
                    ASSERT_FLOAT_EQ(first[pixel + 3], 1.0f);
                    ASSERT_FLOAT_EQ(second[pixel + 3], 1.0f);
                    ASSERT_FLOAT_EQ(stationary[pixel + 3], 1.0f);
                    for (size_t channel = 0; channel < 2; ++channel) {
                        const size_t sample = pixel + channel;
                        const float reference = std::lerp(second[sample], first[sample], phase.firstWeight);
                        ASSERT_TRUE(std::isfinite(moving[sample]) && std::isfinite(reference)
                            && std::isfinite(stationary[sample]));
                        maximumDifference = (std::max)(maximumDifference, std::abs(moving[sample] - reference));
                        maximumMovement = (std::max)(maximumMovement, std::abs(moving[sample] - stationary[sample]));
                    }
                }
            }
            EXPECT_LT(maximumDifference, TOLERANCE);
            EXPECT_GT(maximumMovement, TOLERANCE);
        }
        resources.Release(mesh.first);
        resources.Release(mesh.second);
    }
    resources.Release(noise);
    resources.Release(optionsBuffer);
    resources.Release(shader);
}
/// @brief 現地の逆流がスプラインの設定流速を打ち消すと、さざ波の移流が止まる。
TEST_F(WaterShaderTest, SplineDetailStopsWhenLocalFlowCancelsTheAuthoredCurrent)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;

    auto water = MakeOpticalWater();
    water.surfaceParams = {1, 1, 0.04f, 1};
    water.normalParams = {8, 8, 1, 1};
    water.detailParams = {0.5f, 0, 2, 1};
    water.deepColorDepth.w = 10;
    water.wvpMatrix = camera.GetGpuViewProjection();
    water.waveShapeParams.y = 1;
    water.surfaceFlowA[0] = {0, 0, 20, 0};
    water.surfaceFlowB[0] = {2, 0, 0, 0};
    water.surfaceFlowC[0] = {-1, 0, 0, 0};
    const auto mesh = CreateSplineTriangle(5.0f, {2.0f, 0.0f});
    const auto noise = MakeWaterDetailTexture();
    ASSERT_TRUE(mesh.first && mesh.second && noise);

    water.timeParams.w = 0.0f;
    const auto first = RenderSplineTriangle(camera, water, false, true, mesh.first, mesh.second, noise);
    water.timeParams.w = 0.625f;
    const auto later = RenderSplineTriangle(camera, water, false, true, mesh.first, mesh.second, noise);
    water.waveShapeParams.y = 0;
    const auto unopposed = RenderSplineTriangle(camera, water, false, true, mesh.first, mesh.second, noise);
    ASSERT_EQ(first.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(later.size(), first.size());
    ASSERT_EQ(unopposed.size(), first.size());
    float stationaryDifference = 0.0f;
    float movingDifference = 0.0f;
    for (uint32_t y = 40; y < 88; ++y) {
        for (uint32_t x = 48; x < 80; ++x) {
            const size_t pixel = (static_cast<size_t>(y) * EXTENT + x) * 4u;
            stationaryDifference = (std::max)(stationaryDifference, std::abs(later[pixel] - first[pixel]));
            movingDifference = (std::max)(movingDifference, std::abs(unopposed[pixel] - first[pixel]));
        }
    }
    EXPECT_LT(stationaryDifference, 0.002f);
    EXPECT_GT(movingDifference, 0.01f);
    Resources().Release(mesh.first);
    Resources().Release(mesh.second);
    Resources().Release(noise);
}

/// @brief 岸泡の帯の外でも、浅く速い流れだけに光を受ける泡を作る。
TEST_F(WaterShaderTest, SplineRapidsFoamUsesTerrainDepthAndFlowSpeed)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;

    auto water = MakeOpticalWater();
    water.foamParams = {0, 0.01f, 1, 0.85f};
    water.deepColorDepth.w = 10;
    water.wvpMatrix = camera.GetGpuViewProjection();
    water.terrainInfoParams = {1, 8, 2, 1};
    const uint16_t word = static_cast<uint16_t>(std::round((0.28f / 8.0f + 1.0f) * 0.5f * 65535.0f));
    const auto high = static_cast<uint8_t>(word >> 8u);
    const auto low = static_cast<uint8_t>(word);
    const auto shallow = TerrainInfoTexture({0, high, low, 1, 0, high, low, 1});
    const auto missing = TerrainInfoTexture({0, high, low, 0, 0, high, low, 0});
    const auto dry = TerrainInfoTexture({0, high, low, 3, 0, high, low, 3});
    const auto fast = CreateSplineTriangle(5.0f, {2.5f, 0.0f});
    const auto slow = CreateSplineTriangle(5.0f, {0.25f, 0.0f});
    const auto noise = MakeWaterDetailTexture();
    ASSERT_TRUE(shallow && missing && dry && fast.first && fast.second && slow.first && slow.second && noise);
    auto light = MakeDarkLight();
    light.ambientColor = {1, 1, 1};

    const auto render = [&](const auto& mesh, auto depth) {
        return RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, depth, &light, m_black,
            nullptr, nullptr, mesh.first, mesh.second, 3, noise);
    };
    const auto rapids = render(fast, shallow);
    const auto deepWater = render(fast, missing);
    const auto slowWater = render(slow, shallow);
    const auto exposedBed = render(fast, dry);
    water.foamParams.z = 0.0f;
    const auto foamDisabled = render(fast, shallow);
    ASSERT_EQ(rapids.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(deepWater.size(), rapids.size());
    ASSERT_EQ(slowWater.size(), rapids.size());
    ASSERT_EQ(exposedBed.size(), rapids.size());
    ASSERT_EQ(foamDisabled.size(), rapids.size());

    float peak = 0.0f;
    for (uint32_t y = 48; y < 80; ++y) {
        for (uint32_t x = 48; x < 80; ++x) {
            const size_t pixel = (static_cast<size_t>(y) * EXTENT + x) * 4u;
            peak = (std::max)(peak, rapids[pixel]);
            EXPECT_LE(deepWater[pixel], 0.002f);
            EXPECT_LE(slowWater[pixel], 0.002f);
            EXPECT_LE(exposedBed[pixel], 0.002f);
            EXPECT_LE(foamDisabled[pixel], 0.002f);
        }
    }
    EXPECT_GT(peak, 0.15f);
    Resources().Release(shallow);
    Resources().Release(missing);
    Resources().Release(dry);
    Resources().Release(fast.first);
    Resources().Release(fast.second);
    Resources().Release(slow.first);
    Resources().Release(slow.second);
    Resources().Release(noise);
}

/// @brief スプラインの透過は制御点より浅い地形水深と、屈折後の水中光路で減衰する。
TEST_F(WaterShaderTest, SplineTransmissionUsesTerrainColumnAndSnellPath)
{
    renderer::Camera camera;
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 6;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;

    auto water = MakeOpticalWater();
    water.deepColorDepth.w = 10;
    water.absorptionCoefficients = {0.9f, 0.45f, 0.2f, 0.0f};
    water.terrainInfoParams = {1, 8, 2, 1};
    const uint16_t word = static_cast<uint16_t>(std::round((1.2f / 8.0f + 1.0f) * 0.5f * 65535.0f));
    const auto high = static_cast<uint8_t>(word >> 8u);
    const auto low = static_cast<uint8_t>(word);
    const auto bed = TerrainInfoTexture({0, high, low, 1, 0, high, low, 1});
    const auto mesh = CreateSplineTriangle(5.0f, {});
    ASSERT_TRUE(bed && mesh.first && mesh.second);
    const auto light = MakeDarkLight();
    const size_t center = (EXTENT / 2 * EXTENT + EXTENT / 2) * 4u;

    for (const float angle : {math::PI * 0.5f, math::PI / 6.0f}) {
        camera.m_position = {0, 6.0f * std::sin(angle), -6.0f * std::cos(angle)};
        camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, angle);
        water.wvpMatrix = camera.GetGpuViewProjection();
        const auto pixels = RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, bed, &light,
            {}, nullptr, nullptr, mesh.first, mesh.second, 3);
        ASSERT_EQ(pixels.size(), EXTENT * EXTENT * 4u);
        const float snellSine = std::cos(angle) / 1.333f;
        const float path = 1.2f / std::sqrt(1.0f - snellSine * snellSine);
        EXPECT_NEAR(pixels[center], std::exp(-0.9f * path), 0.012f);
        EXPECT_NEAR(pixels[center + 1], std::exp(-0.45f * path), 0.012f);
        EXPECT_NEAR(pixels[center + 2], std::exp(-0.2f * path), 0.012f);
    }
    Resources().Release(mesh.first);
    Resources().Release(mesh.second);
    Resources().Release(bed);
}

/// @brief 極薄の水際で白帯を作らず、その内側では光を受ける岸泡が途切れて見える。
TEST_F(WaterShaderTest, SplineShoreFoamBreaksUpAndFadesAtTheWaterline)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;

    auto water = MakeOpticalWater();
    water.foamParams = {0.22f, 0.2f, 1, 0.85f};
    water.wvpMatrix = camera.GetGpuViewProjection();
    water.terrainInfoParams = {1, 8, 2, 1};
    const auto makeDepth = [&](float depth) {
        const uint16_t word = static_cast<uint16_t>(std::round((depth / 8.0f + 1.0f) * 0.5f * 65535.0f));
        const auto high = static_cast<uint8_t>(word >> 8u);
        const auto low = static_cast<uint8_t>(word);
        return TerrainInfoTexture({0, high, low, 1, 0, high, low, 1});
    };
    const auto edge = makeDepth(0.015f);
    const auto shallows = makeDepth(0.15f);
    const auto mesh = CreateSplineTriangle(5.0f, {});
    const auto noise = MakeWaterDetailTexture();
    ASSERT_TRUE(edge && shallows && mesh.first && mesh.second && noise);
    auto light = MakeDarkLight();
    light.ambientColor = {1, 1, 1};
    const auto capture = [&](auto terrain) {
        return RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, terrain, &light, m_black,
            nullptr, nullptr, mesh.first, mesh.second, 3, noise);
    };
    const auto film = capture(edge);
    const auto deposits = capture(shallows);
    ASSERT_EQ(film.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(deposits.size(), film.size());
    float edgePeak = 0.0f;
    float shallowPeak = 0.0f;
    float shallowMinimum = 1.0f;
    for (uint32_t y = 48; y < 80; ++y) {
        for (uint32_t x = 48; x < 80; ++x) {
            const size_t pixel = (static_cast<size_t>(y) * EXTENT + x) * 4u;
            edgePeak = (std::max)(edgePeak, film[pixel]);
            shallowPeak = (std::max)(shallowPeak, deposits[pixel]);
            shallowMinimum = (std::min)(shallowMinimum, deposits[pixel]);
        }
    }
    EXPECT_LT(edgePeak, 0.025f);
    EXPECT_GT(shallowPeak, 0.15f);
    EXPECT_LT(shallowMinimum, 0.025f);
    Resources().Release(edge);
    Resources().Release(shallows);
    Resources().Release(mesh.first);
    Resources().Release(mesh.second);
    Resources().Release(noise);
}

/// @brief 速い浅瀬で生まれた泡が深場へ届き、流れを逆にすると深場への輸送が止まる。
TEST_F(WaterShaderTest, SplineCurrentCarriesFoamDownstreamFromAShoal)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;

    constexpr uint32_t DEPTH_TEXELS = 64;
    std::array<uint8_t, DEPTH_TEXELS * 4> depthPixels{};
    for (uint32_t x = 0; x < DEPTH_TEXELS; ++x) {
        const float depth = x < DEPTH_TEXELS / 2 ? 0.25f : 5.0f;
        const auto word = static_cast<uint16_t>(std::round((depth / 8.0f + 1.0f) * 0.5f * 65535.0f));
        depthPixels[x * 4u + 1u] = static_cast<uint8_t>(word >> 8u);
        depthPixels[x * 4u + 2u] = static_cast<uint8_t>(word);
        depthPixels[x * 4u + 3u] = 1;
    }
    const auto wetBed = Resources().Textures().Create(depthPixels.data(), DEPTH_TEXELS, 1);
    const auto downstream = CreateSplineTriangle(5.0f, {2.5f, 0});
    const auto upstream = CreateSplineTriangle(5.0f, {-2.5f, 0});
    const auto noise = MakeWaterDetailTexture();
    ASSERT_TRUE(wetBed && downstream.first && downstream.second && upstream.first && upstream.second && noise);
    auto water = MakeOpticalWater();
    water.foamParams = {0, 0.01f, 1, 0.85f};
    water.terrainInfoParams = {1, 8, DEPTH_TEXELS, 1};
    water.timeParams.w = 0.8f;
    water.wvpMatrix = camera.GetGpuViewProjection();
    auto light = MakeDarkLight();
    light.ambientColor = {1, 1, 1};
    const auto render = [&](const auto& mesh) {
        return RenderWater(camera, water, false, false, false, nullptr, nullptr, {}, 0, wetBed, &light, m_black,
            nullptr, nullptr, mesh.first, mesh.second, 3, noise);
    };
    const auto carriedFoam = render(downstream);
    const auto reversed = render(upstream);
    ASSERT_EQ(carriedFoam.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(reversed.size(), carriedFoam.size());
    float forwardPeak = 0.0f;
    float reversePeak = 0.0f;
    for (uint32_t y = 44; y < 76; ++y) {
        for (uint32_t x = 69; x < 84; ++x) {
            const size_t offset = (static_cast<size_t>(y) * EXTENT + x) * 4u;
            forwardPeak = (std::max)(forwardPeak, carriedFoam[offset]);
            reversePeak = (std::max)(reversePeak, reversed[offset]);
        }
    }
    EXPECT_GT(forwardPeak, 0.06f);
    EXPECT_LT(reversePeak, 0.006f);
    Resources().Release(wetBed);
    Resources().Release(downstream.first);
    Resources().Release(downstream.second);
    Resources().Release(upstream.first);
    Resources().Release(upstream.second);
    Resources().Release(noise);
}

/// @brief 流れの筋の反射と屈折は、細かいさざ波一周期後にも別の位置に見える。
TEST_F(WaterShaderTest, SplineStreaksKeepMovingAcrossTheFineRippleCycle)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;

    auto water = MakeOpticalWater();
    water.surfaceParams = {1, 1, 0.04f, 1};
    water.normalParams = {8, 8, 1, 1};
    water.detailParams = {0.5f, 0, 1.3f, 1};
    water.deepColorDepth.w = 10;
    water.wvpMatrix = camera.GetGpuViewProjection();
    const auto mesh = CreateSplineTriangle(5.0f, {1.0f, 0.0f});
    const auto noise = MakeWaterDetailTexture();
    ASSERT_TRUE(mesh.first && mesh.second && noise);
    water.timeParams.w = 0.25f;
    const auto first = RenderSplineTriangle(camera, water, false, true, mesh.first, mesh.second, noise);
    water.timeParams.w = 1.85f;
    const auto later = RenderSplineTriangle(camera, water, false, true, mesh.first, mesh.second, noise);
    ASSERT_EQ(first.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(later.size(), first.size());
    float peakDifference = 0.0f;
    for (uint32_t y = 42; y < 86; ++y) {
        for (uint32_t x = 48; x < 80; ++x) {
            const size_t offset = (static_cast<size_t>(y) * EXTENT + x) * 4u;
            peakDifference = (std::max)(peakDifference, std::abs(first[offset] - later[offset]));
        }
    }
    EXPECT_GT(peakDifference, 0.015f);
    Resources().Release(mesh.first);
    Resources().Release(mesh.second);
    Resources().Release(noise);
}

/// @brief 水面に出た岩の後ろだけに泡が続き、逆流・静水・水中の岩で向きと発生を切り替える。
TEST_F(WaterShaderTest, SplineObstacleWakeFollowsTheCurrentBehindAGeometryContact)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;

    const auto makeDepth = [&](float rockHeight) {
        const renderer::Vertex vertices[] = {
            {{-8, -2, -8}, {0, 1, 0}, {1, 0, 0}, {0, 0}},
            {{-8, -2,  8}, {0, 1, 0}, {1, 0, 0}, {0, 1}},
            {{ 8, -2, -8}, {0, 1, 0}, {1, 0, 0}, {1, 0}},
            {{ 8, -2, -8}, {0, 1, 0}, {1, 0, 0}, {1, 0}},
            {{-8, -2,  8}, {0, 1, 0}, {1, 0, 0}, {0, 1}},
            {{ 8, -2,  8}, {0, 1, 0}, {1, 0, 0}, {1, 1}},
            {{-0.42f, rockHeight, -0.68f}, {0, 1, 0}, {1, 0, 0}, {0, 0}},
            {{-0.42f, rockHeight,  0.68f}, {0, 1, 0}, {1, 0, 0}, {0, 1}},
            {{ 0.42f, rockHeight, -0.68f}, {0, 1, 0}, {1, 0, 0}, {1, 0}},
            {{ 0.42f, rockHeight, -0.68f}, {0, 1, 0}, {1, 0, 0}, {1, 0}},
            {{-0.42f, rockHeight,  0.68f}, {0, 1, 0}, {1, 0, 0}, {0, 1}},
            {{ 0.42f, rockHeight,  0.68f}, {0, 1, 0}, {1, 0, 0}, {1, 1}},
        };
        return Resources().Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(renderer::Vertex));
    };
    const auto exposedRock = makeDepth(0.40f);
    const auto submergedRock = makeDepth(-0.70f);
    const auto forward = CreateSplineTriangle(5.0f, {2.2f, 0});
    const auto reverse = CreateSplineTriangle(5.0f, {-2.2f, 0});
    const auto still = CreateSplineTriangle(5.0f, {});
    ASSERT_TRUE(exposedRock && submergedRock && forward.first && forward.second
        && reverse.first && reverse.second && still.first && still.second);

    auto water = MakeOpticalWater();
    water.foamParams = {0, 0.01f, 1, 0.85f};
    water.wvpMatrix = camera.GetGpuViewProjection();
    auto light = MakeDarkLight();
    light.ambientColor = {1, 1, 1};
    VisualOverrides visual;
    visual.effects.specularStrength = 0;
    visual.depthVertexCount = 12;
    const auto render = [&](const auto& mesh, auto depth) {
        visual.depthVertices = depth;
        return RenderWater(camera, water, false, true, false, nullptr, nullptr, {}, 0, {}, &light, m_black,
            nullptr, nullptr, mesh.first, mesh.second, 3, m_white, &visual);
    };
    const auto downstream = render(forward, exposedRock);
    const auto upstream = render(reverse, exposedRock);
    const auto quiet = render(still, exposedRock);
    const auto overSubmerged = render(forward, submergedRock);
    ASSERT_EQ(downstream.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(upstream.size(), downstream.size());
    ASSERT_EQ(quiet.size(), downstream.size());
    ASSERT_EQ(overSubmerged.size(), downstream.size());
    const auto peak = [&](const auto& pixels, uint32_t firstX) {
        float value = 0.0f;
        for (uint32_t y = 57; y < 71; ++y) {
            for (uint32_t x = firstX; x < firstX + 7; ++x) {
                const size_t offset = (static_cast<size_t>(y) * EXTENT + x) * 4u;
                value = (std::max)(value, pixels[offset]);
            }
        }
        return value;
    };
    EXPECT_GT(peak(downstream, 79), 0.08f);
    EXPECT_LT(peak(downstream, 42), 0.006f);
    EXPECT_GT(peak(upstream, 42), 0.08f);
    EXPECT_LT(peak(upstream, 79), 0.006f);
    EXPECT_LT(peak(quiet, 79), 0.006f);
    EXPECT_LT(peak(overSubmerged, 79), 0.006f);

    Resources().Release(exposedRock);
    Resources().Release(submergedRock);
    Resources().Release(forward.first);
    Resources().Release(forward.second);
    Resources().Release(reverse.first);
    Resources().Release(reverse.second);
    Resources().Release(still.first);
    Resources().Release(still.second);
}

/// @brief 水面をまたぐ除外ボックスで流向が変わり、深度に岩が映らなくても下流に泡が続く。
TEST_F(WaterShaderTest, SplineExclusionBendsTheCurrentAndAnchorsTheWakeInWorldSpace)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;

    const auto makeTable = [&](float inverseHeight) {
        std::array<math::Vector4, 21> rows{};
        rows[0] = {22349, 1, 1, static_cast<float>(rows.size())};
        rows[3].y = 17;
        rows[4] = {1, 1, 0, 0};
        rows[15] = {0, 1, 0, 0};
        rows[17] = {1, 0, 0, 0};
        rows[18] = {0, 1, 0, inverseHeight};
        rows[19] = {0, 0, 1, 0};
        rows[20] = {0.65f, 0.9f, 0.65f, 0};
        return Resources().Buffers().CreateStructured(rows.data(), static_cast<uint32_t>(rows.size()), sizeof(rows.front()));
    };
    const auto surfaced = makeTable(0.0f);
    const auto submerged = makeTable(1.5f);
    const auto mesh = CreateSplineTriangle(5.0f, {2.2f, 0});
    const auto noise = MakeWaterDetailTexture();
    ASSERT_TRUE(surfaced && submerged && mesh.first && mesh.second && noise);
    auto light = MakeDarkLight();
    light.ambientColor = {1, 1, 1};
    VisualOverrides visual;
    visual.effects.specularStrength = 0;

    auto water = MakeOpticalWater();
    water.foamParams = {0, 0.01f, 1, 0.85f};
    water.timeParams.w = 0.61f;
    water.farOceanParams.w = 1.0f;
    const auto render = [&](auto table, bool hasBottom, auto sceneColor, auto noiseTexture) {
        visual.mediumTable = table;
        water.wvpMatrix = camera.GetGpuViewProjection();
        return RenderWater(camera, water, false, hasBottom, false, nullptr, nullptr, {}, 0, {}, &light, sceneColor,
            nullptr, nullptr, mesh.first, mesh.second, 3, noiseTexture, &visual);
    };
    const auto wake = render(surfaced, false, m_black, m_white);
    const auto deepBox = render(submerged, false, m_black, m_white);
    // 79 px 平行移動してボックス全体を画角外へ出し、尾の同じワールド位置を比較する。
    constexpr uint32_t CAMERA_SHIFT_PIXELS = 79;
    camera.m_position.x = camera.m_orthoHeight * CAMERA_SHIFT_PIXELS / EXTENT;
    const auto shifted = render(surfaced, false, m_black, m_white);
    ASSERT_EQ(wake.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(deepBox.size(), wake.size());
    ASSERT_EQ(shifted.size(), wake.size());
    float wakePeak = 0.0f;
    float deepPeak = 0.0f;
    float cameraDifference = 0.0f;
    for (uint32_t y = 51; y < 78; ++y) {
        for (uint32_t x = 80; x < 88; ++x) {
            const size_t pixel = (static_cast<size_t>(y) * EXTENT + x) * 4u;
            wakePeak = (std::max)(wakePeak, wake[pixel]);
            deepPeak = (std::max)(deepPeak, deepBox[pixel]);
            cameraDifference = (std::max)(cameraDifference,
                std::abs(wake[pixel] - shifted[pixel - CAMERA_SHIFT_PIXELS * 4u]));
        }
    }
    EXPECT_GT(wakePeak, 0.09f);
    EXPECT_LT(deepPeak, 0.002f);
    EXPECT_LT(cameraDifference, 0.004f);

    camera.m_position.x = 0.0f;
    water.foamParams.z = 0;
    water.surfaceParams = {1, 1, 0.04f, 1};
    water.normalParams = {8, 8, 1, 1};
    water.detailParams = {0.5f, 0, 1.8f, 1};
    const auto bent = render(surfaced, true, m_white, noise);
    const auto straight = render(submerged, true, m_white, noise);
    ASSERT_EQ(bent.size(), wake.size());
    ASSERT_EQ(straight.size(), wake.size());
    float rippleDifference = 0.0f;
    for (uint32_t y = 51; y < 78; ++y) {
        for (uint32_t x = 76; x < 85; ++x) {
            const size_t pixel = (static_cast<size_t>(y) * EXTENT + x) * 4u;
            rippleDifference = (std::max)(rippleDifference, std::abs(bent[pixel] - straight[pixel]));
        }
    }
    EXPECT_GT(rippleDifference, 0.02f);
    Resources().Release(surfaced);
    Resources().Release(submerged);
    Resources().Release(mesh.first);
    Resources().Release(mesh.second);
    Resources().Release(noise);
}

/// @brief 左右の泡の尾が交互に強まり、近傍の描画は離れた除外ボックスの数に依存しない。
TEST_F(WaterShaderTest, SplineExclusionWakeAlternatesAtTheObstacleSheddingPeriod)
{
    renderer::Camera camera;
    camera.m_position = {0, 6, 0};
    camera.m_rotation = math::Quaternion::FromAxisAngle(math::Vector3::RIGHT, math::PI * 0.5f);
    camera.m_projection = renderer::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 8;
    camera.m_aspect = 1;
    camera.m_near = 0.1f;
    camera.m_far = 30;

    constexpr float HALF_SIZE = 0.65f;
    constexpr float SPEED = 2.2f;
    const auto makeTable = [&](uint32_t boxCount) {
        std::vector<math::Vector4> rows(17u + 4u * boxCount);
        rows[0] = {22349, 1, 1, static_cast<float>(rows.size())};
        rows[3].y = 17;
        rows[4] = {1, 1, 0, 0};
        rows[15] = {0, static_cast<float>(boxCount), 0, 0};
        for (uint32_t box = 0; box < boxCount; ++box) {
            const uint32_t row = 17 + 4 * box;
            const bool isLocal = box + 1 == boxCount;
            rows[row] = {1, 0, 0, isLocal ? 0.0f : 16.0f + static_cast<float>(box)};
            rows[row + 1] = {0, 1, 0, (isLocal || box % 2 == 0) ? 0.0f : 4.0f};
            rows[row + 2] = {0, 0, 1, 0};
            rows[row + 3] = {HALF_SIZE, 0.9f, HALF_SIZE, 0};
        }
        return Resources().Buffers().CreateStructured(rows.data(), static_cast<uint32_t>(rows.size()), sizeof(rows.front()));
    };
    const auto single = makeTable(1);
    const auto crowded = makeTable(64);
    const auto mesh = CreateSplineTriangle(5.0f, {SPEED, 0});
    ASSERT_TRUE(single && crowded && mesh.first && mesh.second);
    auto light = MakeDarkLight();
    light.ambientColor = {1, 1, 1};
    auto water = MakeOpticalWater();
    water.wvpMatrix = camera.GetGpuViewProjection();
    water.foamParams = {0, 0.01f, 1, 0.85f};
    water.farOceanParams.w = 1;
    const auto render = [&](auto table, float time, bool selection = false) {
        VisualOverrides visual;
        visual.mediumTable = table;
        visual.background = {-1, 0, 0, 0};
        water.timeParams.w = time;
        return RenderWater(camera, water, selection, false, false, nullptr, nullptr, {}, 0, {}, &light, m_black,
            nullptr, nullptr, mesh.first, mesh.second, 3, m_white, &visual);
    };
    const float radius = std::sqrt(4.0f / math::PI) * HALF_SIZE;
    const float halfPeriod = radius / (0.20f * SPEED);
    const auto first = render(single, 0.0f);
    const auto second = render(single, halfPeriod);
    const auto many = render(crowded, halfPeriod);
    const auto selection = render(crowded, halfPeriod, true);
    ASSERT_EQ(first.size(), EXTENT * EXTENT * 4u);
    ASSERT_EQ(second.size(), first.size());
    ASSERT_EQ(many, second);
    ASSERT_EQ(selection.size(), many.size());
    size_t coverageMismatches = 0;
    for (size_t pixel = 0; pixel < many.size(); pixel += 4)
        coverageMismatches += (many[pixel] >= 0.0f) != (selection[pixel] >= 0.0f);
    EXPECT_EQ(coverageMismatches, 0u);
    const size_t center = (static_cast<size_t>(EXTENT / 2) * EXTENT + EXTENT / 2) * 4;
    EXPECT_FLOAT_EQ(many[center], -1.0f);

    float firstBalance = 0.0f;
    float secondBalance = 0.0f;
    float upstreamChange = 0.0f;
    uint32_t sampleCount = 0;
    for (uint32_t y = 51; y < 58; ++y) {
        for (uint32_t x = 82; x < 89; ++x) {
            const size_t top = (static_cast<size_t>(y) * EXTENT + x) * 4u;
            const size_t bottom = (static_cast<size_t>(EXTENT - 1 - y) * EXTENT + x) * 4u;
            const size_t upstream = (static_cast<size_t>(y) * EXTENT + EXTENT - 1 - x) * 4u;
            firstBalance += first[top] - first[bottom];
            secondBalance += second[top] - second[bottom];
            upstreamChange += std::abs(first[upstream] - second[upstream]);
            ++sampleCount;
        }
    }
    const float count = static_cast<float>(sampleCount);
    EXPECT_GT(std::abs(firstBalance / count), 0.02f);
    EXPECT_GT(std::abs(secondBalance / count), 0.02f);
    EXPECT_LT(firstBalance * secondBalance, 0.0f);
    EXPECT_LT(upstreamChange / count, 0.002f);
    Resources().Release(single);
    Resources().Release(crowded);
    Resources().Release(mesh.first);
    Resources().Release(mesh.second);
}

/// @brief Production medium atlas tracks shared wave displacement and releases empty view bindings.
TEST_F(WaterShaderTest, ProductionMediumAtlasTracksSharedWaveDisplacementAndReleasesEmptyViewBindings)
{
    auto water = MakeOpticalWater();
    water.waveControls = {1, 0, 0, 1};
    water.waveDir[0] = {1, 0, 0.35f, 1};
    const float waveNumber = math::TWO_PI / 5.0f;
    water.waveParams[0] = {0.4f, 5, std::sqrt(9.8f * waveNumber), waveNumber};
    const auto first = CaptureProductionMediumAtlas(water, false, 0);
    water.timeParams.w = 1.7f;
    const auto second = CaptureProductionMediumAtlas(water, false, 0);
    ASSERT_EQ(first.bodyCount, 1u);
    ASSERT_GT(first.tileResolution, 0u);
    ASSERT_EQ(first.pixels.size(), static_cast<size_t>(first.width) * first.height * 4u);
    ASSERT_EQ(second.pixels.size(), first.pixels.size());
    EXPECT_TRUE(first.emptyViewReleasedBindings);
    EXPECT_TRUE(second.emptyViewReleasedBindings);
    size_t covered = 0;
    double heightChange = 0;
    float heightRange = 0;
    for (uint32_t y = 0; y < first.tileResolution; ++y) {
        for (uint32_t x = 0; x < first.tileResolution; ++x) {
            const size_t pixel = (static_cast<size_t>(y) * first.width + x) * 4u;
            if (first.pixels[pixel + 3] < 0.5f || second.pixels[pixel + 3] < 0.5f) {
                continue;
            }
            EXPECT_NEAR(first.pixels[pixel + 3], 1, 0.001f);
            EXPECT_NEAR(first.pixels[pixel + 1], 12, 0.001f);
            for (size_t c = 0; c < 4; ++c) ASSERT_TRUE(std::isfinite(first.pixels[pixel + c]));
            heightChange += std::abs(first.pixels[pixel] - second.pixels[pixel]);
            heightRange = (std::max)(heightRange, std::abs(first.pixels[pixel]));
            ++covered;
        }
    }
    ASSERT_GT(covered, 100u);
    EXPECT_GT(heightRange, 0.1f);
    EXPECT_GT(heightChange / covered, 0.05);
}

/// @brief Production medium atlas keeps flat and sloped terrain bottom fixed while waves move.
TEST_F(WaterShaderTest, ProductionMediumAtlasKeepsFlatAndSlopedTerrainBottomFixedWhileWavesMove)
{
    auto water = MakeOpticalWater();
    water.waveControls = {1, 0, 0, 1};
    water.waveDir[0] = {1, 0, 0.95f, 1};
    const float waveNumber = math::TWO_PI / 5.0f;
    water.waveParams[0] = {0.4f, 5, std::sqrt(9.8f * waveNumber), waveNumber};
    water.terrainInfoParams = {1, 8, 2, 1};
    const auto encode = [](float depth) { return static_cast<uint16_t>(std::round((depth / 8 + 1) * 0.5f * 65535)); };
    const auto decode = [](uint16_t word) { return (static_cast<float>(word) / 65535 * 2 - 1) * 8; };
    for (bool slope : {false, true}) {
        water.terrainDomain = slope ? math::Vector4{1.25f, -0.5f, 10.0f, 14.0f} : math::Vector4{};
        const uint16_t left = encode(slope ? 3.25f : 4.25f), right = encode(slope ? 5.25f : 4.25f);
        const auto terrain = TerrainInfoTexture({0, static_cast<uint8_t>(left >> 8), static_cast<uint8_t>(left), 1,
            0, static_cast<uint8_t>(right >> 8), static_cast<uint8_t>(right), 1});
        ASSERT_TRUE(terrain.IsValid());
        for (float time : {0.0f, 1.7f}) {
            water.timeParams.w = time;
            const auto atlas = CaptureProductionMediumAtlas(water, false, 0, false, false, terrain);
            ASSERT_EQ(atlas.bodyCount, 1u);
            ASSERT_GT(atlas.tileResolution, 0u);
            float maxError = 0, maxWave = 0;
            size_t covered = 0;
            for (uint32_t y = atlas.tileResolution / 4; y < atlas.tileResolution * 3 / 4; ++y) {
                for (uint32_t x = atlas.tileResolution / 4; x < atlas.tileResolution * 3 / 4; ++x) {
                    const size_t offset = (static_cast<size_t>(y) * atlas.width + x) * 4;
                    if (atlas.pixels[offset + 3] < 0.5f) {
                        continue;
                    }
                    // The fixture's 9 m bounds gain 0.5 m horizontal margin on each side.
                    const float worldX = -5.0f + (static_cast<float>(x) + 0.5f) / atlas.tileResolution * 10;
                    const float terrainU = slope ? 0.5f + (worldX - 1.25f) / 10.0f : 0.5f + worldX / WATER_X;
                    const float blend = std::clamp(terrainU * 2 - 0.5f, 0.0f, 1.0f);
                    const float expectedBottom = -(decode(left) + (decode(right) - decode(left)) * blend);
                    const float bottom = atlas.pixels[offset] - atlas.pixels[offset + 1];
                    maxError = (std::max)(maxError, std::abs(bottom - expectedBottom));
                    maxWave = (std::max)(maxWave, std::abs(atlas.pixels[offset]));
                    ++covered;
                }
            }
            EXPECT_GT(covered, 1000u);
            EXPECT_GT(maxWave, 0.1f);
            EXPECT_LT(maxError, 0.002f) << "Fixed terrain moved with waves; slope=" << slope << " time=" << time;
        }
    }
}

/// @brief Production medium atlas moves the horizon shoreline across the mean water level.
TEST_F(WaterShaderTest, ProductionMediumAtlasMovesTheHorizonShorelineAcrossTheMeanWaterLevel)
{
    auto water = MakeOpticalWater();
    water.farOceanParams.x = 1.0f;
    water.terrainInfoParams = {1, 8, 2, 1};
    water.terrainDomain = {0, 0, 10, 10};
    water.waveDepthParams = {6, 1, 1, 0};
    water.waveControls = {1, 0, 0, 1};
    water.waveDir[0] = {0, 1, 0.5f, 1};
    const float waveNumber = math::TWO_PI / 8.0f;
    const float omega = std::sqrt(9.8f * waveNumber);
    water.waveParams[0] = {0.8f, 8, omega, waveNumber};
    water.wavePhasePacked[0].x = math::PI * 0.5f;
    const auto encode = [](float depth) {
        return static_cast<uint16_t>(std::round((depth / 8 + 1) * 0.5f * 65535));
    };
    const uint16_t left = encode(0.4f), right = encode(-0.4f);
    const auto terrain = TerrainInfoTexture({0, static_cast<uint8_t>(left >> 8), static_cast<uint8_t>(left), 1,
        0, static_cast<uint8_t>(right >> 8), static_cast<uint8_t>(right), 3});
    ASSERT_TRUE(terrain);
    const auto crest = CaptureProductionMediumAtlas(water, false, 0, false, false, terrain);
    water.timeParams.w = math::PI / omega;
    const auto trough = CaptureProductionMediumAtlas(water, false, 0, false, false, terrain);
    ASSERT_GT(crest.tileResolution, 16u);
    ASSERT_EQ(crest.tileResolution, trough.tileResolution);
    ASSERT_EQ(crest.pixels.size(), static_cast<size_t>(crest.width) * crest.height * 4u);
    ASSERT_EQ(crest.pixels.size(), trough.pixels.size());
    const uint32_t row = crest.tileResolution / 2;
    const uint32_t landward = crest.tileResolution * 5 / 8;
    const uint32_t seaward = crest.tileResolution * 3 / 8;
    const size_t landPixel = (static_cast<size_t>(row) * crest.width + landward) * 4u;
    const size_t seaPixel = (static_cast<size_t>(row) * crest.width + seaward) * 4u;
    EXPECT_GT(crest.pixels[landPixel + 1], 0.1f);
    EXPECT_GT(crest.pixels[seaPixel + 1], crest.pixels[landPixel + 1] + 0.2f);
    EXPECT_NEAR(trough.pixels[landPixel + 1], 0.0f, 0.001f);
    EXPECT_NEAR(trough.pixels[seaPixel + 1], 0.0f, 0.001f);
}

/// @brief Production medium atlas preserves spline coverage height and explicit zero depth.
TEST_F(WaterShaderTest, ProductionMediumAtlasPreservesSplineCoverageHeightAndExplicitZeroDepth)
{
    const auto water = MakeOpticalWater();
    const auto wet = CaptureProductionMediumAtlas(water, true, 2.3f);
    const auto dry = CaptureProductionMediumAtlas(water, true, 0);
    ASSERT_EQ(wet.bodyCount, 1u);
    ASSERT_EQ(wet.pixels.size(), static_cast<size_t>(wet.width) * wet.height * 4u);
    ASSERT_EQ(dry.pixels.size(), wet.pixels.size());
    size_t wetCount = 0;
    size_t outsideCount = 0;
    float minHeight = 1;
    float maxHeight = -1;
    for (uint32_t y = 0; y < wet.tileResolution; ++y) {
        for (uint32_t x = 0; x < wet.tileResolution; ++x) {
            const size_t pixel = (static_cast<size_t>(y) * wet.width + x) * 4u;
            if (wet.pixels[pixel + 3] < 0.5f) {
                ++outsideCount;
                continue;
            }
            EXPECT_NEAR(wet.pixels[pixel + 1], 2.3f, 0.001f);
            EXPECT_NEAR(dry.pixels[pixel + 1], 0, 0.001f);
            EXPECT_NEAR(dry.pixels[pixel + 3], 1, 0.001f);
            minHeight = (std::min)(minHeight, wet.pixels[pixel]);
            maxHeight = (std::max)(maxHeight, wet.pixels[pixel]);
            ++wetCount;
        }
    }
    EXPECT_GT(wetCount, 100u);
    EXPECT_GT(outsideCount, wetCount);
    EXPECT_LT(minHeight, -0.3f);
    EXPECT_GT(maxHeight, 0.5f);
}

/// @brief Production medium atlas keeps the water column when a dry box cuts the surface.
TEST_F(WaterShaderTest, ProductionMediumAtlasKeepsTheWaterColumnWhenADryBoxCutsTheSurface)
{
    const auto water = MakeOpticalWater();
    const auto ordinary = CaptureProductionMediumAtlas(water, false, 0);
    const auto excluded = CaptureProductionMediumAtlas(water, false, 0, true);
    ASSERT_EQ(ordinary.pixels.size(), excluded.pixels.size());
    ASSERT_GT(ordinary.tileResolution, 0u);
    const size_t center = (static_cast<size_t>(ordinary.tileResolution / 2) * ordinary.width
        + ordinary.tileResolution / 2) * 4u;
    for (size_t c = 0; c < 4; ++c)
        EXPECT_NEAR(excluded.pixels[center + c], ordinary.pixels[center + c], 0.001f);
    EXPECT_GT(excluded.pixels[center + 3], 0.99f);
    EXPECT_NEAR(excluded.pixels[center + 1], 12, 0.001f);
}
/// @brief Production interface coverage matches selection after horizontal wave and surface exclusion.
TEST_F(WaterShaderTest, ProductionInterfaceCoverageMatchesSelectionAfterHorizontalWaveAndSurfaceExclusion)
{
    auto water = MakeOpticalWater();
    water.waveControls = {1, 0, 0, 1};
    water.waveDir[0] = {1, 0, 0.95f, 1};
    const float waveNumber = math::TWO_PI / 4;
    water.waveParams[0] = {0.65f, 4, std::sqrt(9.8f * waveNumber), waveNumber};
    const auto capture = CaptureProductionMediumAtlas(water, false, 0, true, true);
    ASSERT_EQ(capture.bodyCount, 1u);
    ASSERT_EQ(capture.interfacePixels.size(), static_cast<size_t>(EXTENT) * EXTENT * 4u);
    ASSERT_EQ(capture.selectionPixels.size(), capture.interfacePixels.size());
    size_t interfaceCoverage = 0, selectionCoverage = 0, coverageMismatches = 0;
    for (size_t pixel = 0; pixel < static_cast<size_t>(EXTENT) * EXTENT; ++pixel) {
        const size_t offset = pixel * 4;
        const bool covered = capture.interfacePixels[offset] > 0.5f
            && capture.interfacePixels[offset] < 1.5f && capture.interfacePixels[offset + 3] > 0.5f;
        const bool selected = capture.selectionPixels[offset] > 0.5f;
        interfaceCoverage += covered;
        selectionCoverage += selected;
        coverageMismatches += covered != selected;
    }
    EXPECT_GT(interfaceCoverage, 1000u);
    EXPECT_GT(selectionCoverage, 1000u);
    EXPECT_LT(coverageMismatches, static_cast<size_t>(EXTENT) * EXTENT / 100);
    const size_t center = (static_cast<size_t>(EXTENT / 2) * EXTENT + EXTENT / 2) * 4;
    EXPECT_NEAR(capture.interfacePixels[center + 3], 0, 0.001f);
    EXPECT_NEAR(capture.selectionPixels[center], 0, 0.001f);
}
} /// @note namespace
} /// @note namespace fbzz::tests
