/// @file    FiberTests.cpp
/// @brief   繊維設定の保存、不正 material 値、Fin の継ぎ目と失敗時保持を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Asset/Material/FiberMaterialSettings.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Material/MaterialDocumentMigration.hpp>
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Graphics/RHI/Geometry/FiberGeometry.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Serialization/SceneSerializer.hpp>
#include <Engine/Scene/Components/VFX/FiberComponent.hpp>
#include <Engine/Scene/Components/VFX/FiberInteractorComponent.hpp>
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Core/Util/FileIO.hpp>
#include <toml++/toml.hpp>
#include <cstring>
#include <limits>
#include <sstream>

namespace fbzz::tests {
class FiberTest : public testkit::EngineFixture {};

namespace {
renderer::Mesh FiberTriangle()
{
    renderer::Mesh mesh;
    mesh.cpuVertices.resize(3);
    mesh.cpuVertices[0].position = {0, 0, 0};
    mesh.cpuVertices[1].position = {1, 0, 0};
    mesh.cpuVertices[2].position = {0, 0, 1};
    for (auto& v : mesh.cpuVertices) v.normal = {0, 1, 0};
    mesh.cpuIndices = {0, 2, 1};
    return mesh;
}
} /// @note namespace

/// @brief Clamps material and rejects non-finite values.
TEST_F(FiberTest, ClampsMaterialAndRejectsNonFiniteValues)
{
    asset::MaterialAssetAuthoring material;
    material.params["fiberLength"] = {-5.0f};
    material.params["fiberDensity"] = {5.0f};
    material.params["maxBend"] = {std::numeric_limits<float>::infinity()};
    material.params["fiberFrequency"] = {std::numeric_limits<float>::quiet_NaN()};
    material.params["rootColor"] = {0.2f, std::numeric_limits<float>::quiet_NaN(), 0.1f};
    const auto settings = asset::ResolveFiberMaterial(material);
    const auto defaults = asset::ResolveFiberMaterial(nullptr);
    EXPECT_FLOAT_EQ(settings.m_length, 0.0f);
    EXPECT_FLOAT_EQ(settings.m_density, 1.0f);
    EXPECT_FLOAT_EQ(settings.m_maxBend, defaults.m_maxBend);
    EXPECT_FLOAT_EQ(settings.m_frequency, defaults.m_frequency);
    EXPECT_FLOAT_EQ(settings.m_rootColor.x, defaults.m_rootColor.x);
}

/// @brief Strand look parameters default off and clamp.
TEST_F(FiberTest, StrandLookParametersDefaultOffAndClamp)
{
    const auto defaults = asset::ResolveFiberMaterial(nullptr);
    EXPECT_FLOAT_EQ(defaults.m_clumping, 0.0f);
    EXPECT_FLOAT_EQ(defaults.m_secondarySpecular, 0.0f);
    asset::MaterialAssetAuthoring material;
    material.params["clumping"] = {3.0f};
    material.params["clumpTwist"] = {-9.0f};
    material.params["specularShift"] = {std::numeric_limits<float>::quiet_NaN()};
    const auto settings = asset::ResolveFiberMaterial(material);
    EXPECT_FLOAT_EQ(settings.m_clumping, 1.0f);
    EXPECT_FLOAT_EQ(settings.m_clumpTwist, -2.0f);
    EXPECT_FLOAT_EQ(settings.m_specularShift, defaults.m_specularShift);
}

/// @brief Legacy shader and overrides keep their values with canonical priority.
TEST_F(FiberTest, LegacyShaderAndOverridesKeepTheirValuesWithCanonicalPriority)
{
    for (const char* name : {"grassShading", "planarShading"}) {
        SCOPED_TRACE(name);
        renderer::ShaderDescriptor descriptor;
        renderer::ShaderVarDesc variable;
        variable.name = name;
        variable.size = 4;
        variable.varType = renderer::ShaderVarType::Float;
        descriptor.vars.push_back(variable);
        std::vector<uint8_t> bytes(4);
        const auto read = [&] { float value = 0; std::memcpy(&value, bytes.data(), 4); return value; };
        asset::MaterialAssetAuthoring material;
        material.params["grassShading"] = {0.8f};
        material.params["planarShading"] = {0.3f};
        asset::ApplyMaterialAssetParams(material, descriptor, bytes);
        EXPECT_FLOAT_EQ(read(), 0.3f);
        std::unordered_map<std::string, std::vector<float>> overrides{
            {"grassShading", {0.6f}}, {"planarShading", {0.4f}}};
        asset::ApplyMaterialParamOverrides(overrides, descriptor, bytes);
        EXPECT_FLOAT_EQ(read(), 0.4f);
        overrides.erase("planarShading");
        asset::ApplyMaterialParamOverrides(overrides, descriptor, bytes);
        EXPECT_FLOAT_EQ(read(), 0.6f);
        material.params.clear();
        material.integerParams["planarShading"] = {0};
        asset::ApplyMaterialAssetParams(material, descriptor, bytes);
        EXPECT_FLOAT_EQ(read(), 0.0f);
    }
}

/// @brief Legacy shading key migrates to the canonical key without changing its value, and the reader no longer reads it.
TEST_F(FiberTest, LegacyShadingKeyMigratesToCanonicalKeyWithoutChangingItsValue)
{
    testkit::TempDir temp{"fiber-shading-migration"};
    ASSERT_TRUE(temp.IsValid());
    const auto path = temp.File("Legacy.mat").generic_string();
    const std::string legacyText = "version=1\n[params]\ngrassShading=0.75\n";
    ASSERT_TRUE(util::file_io::WriteText(path, legacyText));

    // 読み込みは旧キーを読まない (既定値のまま)。
    asset::MaterialAssetAuthoring unmigrated;
    ASSERT_TRUE(asset::LoadMaterialAssetFromFile(path, unmigrated));
    EXPECT_FALSE(unmigrated.params.contains("planarShading"));
    EXPECT_FLOAT_EQ(asset::ResolveFiberMaterial(unmigrated).m_planarShading, 0.0f);

    // 移行を通すと、旧読み込みと同じ値 (0.75) になる。
    toml::parse_result parsedLegacy = toml::parse(legacyText);
    ASSERT_TRUE(static_cast<bool>(parsedLegacy));
    toml::table& document = parsedLegacy.table();
    ASSERT_TRUE(asset::MaterialDocumentNeedsMigration(document));
    EXPECT_TRUE(asset::MigrateMaterialDocument(document));
    EXPECT_FALSE(asset::MaterialDocumentNeedsMigration(document));
    EXPECT_FALSE(asset::MigrateMaterialDocument(document));
    std::ostringstream migrated;
    migrated << document;
    ASSERT_TRUE(util::file_io::WriteText(path, migrated.str()));
    asset::MaterialAssetAuthoring material;
    ASSERT_TRUE(asset::LoadMaterialAssetFromFile(path, material));
    EXPECT_FALSE(material.params.contains("grassShading"));
    EXPECT_FLOAT_EQ(asset::ResolveFiberMaterial(material).m_planarShading, 0.75f);
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, material));
    std::string saved;
    ASSERT_TRUE(util::file_io::ReadText(path, saved));
    EXPECT_EQ(saved.find("grassShading"), std::string::npos);
    EXPECT_NE(saved.find("planarShading"), std::string::npos);
    asset::MaterialAssetAuthoring reloaded;
    ASSERT_TRUE(asset::LoadMaterialAssetFromFile(path, reloaded));
    EXPECT_FLOAT_EQ(asset::ResolveFiberMaterial(reloaded).m_planarShading, 0.75f);
}

