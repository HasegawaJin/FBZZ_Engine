/// @file    RenderSceneMaterialResolver.hpp
/// @brief   ビューの抽出中だけ共有するマテリアルの能力・パラメーター・同期済みバインディング。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include "MaterialSlotSync.hpp"
#include <Engine/Asset/AssetCacheStamp.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Shaders/ShaderDescriptor.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <unordered_map>

namespace fbzz::scene::material_detail {
struct SlotRenderState;
}

namespace fbzz::scene::render_extraction_detail {

struct GBufferCopyField {
    size_t variableIndex = SIZE_MAX;
    uint32_t sourceOffset = 0, destinationOffset = 0, bytes = 0;
    bool writable = false;
};

/// @note 参照位置だけを保持し、使用時は現在の layout とコピー元のバイト範囲を照合する。
struct GBufferCopyPlan {
    std::array<GBufferCopyField, 15> fields{};

    explicit GBufferCopyPlan(const renderer::ShaderDescriptor& descriptor);

    bool Matches(const renderer::ShaderDescriptor& prepared, const renderer::ShaderDescriptor& current) const;

    void Copy(const std::vector<uint8_t>& source, std::array<uint8_t, 96>& output) const;
};

/// @note 材質原本の能力を共有し、スロット上書きと GPU のバインディングは現在のビューで解決する。
/// @brief 上書きのないアセット既定値のうち、テクスチャ要求を持つものを同じ抽出内で共有してよいか。
enum class TexturedDefaultSharing : uint8_t {
    Disallow, ///< テクスチャ付きの既定値は共有しない。
    Allow,    ///< テクスチャ付きの既定値も共有する。
};

class RenderMaterialResolver {
public:
    /// @param[in] resources 描画に使う資源の管理先。解決器より長く生きること。
    explicit RenderMaterialResolver(renderer::ResourceManager& resources);

    /// @brief スロットの設定と材質アセットだけで決まる描画状態を output へ書く。
    /// @param[in,out] slot 状態を求めるスロット。求めた結果を覚え、設定か材質アセットが変わるまで使い回す。
    /// @param[in,out] output 書き先。
    /// @param[in] useLoadedShader 描画対象ならロード済みシェーダーの公開情報を優先する。
    /// @note スロットのアセットロード後に呼び、同じ公開版の材質と設定から描画状態を得る。
    void ApplySlotState(MaterialSlot& slot, renderer::RenderMaterial& output, bool useLoadedShader = true);

    /// @return 抽出内の既定パラメーター。未準備または対象外のスロットは nullptr。
    const PreparedMaterialParams* Prepare(MaterialComponent& component, size_t slotIndex,
        renderer::ResourceManager& resources, bool skinned);

    /// @note 上書きのないアセット既定値だけを、同じ抽出内で共有する。
    /// @note 通常の物体は別のサブメッシュが異なる投影サイズで同じスロットを同期できるため、テクスチャ付きの共有を許可しない。
    bool CopySynchronized(const MaterialSlot& slot, renderer::ResourceManager& resources, bool skinned,
        float screenPixels, renderer::RenderMaterial& output,
        TexturedDefaultSharing sharing = TexturedDefaultSharing::Disallow) const;

    void RememberSynchronized(const MaterialSlot& slot, renderer::ResourceManager& resources, bool skinned,
        float screenPixels, const renderer::RenderMaterial& material,
        TexturedDefaultSharing sharing = TexturedDefaultSharing::Disallow);

    /// @brief 前のフレームから変わっていないスロットの束縛を、同期し直さずに output へ写す。
    /// @param[in,out] component スロットを持つコンポーネント。
    /// @param[in] slotIndex スロットの番号。
    /// @param[in] resources 描画に使う資源の管理先。
    /// @param[in] skinned スキンメッシュへ描くか。
    /// @param[in] screenPixels 描く物体の画面上の直径 [px]。0 は不明。
    /// @param[in,out] output 写し先。先に ApplySlotState を済ませておく。
    /// @return 写せたら true。false なら output は変えていないので、通常の同期を行う。
    /// @note 共有できる既定値なら、続く同じ材質の物体が CopySynchronized で引けるように登録する。
    bool CopyUnchanged(MaterialComponent& component, size_t slotIndex, renderer::ResourceManager& resources, bool skinned,
        float screenPixels, renderer::RenderMaterial& output);

