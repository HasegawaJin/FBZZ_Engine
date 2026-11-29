/// @file    ControlPointInternals.hpp
/// @brief   制御点の各用途で共有する変更署名と配列編集。
/// @author  Hasegawa Jin
/// @date    2026-11-28
#pragma once

#include <Engine/Reflection/Reflection.hpp>
#include <Engine/Scene/ControlPoints/ControlPointModes.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace fbzz::scene::control_point_detail {

inline constexpr std::uint64_t FNV_OFFSET = 14695981039346656037ull;
inline constexpr std::uint64_t FNV_PRIME = 1099511628211ull;

inline void HashByte(std::uint64_t& hash, std::uint8_t value)
{
    hash = (hash ^ value) * FNV_PRIME;
}

/// @note バイト順と浮動小数点のビットパターンは既存のベイク済み署名との照合に使う。
template<class T>
void HashValue(std::uint64_t& hash, const T& value)
{
    static_assert(std::is_trivially_copyable_v<T>);
    for (const auto byte : std::as_bytes(std::span{&value, std::size_t{1}})) {
        HashByte(hash, std::to_integer<std::uint8_t>(byte));
    }
}

inline void HashString(std::uint64_t& hash, std::string_view value)
{
    HashValue(hash, static_cast<std::uint64_t>(value.size()));
    for (unsigned char byte : value) {
        HashByte(hash, byte);
    }
}

inline void HashFloat(std::uint64_t& hash, float value)
{
    HashValue(hash, std::bit_cast<std::uint32_t>(value));
}

inline void HashVector(std::uint64_t& hash, const math::Vector3& value)
{
    HashFloat(hash, value.x);
    HashFloat(hash, value.y);
    HashFloat(hash, value.z);
}

[[nodiscard]] inline bool IsKnownSourceMode(ControlPointSourceMode mode)
{
    return mode == ControlPointSourceMode::INLINE || mode == ControlPointSourceMode::POINT_OBJECTS;
}

[[nodiscard]] inline bool IsKnownRuntimeMode(ControlPointRuntimeMode mode)
{
    return mode == ControlPointRuntimeMode::LIVE || mode == ControlPointRuntimeMode::BAKED_STATIC;
}

[[nodiscard]] inline bool IsFinite(const math::Vector3& value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

/// @brief 反射経由で制御点一覧の行を読み書きし、削除と並べ替えを反映する。
/// @note 上限超過は呼び出し元で判定できるよう 1 行分だけ残す。
template<class T, class ReflectRow>
void ReflectRows(IReflector& reflector, const char* fieldName, std::vector<T>& values,
    std::size_t maximum, ReflectRow reflectRow)
{
    const std::size_t requested = reflector.BeginObjectList(fieldName, values.size());
    if (requested != values.size()) {
        values.resize((std::min)(requested, maximum + 1));
    }
    for (std::size_t index = 0; index < values.size(); ++index) {
        reflector.BeginObjectElement(index);
        reflectRow(values[index]);
        reflector.EndObjectElement();
    }

    const std::size_t removed = reflector.EndObjectList();
    if (removed < values.size()) {
        values.erase(values.begin() + static_cast<std::ptrdiff_t>(removed));
    }
    std::size_t from = 0;
    std::size_t to = 0;
    if (reflector.ObjectListMove(from, to) && from < values.size() && to < values.size() && from != to) {
        T moved = std::move(values[from]);
        values.erase(values.begin() + static_cast<std::ptrdiff_t>(from));
        values.insert(values.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
    }
}

} // namespace fbzz::scene::control_point_detail