/// @brief Migration keeps the canonical key over the legacy one and keeps an integer value as an integer.
TEST_F(FiberTest, MigrationKeepsCanonicalShadingKeyOverLegacyAndKeepsIntegerValues)
{
    toml::parse_result parsedBoth = toml::parse("[params]\ngrassShading=0.9\nplanarShading=0.2\n");
    ASSERT_TRUE(static_cast<bool>(parsedBoth));
    toml::table& both = parsedBoth.table();
    ASSERT_TRUE(asset::MigrateMaterialDocument(both));
    EXPECT_FALSE(both["params"].as_table()->contains("grassShading"));
    EXPECT_DOUBLE_EQ(both["params"]["planarShading"].value_or(-1.0), 0.2);

    toml::parse_result parsedInteger = toml::parse("[params]\ngrassShading=1\n");
    ASSERT_TRUE(static_cast<bool>(parsedInteger));
    toml::table& integer = parsedInteger.table();
    ASSERT_TRUE(asset::MigrateMaterialDocument(integer));
    EXPECT_TRUE(integer["params"]["planarShading"].is_integer());
    EXPECT_EQ(integer["params"]["planarShading"].value_or(int64_t{-1}), 1);

    toml::parse_result parsedCurrent = toml::parse("[params]\nplanarShading=0.5\n");
    ASSERT_TRUE(static_cast<bool>(parsedCurrent));
    toml::table& current = parsedCurrent.table();
    EXPECT_FALSE(asset::MaterialDocumentNeedsMigration(current));
    EXPECT_FALSE(asset::MigrateMaterialDocument(current));
}

/// @brief Canonical shading key is clamped and invalid values use the default.
TEST_F(FiberTest, CanonicalShadingKeyIsClampedAndInvalidValuesUseTheDefault)
{
    asset::MaterialAssetAuthoring material;
    material.params["planarShading"] = {0.2f};
    EXPECT_FLOAT_EQ(asset::ResolveFiberMaterial(material).m_planarShading, 0.2f);
    material.params["planarShading"] = {std::numeric_limits<float>::quiet_NaN()};
    EXPECT_FLOAT_EQ(asset::ResolveFiberMaterial(material).m_planarShading, 0.0f);
}

