/// @file    IAccelerationStructure.hpp
/// @brief   加速構造 (BLAS / TLAS) の GPU 資源のバックエンド非依存インターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ResourceManager が他の GPU 資源 (IBuffer・ITexture など) と同じ寿命規則でプールに持つための資源の型。
/// @note 構築の入力 (AccelerationStructureDesc) はレイトレーシング側 (RHI/Resources/AccelerationStructure.hpp) が定める。
#pragma once
#include <cstddef>
#include <cstdint>

namespace fbzz::renderer {

enum class AccelerationStructureKind : uint8_t {
    BOTTOM_LEVEL,
    TOP_LEVEL,
};

class IAccelerationStructure {
public:
    virtual ~IAccelerationStructure() = default;
    /// @brief 加速構造の種類を返す。
    [[nodiscard]] virtual AccelerationStructureKind GetKind() const = 0;
    /// @brief 加速構造のサイズ [byte] を返す。
    [[nodiscard]] virtual size_t GetSize() const = 0;
    /// @note True after a successful build recording; completion follows the renderer's queue order.
    [[nodiscard]] virtual bool IsBuilt() const = 0;
    /// @return Only a built TLAS exposes a shader-readable descriptor; otherwise UINT32_MAX.
    [[nodiscard]] virtual uint32_t GetBindlessIndex() const = 0;
};

} // namespace fbzz::renderer
