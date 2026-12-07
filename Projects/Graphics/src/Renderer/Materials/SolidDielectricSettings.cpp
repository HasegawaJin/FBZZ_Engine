/// @file    SolidDielectricSettings.cpp
/// @brief   誘電体設定の厳密な等価比較。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Renderer/Materials/SolidDielectricSettings.hpp>
#include <bit>
#include <cstdint>

namespace fbzz::renderer {
namespace {

/// @note ビット列で比べ、微小な材質変更も検出する。
bool EqualFloat(float left, float right)
{
    return std::bit_cast<uint32_t>(left) == std::bit_cast<uint32_t>(right);
}

} // namespace

bool SolidDielectricSettings::operator==(const SolidDielectricSettings& other) const
{
    return EqualFloat(transmission, other.transmission) && EqualFloat(ior, other.ior)
        && EqualFloat(attenuationColor.x, other.attenuationColor.x)
        && EqualFloat(attenuationColor.y, other.attenuationColor.y)
        && EqualFloat(attenuationColor.z, other.attenuationColor.z)
        && EqualFloat(attenuationDistance, other.attenuationDistance) && thinWalled == other.thinWalled;
}

} // namespace fbzz::renderer