/// @brief Component defaults fit character budget.
TEST_F(FiberTest, ComponentDefaultsFitCharacterBudget)
{
    const scene::FiberComponent fiber;
    EXPECT_EQ(fiber.m_shellCount, 16);
    EXPECT_TRUE(fiber.m_distanceLod);
    EXPECT_TRUE(fiber.m_castShadows);
    EXPECT_LE(fiber.m_shadowShellCount, fiber.m_shellCount);
    EXPECT_EQ(fiber.m_bladeSegments, 6);
    EXPECT_EQ(fiber.m_shadowBladeSegments, 0);
}

/// @brief Rejects wrong parameter arity.
TEST_F(FiberTest, RejectsWrongParameterArity)
{
    asset::MaterialAssetAuthoring material;
    material.params["fiberLength"] = {1.0f, 2.0f};
    material.params["tipColor"] = {1.0f};
    const auto settings = asset::ResolveFiberMaterial(material);
    const auto defaults = asset::ResolveFiberMaterial(nullptr);
    EXPECT_FLOAT_EQ(settings.m_length, defaults.m_length);
    EXPECT_FLOAT_EQ(settings.m_tipColor.y, defaults.m_tipColor.y);
}

/// @brief Builds boundary fins with fixed roots and unit height tips.
TEST_F(FiberTest, BuildsBoundaryFinsWithFixedRootsAndUnitHeightTips)
{
    const auto mesh = FiberTriangle();
    renderer::FiberFinMesh fins;
    ASSERT_TRUE(renderer::BuildFiberFins(mesh, fins));
    EXPECT_EQ(fins.m_vertices.size(), 30u);
    EXPECT_EQ(fins.m_indices.size(), 72u);
    for (size_t edge = 0; edge < 3; ++edge) {
        EXPECT_FLOAT_EQ(fins.m_vertices[edge * 10].m_height, 0.0f);
        EXPECT_FLOAT_EQ(fins.m_vertices[edge * 10 + 8].m_height, 1.0f);
        EXPECT_VEC3_NEAR(fins.m_vertices[edge * 10].m_position,
                         fins.m_vertices[edge * 10 + 8].m_position, 1.0e-6f);
    }
    for (auto index : fins.m_indices) EXPECT_LT(index, fins.m_vertices.size());
}

/// @brief Welds UV seams without duplicating shared edges.
TEST_F(FiberTest, WeldsUvSeamsWithoutDuplicatingSharedEdges)
{
    auto mesh = FiberTriangle();
    mesh.cpuVertices.push_back(mesh.cpuVertices[1]);
    mesh.cpuVertices.push_back(mesh.cpuVertices[2]);
    mesh.cpuVertices.push_back(mesh.cpuVertices[0]);
    mesh.cpuVertices[3].uv = {0.7f, 0.8f};
    mesh.cpuVertices[4].uv = {0.1f, 0.2f};
    mesh.cpuVertices[5].position = {1, 0, 1};
    mesh.cpuIndices.insert(mesh.cpuIndices.end(), {3, 4, 5});
    renderer::FiberFinMesh fins;
    ASSERT_TRUE(renderer::BuildFiberFins(mesh, fins));
    EXPECT_EQ(fins.m_vertices.size(), 50u);
    EXPECT_EQ(fins.m_indices.size(), 120u);
}

/// @brief Keeps output when indices are invalid.
TEST_F(FiberTest, KeepsOutputWhenIndicesAreInvalid)
{
    auto mesh = FiberTriangle();
    mesh.cpuIndices[1] = 99;
    renderer::FiberFinMesh fins;
    fins.m_indices = {17};
    EXPECT_FALSE(renderer::BuildFiberFins(mesh, fins));
    ASSERT_EQ(fins.m_indices.size(), 1u);
    EXPECT_EQ(fins.m_indices[0], 17u);
}

/// @brief Rejects non manifold edges and non-finite positions.
TEST_F(FiberTest, RejectsNonManifoldEdgesAndNonFinitePositions)
{
    auto mesh = FiberTriangle();
    mesh.cpuIndices = {0, 2, 1, 0, 2, 1, 0, 2, 1};
    renderer::FiberFinMesh fins;
    EXPECT_FALSE(renderer::BuildFiberFins(mesh, fins));
    mesh = FiberTriangle();
    mesh.cpuVertices[0].position.x = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(renderer::BuildFiberFins(mesh, fins));
}

/// @brief Skips degenerate faces and rejects skinned input.
TEST_F(FiberTest, SkipsDegenerateFacesAndRejectsSkinnedInput)
{
    auto mesh = FiberTriangle();
    mesh.cpuIndices = {0, 0, 0};
    renderer::FiberFinMesh fins;
    ASSERT_TRUE(renderer::BuildFiberFins(mesh, fins));
    EXPECT_TRUE(fins.m_vertices.empty());
    mesh = FiberTriangle();
    mesh.isSkinned = true;
    EXPECT_FALSE(renderer::BuildFiberFins(mesh, fins));
}

