/// @file    RenderTargetStore.hpp
/// @brief   描画先の窓口: 描画先・キューブマップ・計算テクスチャ・動的テクスチャの生成と、色・深度のテクスチャの引き当て。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ResourceManager が 1 つだけ持ち、`resources.RenderTargets()` で引く。解決と返却 (Get / Release) は登録簿にある。
/// @note 描画先の色・深度 SRV ラッパーはテクスチャのプールへ登録し、描画先を返すときに登録簿が一緒に返す。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/Format.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <cstdint>

namespace fbzz::renderer {

class ResourceManager;
class ResourceRegistry;

/// @brief 描画先と、GPU が書き込むテクスチャを生成する窓口。
class RenderTargetStore {
public:
    /// @param[in] manager この窓口を持つ ResourceManager。構築中でもよい。
    FBZZ_GRAPHICS_API explicit RenderTargetStore(ResourceManager& manager);
    RenderTargetStore(const RenderTargetStore&) = delete;
    RenderTargetStore& operator=(const RenderTargetStore&) = delete;

    /// @name 描画先
    /// @{
    /// @note 形式と深度の有無を明示して生成する。
    /// @note colorCount = 0 は深度専用。withDepth = false かつ colorCount = 0 は作れない。
    FBZZ_GRAPHICS_API ResourceHandle<RenderTargetTag> Create(uint32_t width, uint32_t height,
                                                             const RenderTargetDesc& desc,
                                                             Where where = Where::current());
    /// @note 従来どおり RGBA16F + 深度付きで生成する短縮形。
    FBZZ_GRAPHICS_API ResourceHandle<RenderTargetTag> Create(uint32_t width, uint32_t height, uint32_t colorCount = 1,
                                                             Where where = Where::current());
    /// @note 6 面キューブマップ描画先を生成する (空連動 IBL の SkyCapture 用)。
    /// @note 面の描画は IRenderer::SetRenderTargetFace、サンプリングは GetCubemapTexture() で取得した
    /// @note TextureTag を DrawCall.textures[] へ束縛して行う。未対応バックエンドでは Null を返す。
    FBZZ_GRAPHICS_API ResourceHandle<RenderTargetTag> CreateCubemap(uint32_t size, uint32_t mipCount = 1,
                                                                    Where where = Where::current());
    /// @}

    /// @name 描画先の色・深度のテクスチャ
    /// @{
    /// @brief 描画先の index 番目の色を SRV として引く。描画先が無効・index が範囲外なら無効ハンドル。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<TextureTag> GetColorTexture(ResourceHandle<RenderTargetTag> rt,
                                                                               uint32_t index = 0) const;
    /// @brief 描画先の深度を SRV として引く。深度を持たない描画先・キューブマップは無効ハンドル。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<TextureTag> GetDepthTexture(ResourceHandle<RenderTargetTag> rt) const;
    /// @note キューブマップ描画先の TextureCube SRV ハンドル (CreateCubemap で作った描画先用)。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<TextureTag> GetCubemapTexture(ResourceHandle<RenderTargetTag> rt) const;
    /// @}

    /// @name GPU が書くテクスチャ
    /// @{
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> CreateComputeTexture(uint32_t width, uint32_t height,
                                                                      Where where = Where::current());
    /// @note CS が RWTexture3D として書き、後段が Texture3D として読むボリューム (フロクセル霧)。
    /// @note 未対応バックエンドでは Null ハンドルが返る。呼び出し側は機能ごと落とすこと。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> CreateComputeTexture3D(uint32_t width, uint32_t height, uint32_t depth,
                                                                        Where where = Where::current());
    /// @note CPU から矩形単位で書き換えられるテクスチャ (ゼロクリア済み) を作る。
    /// @note 更新は Get(handle)->UpdateRegion(...) で行う。フォントの動的アトラスが使う。
    /// @note 未対応バックエンドでは Null ハンドルが返る。
    FBZZ_GRAPHICS_API ResourceHandle<TextureTag> CreateDynamicTexture(uint32_t width, uint32_t height,
                                                                      DynamicTextureFormat format,
                                                                      Where where = Where::current());
    /// @}

private:
    ResourceRegistry& m_registry; ///< 描画先とテクスチャのプール・色と深度の表・renderer を持つ登録簿。
};

} // namespace fbzz::renderer
