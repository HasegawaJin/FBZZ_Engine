/// @file    Material.hpp
/// @brief   シェーダー・テクスチャ・パラメータの束。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note シェーダーリフレクション駆動方式:
/// @note paramData  … CB_MATERIAL と同サイズの生バイト列。SyncMaterialSlotPrepared() が
/// @note MaterialAsset の params から ShaderDescriptor 経由で構築し、
/// @note Upload() が textureMask を書き込んで GPU へ転送する。
/// @note textures   … スロット番号でインデックス。ShaderDescriptor::textures に合わせる。
/// @note MaterialParams 構造体はなくなった。レイアウトは ShaderDescriptor が保証する。
#pragma once
#include <Graphics/Api.hpp>
#include "Graphics/RHI/Resources/ResourceHandle.hpp"
#include "Graphics/RHI/Shaders/ShaderDescriptor.hpp"
#include <Graphics/RHI/Materials/SolidDielectricSettings.hpp>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace fbzz::renderer {

class ResourceManager;

class Material {
public:
    Material() = default;
    /// @note paramsBuffer は Material が唯一の所有者。破棄時に返さないと、シーンの読み直し
    /// @note       (Play/Stop も通る) やマテリアル差し替えのたびに ConstantBuffer が ResourceManager
    /// @note       側へ取り残され積み上がる。
    FBZZ_GRAPHICS_API ~Material();
    /// @note コピー禁止: 値を複製するとハンドルまで複製され、片方の破棄でもう片方が
    /// @note       参照している ConstantBuffer が解放される。
    Material(const Material&) = delete;
    Material& operator=(const Material&) = delete;
    /// @brief 他の材質から GPU ハンドルを移し取る。
    /// @param[in,out] other 移動元。
    FBZZ_GRAPHICS_API Material(Material&& other) noexcept;
    /// @brief 他の材質から GPU ハンドルを移し取って代入する。
    /// @param[in,out] other 移動元。
    FBZZ_GRAPHICS_API Material& operator=(Material&& other) noexcept;

    ResourceHandle<ShaderTag>   shader;  ///< 材質が使うシェーダー。
    std::vector<ResourceHandle<TextureTag>> textures; ///< スロット番号でインデックス

    ResourceHandle<ConstantBufferTag> paramsBuffer;  ///< 材質パラメーターの定数バッファ。
    std::vector<uint8_t>              paramData; ///< CB_MATERIAL 生バイト列

    std::string shaderPath;  ///< シェーダーのアセットパス。
    SolidDielectricSettings dielectric;  ///< 誘電体 (固体) の質感設定。

    /// @note 設定だけを写した複製を作る。paramsBuffer は空のまま (次の Init が確保し直す)。
    /// @note コピーコンストラクタにしないのは、ConstantBuffer の所有者を 1 つに限るため。
    /// @note       複製が同じハンドルを持つと片方の破棄でもう片方の参照先が消える。
    [[nodiscard]] FBZZ_GRAPHICS_API Material CloneWithoutGpuResources() const;

    /// @note paramData のサイズが変わったとき、または paramsBuffer が無効なときに cbuffer を再作成する。
    /// @note where は既定のまま渡すこと。cbuffer の発生位置が «この Init» ではなく
    /// @note «どの経路の Material か» として記録される (理由は Where を参照)。
    FBZZ_GRAPHICS_API void Init(ResourceManager& resources, uint32_t cbufferSize, Where where = Where::current());

    /// @note textureMask を textures の有効性から計算して paramData に書き込み、GPU へ転送する。
    FBZZ_GRAPHICS_API void Upload(ResourceManager& resources, const ShaderDescriptor& desc,
                Where where = Where::current());

    /// @brief params を定数の新しい中身にする。前回転送した中身と同じなら、GPU への転送を省く。
    /// @param[in] resources GPU 資源の管理器。
    /// @param[in] desc 定数の配置を決めるシェーダーの記述子。
    /// @param[in,out] params 定数の中身。テクスチャの有無と番号は、この中で書き込む。
    /// @param[in] where 定数バッファを作った場所の記録。
    /// @note 前回の中身として paramData を使う。paramData を直接書き換えたときは Upload で転送すること。
    FBZZ_GRAPHICS_API void UploadIfChanged(ResourceManager& resources, const ShaderDescriptor& desc,
                std::span<uint8_t> params, Where where = Where::current());

private:
    /// @brief paramData を GPU の定数バッファへ転送する。
    void Transfer(ResourceManager& resources);

    ResourceHandle<ConstantBufferTag> m_sentBuffer; ///< いまの paramData を転送済みの定数バッファ。まだ転送していなければ無効。
};

} // namespace fbzz::renderer