/// @brief Preserves fiber modes and material through scene save.
TEST_F(FiberTest, PreservesFiberModesAndMaterialThroughSceneSave)
{
    testkit::TempDir temp{"fiber"};
    ASSERT_TRUE(temp.IsValid());
    scene::Scene source;
    auto& go = source.CreateGameObject("FiberSurface");
    auto& fiber = go.AddComponent<scene::FiberComponent>();
    fiber.m_mode = scene::FiberRenderMode::HYBRID;
    fiber.m_shellCount = 37;
    fiber.m_enabled = false;
    fiber.m_motionHistories.emplace_back();
    fiber.m_motionHistories.back().Advance(42, renderer::FiberDeformationState{});
    fiber.m_materialPath = "guid:739d861ca4e047919d17c941c10191c8|Assets/Materials/Fiber/Grass.mat";
    fiber.m_shadowShellCount = 3;
    fiber.m_castShadows = false;
    fiber.m_colorTint = {0.5f, 0.25f, 1.0f};
    fiber.m_lengthScale = 1.5f;
    fiber.m_densityScale = 0.5f;
    fiber.m_clumpingScale = 2.0f;
    fiber.m_maskPath = "Assets/Textures/FurMask.png";
    const auto path = temp.File("fiber.scene").generic_string();
    ASSERT_TRUE(scene::SceneSerializer::Save(source, path));
    const auto restored = scene::SceneSerializer::Load(path, nullptr);
    ASSERT_NE(restored, nullptr);
    const auto entities = restored->GetEntities<scene::FiberComponent>();
    ASSERT_EQ(entities.size(), 1u);
    const auto* loaded = restored->GetComponent<scene::FiberComponent>(entities[0]);
    ASSERT_NE(loaded, nullptr);
    EXPECT_EQ(loaded->m_mode, scene::FiberRenderMode::HYBRID);
    EXPECT_EQ(loaded->m_shellCount, 37);
    EXPECT_FALSE(loaded->m_enabled);
    EXPECT_TRUE(loaded->m_motionHistories.empty());
    EXPECT_EQ(loaded->m_materialPath, fiber.m_materialPath);
    EXPECT_EQ(loaded->m_shadowShellCount, 3);
    EXPECT_FALSE(loaded->m_castShadows);
    EXPECT_VEC3_NEAR(loaded->m_colorTint, fiber.m_colorTint, 1.0e-6f);
    EXPECT_FLOAT_EQ(loaded->m_lengthScale, 1.5f);
    EXPECT_FLOAT_EQ(loaded->m_densityScale, 0.5f);
    EXPECT_FLOAT_EQ(loaded->m_clumpingScale, 2.0f);
    EXPECT_EQ(loaded->m_maskPath, fiber.m_maskPath);

    std::string legacyText;
    ASSERT_TRUE(util::file_io::ReadText(path, legacyText));
    const std::string shadowFlag = "castShadows = false";
    const auto shadowFlagAt = legacyText.find(shadowFlag);
    ASSERT_NE(shadowFlagAt, std::string::npos);
    legacyText.erase(shadowFlagAt, shadowFlag.size());
    ASSERT_TRUE(util::file_io::WriteText(path, legacyText));
    const auto legacy = scene::SceneSerializer::Load(path, nullptr);
    ASSERT_NE(legacy, nullptr);
    const auto legacyEntities = legacy->GetEntities<scene::FiberComponent>();
    ASSERT_EQ(legacyEntities.size(), 1u);
    EXPECT_TRUE(legacy->GetComponent<scene::FiberComponent>(legacyEntities[0])->m_castShadows);
}

/// @brief Advances wind history even when world is static.
TEST_F(FiberTest, AdvancesWindHistoryEvenWhenWorldIsStatic)
{
    renderer::FiberMotionHistory history;
    renderer::FiberDeformationState state;
    state.m_time = 1.0f;
    state.m_wind = {1.0f, 0.0f, 0.0f};
    history.Advance(10, state);
    EXPECT_FALSE(history.m_valid);
    state.m_time = 2.0f;
    state.m_wind = {2.0f, 0.0f, 0.0f};
    history.Advance(11, state);
    EXPECT_TRUE(history.m_valid);
    EXPECT_FLOAT_EQ(history.m_previous.m_time, 1.0f);
    EXPECT_FLOAT_EQ(history.m_previous.m_wind.x, 1.0f);
    EXPECT_FLOAT_EQ(history.m_current.m_wind.x, 2.0f);
}

/// @brief Does not advance history twice in one frame.
TEST_F(FiberTest, DoesNotAdvanceHistoryTwiceInOneFrame)
{
    renderer::FiberMotionHistory history;
    renderer::FiberDeformationState state;
    state.m_time = 1.0f;
    history.Advance(1, state);
    state.m_time = 2.0f;
    history.Advance(2, state);
    state.m_time = 3.0f;
    history.Advance(2, state);
    EXPECT_TRUE(history.m_valid);
    EXPECT_FLOAT_EQ(history.m_previous.m_time, 1.0f);
    EXPECT_FLOAT_EQ(history.m_current.m_time, 2.0f);
}