    bool CopyPacked(const MaterialSlot& slot, const renderer::Material& source, renderer::RenderMaterial& output,
        const renderer::ResourceManager& resources, const GBufferCopyPlan*& copyPlan,
        const renderer::ShaderDescriptor*& layout);

    void RememberPacked(const MaterialSlot& slot, const renderer::Material& source, const renderer::RenderMaterial& output,
        uint64_t shaderVersion);

private:
    /// @brief 読み込んだシェーダーと、それが GBuffer へ描けるか。
    struct ShaderSupport {
        renderer::ResourceHandle<renderer::ShaderTag> shader; ///< 能力を読んだシェーダー。まだ読み込まれておらず、宣言のファイルから判定したときは無効。
        bool supportsGBuffer = false; ///< GBuffer へ描けるか。
    };
    /// @brief 材質アセットのシェーダーが GBuffer へ描けるか。読み込み済みのシェーダーから読めたら state に覚える。
    /// @param[in,out] state 材質アセットのあるスロットの描画状態。
    /// @param[in] loadedMaterial スロットが描画に使っている材質。無いか、描画しないなら nullptr。
    bool SupportsGBuffer(material_detail::SlotRenderState& state, const renderer::Material* loadedMaterial);
    /// @brief シェーダーのパスから、GBuffer へ描けるかを引く。同じ抽出の間は 1 回だけ調べる。
    const ShaderSupport& FindShaderSupport(const std::string& shaderPath);

    static bool CanShareSynchronization(const MaterialSlot& slot);

    struct SynchronizedMaterial {
        renderer::RenderMaterial material;
        renderer::ShaderEpoch shaderEpoch; ///< 同期時の資源の世代とシェーダーの版。
        uint32_t textureRequest = 0;
        bool skinned = false;
    };
    struct PackedVariant {
        renderer::ResourceHandle<renderer::ShaderTag> shader;
        uint64_t shaderVersion = 0;
        std::vector<uint8_t> sourceBytes;
        std::array<uint8_t, 96> params{};
        bool direct = false;
    };
    struct MaterialDefaults {
        PreparedMaterialParams prepared;
        std::optional<GBufferCopyPlan> copyPlan;
        bool hasTextureRequests = false; ///< 既定のテクスチャに投影サイズの要求を発行するか。
    };
    /// @brief 準備済みの既定値を識別する、原本と資源世代の組。
    struct DefaultsKey {
        asset::MaterialAsset::AuthoringSnapshotPtr source; ///< 材質アセットの原本。
        renderer::ShaderEpoch shaderEpoch;                 ///< 資源の世代とシェーダーの版。
    };
    /// @brief 既定値が現在の原本と資源世代で作られたものか。
    static bool IsCurrentDefaults(const std::shared_ptr<const MaterialDefaults>& defaults, const DefaultsKey& key);
    /// @brief シェーダーを読み込み、定数バッファの既定値に材質アセットの値を重ねて、バイト列とコピー計画を作る。
    /// @return シェーダーを読み込めなければ nullptr。
    static std::shared_ptr<MaterialDefaults> BuildDefaults(const DefaultsKey& key, renderer::ResourceManager& resources);

    struct CachedMaterial {
        std::shared_ptr<const MaterialDefaults> defaults; ///< CPU の既定値と記述子。GPU の材質バインディングを含まない。
        std::vector<PackedVariant> packedVariants;
        std::vector<SynchronizedMaterial> synchronized;
    };
    renderer::ResourceManager& m_resources; ///< 描画に使う資源の管理先。
    /// @note 先行スロットのコールバックが、アセットの公開版を変えずにシェーダーを再ロードできるため、読むたびに照合する。
    asset::AssetCacheStamp m_capabilitiesStamp; ///< m_shaderCapabilities を作った時点の版。
    std::unordered_map<std::string, ShaderSupport> m_shaderCapabilities; ///< シェーダーのパスごとの判定。
    std::unordered_map<asset::MaterialAsset::AuthoringSnapshotPtr, CachedMaterial> m_prepared; ///< 同一ハンドルへの差し替えを区別し、コールバックの間も既定値を所有する。
};

}
