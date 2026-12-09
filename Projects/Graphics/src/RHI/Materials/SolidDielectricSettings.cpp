/// @file    SolidDielectricSettings.cpp
/// @brief   誘電体設定の厳密な等価比較。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Materials/SolidDielectricSettings.hpp>
#include <bit>
#include <cstdint>

namespace fbzz::renderer {
namespace {

/// @note ビット列で比べ、微小な材質変更も検出する。
// 2 つの float を、ビット列が完全に同じかどうかで比べる。
// 通常の == だと NaN や +0/-0 の扱いが特殊なので、ビット単位で比べて「設定が変わったか」を取りこぼさないようにしている。
bool EqualFloat(float left, float right)
{
    return std::bit_cast<uint32_t>(left) == std::bit_cast<uint32_t>(right);
}

} // namespace

// 固体の誘電体 (ガラスのような透ける材質) の設定が、すべて同じ値かどうかを調べる。
// 材質が変わったかを見て、描画に使う内部データを作り直すか決めるときなどに使う。
// どれか 1 項目でもビットが違えば、微小な差でも「違う」と判定する。
bool SolidDielectricSettings::operator==(const SolidDielectricSettings& other) const
{
    return EqualFloat(transmission, other.transmission) && EqualFloat(ior, other.ior)
        && EqualFloat(attenuationColor.x, other.attenuationColor.x)
        && EqualFloat(attenuationColor.y, other.attenuationColor.y)
        && EqualFloat(attenuationColor.z, other.attenuationColor.z)
        && EqualFloat(attenuationDistance, other.attenuationDistance) && thinWalled == other.thinWalled;
}

} // namespace fbzz::renderer