/// @brief Resets history after gap rewind and topology changes.
TEST_F(FiberTest, ResetsHistoryAfterGapRewindAndTopologyChanges)
{
    renderer::FiberMotionHistory history;
    renderer::FiberDeformationState state;
    state.m_time = 1.0f;
    history.Advance(1, state);
    history.Advance(3, state);
    EXPECT_FALSE(history.m_valid);
    state.m_time = 0.0f;
    history.Advance(4, state);
    EXPECT_FALSE(history.m_valid);
    state.m_mode = 2;
    history.Advance(5, state);
    EXPECT_FALSE(history.m_valid);
    state.m_shellCount = 64;
    history.Advance(6, state);
    EXPECT_FALSE(history.m_valid);
    history.Advance(7, state);
    EXPECT_TRUE(history.m_valid);
    history.Advance(1, state);
    EXPECT_FALSE(history.m_valid);
}

/// @brief Keeps independent view history.
TEST_F(FiberTest, KeepsIndependentViewHistory)
{
    renderer::FiberMotionHistory first;
    renderer::FiberMotionHistory second;
    renderer::FiberDeformationState state;
    state.m_time = 1.0f;
    first.Advance(1, state);
    state.m_time = 2.0f;
    second.Advance(2, state);
    first.Advance(2, state);
    EXPECT_TRUE(first.m_valid);
    EXPECT_FALSE(second.m_valid);
    EXPECT_FLOAT_EQ(first.m_previous.m_time, 1.0f);
    EXPECT_FLOAT_EQ(second.m_previous.m_time, 2.0f);
}

/// @brief Carries bone weights into every fin height.
TEST_F(FiberTest, CarriesBoneWeightsIntoEveryFinHeight)
{
    auto mesh=FiberTriangle();
    mesh.isSkinned=true;
    for (const auto& vertex:mesh.cpuVertices) {
        renderer::SkinnedVertex skinned;
        skinned.position=vertex.position;
        skinned.normal=vertex.normal;
        skinned.boneIndices[0]=7;
        skinned.boneWeights[0]=0.75f;
        skinned.boneIndices[1]=9;
        skinned.boneWeights[1]=0.25f;
        mesh.cpuSkinnedVertices.push_back(skinned);
    }
    renderer::FiberFinMesh fins;
    ASSERT_TRUE(renderer::BuildFiberFins(mesh,fins));
    ASSERT_FALSE(fins.m_vertices.empty());
    for (const auto& vertex:fins.m_vertices) {
        EXPECT_EQ(vertex.m_boneIndices[0],7u);
        EXPECT_EQ(vertex.m_boneIndices[1],9u);
        EXPECT_FLOAT_EQ(vertex.m_boneWeights[0],0.75f);
        EXPECT_FLOAT_EQ(vertex.m_boneWeights[1],0.25f);
    }
}

/// @brief Builds continuous blades over triangle interior.
TEST_F(FiberTest, BuildsContinuousBladesOverTriangleInterior)
{
    const auto mesh=FiberTriangle();
    std::vector<renderer::FiberBladeRoot> blades;
    ASSERT_TRUE(renderer::BuildFiberBlades(mesh,40,0.02f,17,blades));
    ASSERT_EQ(blades.size(),20u);
    for (const auto& blade:blades) {
        EXPECT_GT(blade.m_position.x,0.0f);
        EXPECT_GT(blade.m_position.z,0.0f);
        EXPECT_LT(blade.m_position.x+blade.m_position.z,1.0f);
        EXPECT_GE(blade.m_height,0.65f);
        EXPECT_LE(blade.m_height,1.0f);
        EXPECT_GE(blade.m_rank,0.0f);
        EXPECT_LT(blade.m_rank,1.0f);
        // 2 枚のリボンは法線に直交する十字で、幅の半分の長さを持つ。
        EXPECT_NEAR(blade.m_side0.Length(),0.01f,1.0e-5f);
        EXPECT_NEAR(blade.m_side1.Length(),0.01f,1.0e-5f);
        EXPECT_NEAR(math::Vector3::Dot(blade.m_side0,blade.m_side1),0.0f,1.0e-6f);
        EXPECT_NEAR(math::Vector3::Dot(blade.m_side0,blade.m_normal),0.0f,1.0e-6f);
    }
    std::vector<renderer::FiberBladeRoot> again;
    ASSERT_TRUE(renderer::BuildFiberBlades(mesh,40,0.02f,17,again));
    ASSERT_EQ(again.size(),blades.size());
    for (size_t i=0;i<blades.size();++i)
        EXPECT_EQ(std::memcmp(&blades[i],&again[i],sizeof(renderer::FiberBladeRoot)),0);
    // GPU へ送るのは 1 葉 64 バイト。以前の 28 頂点 + 72 インデックス (3312 バイト) を CPU で作らない。
    EXPECT_EQ(sizeof(renderer::FiberBladeRoot),64u);
}

