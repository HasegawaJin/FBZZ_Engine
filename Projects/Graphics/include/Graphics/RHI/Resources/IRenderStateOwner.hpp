/// @file    IRenderStateOwner.hpp
/// @brief   ResourceManager が保持する描画状態の持ち主への、RHI 側の窓口 (上位の層の型を RHI が知らないための境界)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 描画状態の実体 (RenderResources) は Features が定義し、RHI は破棄と返却の通知だけをこの窓口越しに行う。
/// @note       層の向きは Features → Frame → RHI の一方向 (Docs/design/graphics-library.md)。
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstdint>

namespace fbzz::renderer {

/// @brief ResourceManager が所有する描画状態。登録簿の Reset・終了で破棄され、資源の返却を通知される。
class IRenderStateOwner {
public:
    virtual ~IRenderStateOwner() = default;

    /// @brief ビュー所有者の破棄に合わせて、そのビューの描画資源を返す。
    /// @param[in] key ビューを識別するキー。
    virtual void ReleaseView(uint32_t key) = 0;

    /// @brief 出力先のレンダーターゲットの返却に合わせて、それを参照する描画資源を手放す。
    /// @param[in] output 返却されるレンダーターゲットのハンドル。
    virtual void ReleaseOutput(ResourceHandle<RenderTargetTag> output) = 0;
};

} // namespace fbzz::renderer
