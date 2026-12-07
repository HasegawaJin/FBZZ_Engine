/// @file    SolidDielectricSettingsTests.cpp
/// @brief   材質が持つ誘電体設定の厳密な等価比較と、RT 側の表面入力 (SurfaceMaterialData) への写しを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Graphics/Features/RayTracing/Scene/SurfaceMaterialData.hpp>
#include <Graphics/RHI/Materials/SolidDielectricSettings.hpp>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace fbzz::tests {
namespace {

class SolidDielectricSettingsTest : public testkit::Fixture {};

/// @brief Settings compare equal field by field and detect every single change.
TEST_F(SolidDielectricSettingsTest, EqualityDetectsEveryFieldChange)
{
    const renderer::SolidDielectricSettings base;
    EXPECT_EQ(base, renderer::SolidDielectricSettings{});

    auto changed = base;
    changed.transmission = 1.0f;
    EXPECT_FALSE(changed == base);
    changed = base;
    changed.ior = 1.33f;
    EXPECT_FALSE(changed == base);
    changed = base;
    changed.attenuationColor.x = 0.5f;
    EXPECT_FALSE(changed == base);
    changed = base;
    changed.attenuationColor.y = 0.5f;
    EXPECT_FALSE(changed == base);
    changed = base;
    changed.attenuationColor.z = 0.5f;
    EXPECT_FALSE(changed == base);
    changed = base;
    changed.attenuationDistance = 2.0f;
    EXPECT_FALSE(changed == base);
    changed = base;
    changed.thinWalled = true;
    EXPECT_FALSE(changed == base);
}

/// @brief Equality compares bit patterns so a tiny change is detected and NaN equals itself.
TEST_F(SolidDielectricSettingsTest, EqualityComparesBitPatterns)
{
    renderer::SolidDielectricSettings left;
    renderer::SolidDielectricSettings right;
    right.ior = std::nextafter(left.ior, 2.0f);
    EXPECT_FALSE(left == right);

    left.attenuationDistance = std::numeric_limits<float>::quiet_NaN();
    right = left;
    EXPECT_TRUE(left == right);
}

/// @brief The constant surface resolver carries the material's dielectric settings into the ray surface.
TEST_F(SolidDielectricSettingsTest, ConstantSurfaceResolverCarriesTheDielectricSettings)
{
    std::array<uint8_t, 96> params{};
    renderer::SolidDielectricSettings glass;
    glass.transmission = 1.0f;
    glass.ior = 1.5f;
    const auto surface = renderer::ResolveConstantSurfaceMaterial(params, true, false, false, glass);
    EXPECT_EQ(surface.dielectric, glass);

    const auto opaque = renderer::ResolveConstantSurfaceMaterial(params, true);
    EXPECT_EQ(opaque.dielectric, renderer::SolidDielectricSettings{});
}

}
}