/// @brief Vertex alpha density keeps white mesh roots identical.
TEST_F(FiberTest, VertexAlphaDensityKeepsWhiteMeshRootsIdentical)
{
    const auto mesh=FiberTriangle();
    std::vector<renderer::FiberBladeRoot> legacy;
    std::vector<renderer::FiberBladeRoot> flagOff;
    std::vector<renderer::FiberBladeRoot> flagOn;
    ASSERT_TRUE(renderer::BuildFiberBlades(mesh,40,0.02f,17,legacy));
    ASSERT_TRUE(renderer::BuildFiberBlades(mesh,40,0.02f,17,flagOff,false));
    ASSERT_TRUE(renderer::BuildFiberBlades(mesh,40,0.02f,17,flagOn,true));
    ASSERT_EQ(flagOff.size(),legacy.size());
    ASSERT_EQ(flagOn.size(),legacy.size()) << "A = 1 の面では棄却の乱数を引かない";
    for (size_t i=0;i<legacy.size();++i) {
        EXPECT_EQ(std::memcmp(&legacy[i],&flagOff[i],sizeof(renderer::FiberBladeRoot)),0);
        EXPECT_EQ(std::memcmp(&legacy[i],&flagOn[i],sizeof(renderer::FiberBladeRoot)),0);
    }
}

/// @brief Vertex alpha density drops blades where alpha is zero.
TEST_F(FiberTest, VertexAlphaDensityDropsBladesWhereAlphaIsZero)
{
    auto mesh=FiberTriangle();
    for (auto& vertex:mesh.cpuVertices) vertex.color.w=0.0f;
    std::vector<renderer::FiberBladeRoot> blades;
    ASSERT_TRUE(renderer::BuildFiberBlades(mesh,40,0.02f,17,blades,true));
    EXPECT_TRUE(blades.empty());
    std::vector<renderer::FiberBladeRoot> ignored;
    ASSERT_TRUE(renderer::BuildFiberBlades(mesh,40,0.02f,17,ignored,false));
    EXPECT_EQ(ignored.size(),20u) << "フラグが false なら A を読まない";
}

/// @brief Rejects invalid blade input without replacing output.
TEST_F(FiberTest, RejectsInvalidBladeInputWithoutReplacingOutput)
{
    auto mesh=FiberTriangle();
    std::vector<renderer::FiberBladeRoot> output(1);
    output[0].m_rank=0.25f;
    EXPECT_FALSE(renderer::BuildFiberBlades(mesh,100000,0.02f,1,output));
    EXPECT_FALSE(renderer::BuildFiberBlades(mesh,10,std::numeric_limits<float>::quiet_NaN(),1,output));
    mesh.cpuIndices[0]=99;
    EXPECT_FALSE(renderer::BuildFiberBlades(mesh,10,0.02f,1,output));
    ASSERT_EQ(output.size(),1u);
    EXPECT_FLOAT_EQ(output[0].m_rank,0.25f);
}

/// @brief Distance LOD is bounded and monotonic.
TEST_F(FiberTest, DistanceLodIsBoundedAndMonotonic)
{
    int last=64;
    for (int distance=0;distance<=60;++distance) {
        const int count=renderer::FiberLodShellCount(64,8,static_cast<float>(distance),8,40);
        EXPECT_LE(count,last);
        EXPECT_GE(count,8);
        last=count;
    }
    EXPECT_EQ(renderer::FiberLodShellCount(64,8,0,8,40),64);
    EXPECT_EQ(renderer::FiberLodShellCount(64,8,40,8,40),8);
    EXPECT_EQ(renderer::FiberLodShellCount(0,90,10,10,10),1);
}

/// @brief Contact counts stop at the last slot that can still bend.
TEST_F(FiberTest, ContactCountsStopAtTheLastSlotThatCanStillBend)
{
    renderer::FiberContactCB data;
    renderer::UpdateFiberContactCounts(data, 10.0f);
    EXPECT_EQ(data.m_count, 0u) << "接触が無いシーンでは頂点ごとの走査を 1 回もしない";
    EXPECT_EQ(data.m_previousCount, 0u);

    // 枠 0 は回復済み、枠 2 は回復中、枠 5 はまだ発生していない。
    data.m_centers[0] = { 0, 0, 0, 1 };
    data.m_times[0] = { 1.0f, 1.0f, 2.0f, 0 };
    data.m_centers[2] = { 0, 0, 0, 1 };
    data.m_times[2] = { 9.5f, 1.0f, 2.0f, 0 };
    data.m_centers[5] = { 0, 0, 0, 1 };
    data.m_times[5] = { 11.0f, 1.0f, 2.0f, 0 };
    data.m_centers[32 + 7] = { 0, 0, 0, 1 };
    data.m_times[32 + 7] = { 0.0f, 1.0f, 0.05f, 0 };
    renderer::UpdateFiberContactCounts(data, 10.0f);
    EXPECT_EQ(data.m_count, 3u);
    // 前フレームは評価時刻が履歴でずれるので、回復済みでも半径を持つ枠までは走査する。
    EXPECT_EQ(data.m_previousCount, 8u);

    data.m_times[2].x = 7.0f;
    renderer::UpdateFiberContactCounts(data, 10.0f);
    EXPECT_EQ(data.m_count, 0u) << "回復しきった枠だけなら走査しない";
}

/// @brief Saves blade terrain LOD and interactor settings.
TEST_F(FiberTest, SavesBladeTerrainLodAndInteractorSettings)
{
    testkit::TempDir temp{"fiber-blade"};
    ASSERT_TRUE(temp.IsValid());
    scene::Scene source;
    auto& go=source.CreateGameObject("BladePatch");
    auto& fiber=go.AddComponent<scene::FiberComponent>();
    fiber.m_mode=scene::FiberRenderMode::BLADE;
    fiber.m_distanceLod=true;
    fiber.m_bladeDensity=600;
    fiber.m_bladeWidth=0.025f;
    fiber.m_bladeSegments=3;
    fiber.m_terrainSparseLodStart=25.0f;
    fiber.m_shadowBladeSegments=0;
    fiber.m_terrainPatchCells=3;
    fiber.m_terrainLayer=2;
    fiber.m_terrainLayerThreshold=0.6f;
    fiber.m_flowChannels=0b101;
    auto& actor=go.AddComponent<scene::FiberInteractorComponent>();
    actor.m_useCollider=false;
    actor.m_radius=0.7f;
    actor.m_recoverySeconds=3;
    const auto path=temp.File("blade.scene").generic_string();
    ASSERT_TRUE(scene::SceneSerializer::Save(source,path));
    auto restored=scene::SceneSerializer::Load(path, nullptr);
    ASSERT_NE(restored,nullptr);
    const auto entities=restored->GetEntities<scene::FiberComponent>();
    ASSERT_EQ(entities.size(),1u);
    const auto* loaded=restored->GetComponent<scene::FiberComponent>(entities[0]);
    ASSERT_NE(loaded,nullptr);
    EXPECT_EQ(loaded->m_mode,scene::FiberRenderMode::BLADE);
    EXPECT_TRUE(loaded->m_distanceLod);
    EXPECT_FLOAT_EQ(loaded->m_bladeDensity,600);
    EXPECT_EQ(loaded->m_bladeSegments,3);
    EXPECT_FLOAT_EQ(loaded->m_terrainSparseLodStart,25.0f);
    EXPECT_EQ(loaded->m_shadowBladeSegments,0);
    EXPECT_EQ(loaded->m_terrainPatchCells,3);
    EXPECT_EQ(loaded->m_terrainLayer,2);
    EXPECT_FLOAT_EQ(loaded->m_terrainLayerThreshold,0.6f);
    EXPECT_EQ(loaded->m_flowChannels,0b101);
    EXPECT_EQ(scene::FiberComponent{}.m_flowChannels,-1);
    EXPECT_EQ(scene::FiberComponent{}.m_terrainLayer,-1) << "既定は地形全体";
    EXPECT_FLOAT_EQ(scene::FiberComponent{}.m_terrainLayerThreshold,0.25f);
    const auto* contact=restored->GetComponent<scene::FiberInteractorComponent>(entities[0]);
    ASSERT_NE(contact,nullptr);
    EXPECT_FALSE(contact->m_useCollider);
    EXPECT_TRUE(scene::FiberInteractorComponent{}.m_useCollider);
    EXPECT_FLOAT_EQ(contact->m_radius,0.7f);
    EXPECT_FLOAT_EQ(contact->m_recoverySeconds,3);
}


/// @brief Project appearance keeps typed extensions through material save reload.
TEST_F(FiberTest, ProjectAppearanceKeepsTypedExtensionsThroughMaterialSaveReload)
{
    testkit::TempDir temp{"fiber-project-appearance"};
    ASSERT_TRUE(temp.IsValid());
    asset::MaterialAssetAuthoring values;
    values.shaderPath = "Assets/Shaders/MyFiber/MyGrass.hlsl";
    values.params["accentColor"] = {0.15f, 0.45f, 0.8f, 1.0f};
    values.params["patternScale"] = {6.5f};
    values.integerParams["colorBands"] = {3};
    values.integerParams["enablePattern"] = {1};
    values.textures["albedo"] = "Assets/Textures/MyPattern.png";
    values.textures["tex5"] = "Assets/Textures/GeometryMask.png";
    const auto path = temp.File("ProjectFiber.mat").generic_string();
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, values));
    asset::MaterialAssetAuthoring loaded;
    ASSERT_TRUE(asset::LoadMaterialAssetFromFile(path, loaded));
    EXPECT_EQ(loaded.shaderPath, values.shaderPath);
    EXPECT_EQ(loaded.params.at("accentColor"), values.params.at("accentColor"));
    // 小さな整数は正確に表現できるので params に正規化し、後段のリフレクションで UInt と Bool を復元する。
    ASSERT_TRUE(loaded.params.contains("colorBands"));
    ASSERT_TRUE(loaded.params.contains("enablePattern"));
    EXPECT_EQ(loaded.params.at("colorBands"), std::vector<float>{3.0f});
    EXPECT_EQ(loaded.params.at("enablePattern"), std::vector<float>{1.0f});
    EXPECT_EQ(loaded.textures.at("albedo"), values.textures.at("albedo"));
    EXPECT_EQ(loaded.textures.at("tex5"), values.textures.at("tex5"));
    renderer::ShaderDescriptor descriptor;
    descriptor.cbufferSize = 176;
    renderer::ShaderVarDesc color;
    color.name = "accentColor";
    color.offset = 128;
    color.size = 16;
    color.columns = 4;
    color.varClass = renderer::ShaderVarClass::Vector;
    descriptor.vars.push_back(color);
    renderer::ShaderVarDesc bands;
    bands.name = "colorBands";
    bands.offset = 152;
    bands.size = 4;
    bands.varType = renderer::ShaderVarType::UInt;
    descriptor.vars.push_back(bands);
    renderer::ShaderVarDesc enabled = bands;
    enabled.name = "enablePattern";
    enabled.offset = 156;
    enabled.varType = renderer::ShaderVarType::Bool;
    descriptor.vars.push_back(enabled);
    std::vector<uint8_t> bytes(176);
    asset::InitDefaultMaterialParams(descriptor, bytes);
    asset::ApplyMaterialAssetParams(loaded, descriptor, bytes);
    uint32_t bandValue = 0, enabledValue = 0;
    std::memcpy(&bandValue, bytes.data() + 152, 4);
    std::memcpy(&enabledValue, bytes.data() + 156, 4);
    EXPECT_EQ(bandValue, 3u);
    EXPECT_EQ(enabledValue, 1u);
    EXPECT_EQ(bytes[0], 0u);
}

/// @brief Project appearance geometry contract requires complete hybrid and rejects wrong shape.
TEST_F(FiberTest, ProjectAppearanceGeometryContractRequiresCompleteHybridAndRejectsWrongShape)
{
    using renderer::ShaderVertexContract;
    using renderer::FiberRenderMode;
    EXPECT_TRUE(renderer::MatchesFiberAppearance(ShaderVertexContract::FIBER_SHELL, FiberRenderMode::SHELL));
    EXPECT_TRUE(renderer::MatchesFiberAppearance(ShaderVertexContract::FIBER_FIN, FiberRenderMode::FIN));
    EXPECT_TRUE(renderer::MatchesFiberAppearance(ShaderVertexContract::FIBER_BLADE, FiberRenderMode::BLADE));
    EXPECT_FALSE(renderer::MatchesFiberAppearance(ShaderVertexContract::FIBER_SHELL, FiberRenderMode::HYBRID));
    EXPECT_TRUE(renderer::MatchesFiberAppearance(ShaderVertexContract::FIBER_SHELL, FiberRenderMode::HYBRID, true));
    EXPECT_FALSE(renderer::MatchesFiberAppearance(ShaderVertexContract::FIBER_FIN, FiberRenderMode::HYBRID, true));
    EXPECT_FALSE(renderer::MatchesFiberAppearance(ShaderVertexContract::FIBER_BLADE, FiberRenderMode::SHELL));
    EXPECT_FALSE(renderer::MatchesFiberAppearance(ShaderVertexContract::STANDARD_SURFACE, FiberRenderMode::BLADE));
}


/// @brief Project family rejects different extended fields and texture bindings.
TEST_F(FiberTest, ProjectFamilyRejectsDifferentExtendedFieldsAndTextureBindings)
{
    renderer::ShaderDescriptor shell;
    shell.cbufferSize = 160;
    shell.textureMaskOffset = 128;
    renderer::ShaderVarDesc field;
    field.name = "accentColor";
    field.offset = 128;
    field.size = 16;
    field.columns = 4;
    field.varClass = renderer::ShaderVarClass::Vector;
    shell.vars.push_back(field);
    shell.textures.push_back({"texAlbedoIndex", 0, 144});
    auto companion = shell;
    EXPECT_TRUE(renderer::HaveMatchingFiberMaterialLayouts(shell, companion));
    companion.vars.front().offset = 144;
    EXPECT_FALSE(renderer::HaveMatchingFiberMaterialLayouts(shell, companion));
    companion = shell;
    companion.vars.front().varType = renderer::ShaderVarType::UInt;
    EXPECT_FALSE(renderer::HaveMatchingFiberMaterialLayouts(shell, companion));
    companion = shell;
    companion.textures.front().constantOffset = 148;
    EXPECT_FALSE(renderer::HaveMatchingFiberMaterialLayouts(shell, companion));
    companion = shell;
    companion.textureMaskOffset = 132;
    EXPECT_FALSE(renderer::HaveMatchingFiberMaterialLayouts(shell, companion));
    companion = shell;
    companion.cbufferSize = 176;
    EXPECT_FALSE(renderer::HaveMatchingFiberMaterialLayouts(shell, companion));
}

} /// @note namespace fbzz::tests
