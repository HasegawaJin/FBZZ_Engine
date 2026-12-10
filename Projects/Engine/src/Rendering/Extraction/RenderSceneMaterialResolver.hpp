/// @file    RenderSceneMaterialResolver.hpp
/// @brief   ビューの抽出中だけ共有するマテリアルの能力・パラメーター・同期済みバインディング。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include "../Passes/Geometry/SceneGeometryPasses.hpp"
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Shaders/ShaderDescriptor.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <unordered_map>

namespace fbzz::scene::render_extraction_detail {

struct GBufferCopyField {
    size_t variableIndex = SIZE_MAX;
    uint32_t sourceOffset = 0, destinationOffset = 0, bytes = 0;
    bool writable = false;
};

/// @note 参照位置だけを保持し、使用時は現在の layout とコピー元のバイト範囲を照合する。
struct GBufferCopyPlan {
    std::array<GBufferCopyField, 14> fields{};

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
    explicit RenderMaterialResolver(renderer::ResourceManager* resources = nullptr);

    renderer::GeometryMaterialInput ReadSlotCapabilities(const MaterialSlot& slot);

    /// @note スロットのアセットロード後に呼び、同じ公開版の材質と設定から描画状態を得る。
    /// @param[in] useLoadedShader 描画対象ならロード済みシェーダーの公開情報を優先する。
    void ApplySlotState(const MaterialSlot& slot, renderer::RenderMaterial& output, bool useLoadedShader = true);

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

    bool CopyPacked(const MaterialSlot& slot, const renderer::Material& source, renderer::RenderMaterial& output,
        const renderer::ResourceManager& resources, const GBufferCopyPlan*& copyPlan,
        const renderer::ShaderDescriptor*& layout);

    void RememberPacked(const MaterialSlot& slot, const renderer::Material& source, const renderer::RenderMaterial& output,
        uint64_t shaderVersion);

private:
    renderer::GeometryMaterialInput ExtractCapabilities(const MaterialSlotAuthoring& slot,
        const asset::MaterialAsset::AuthoringSnapshotPtr& snapshot, const renderer::Material* loadedMaterial = nullptr);

    /// @note 先行スロットのコールバックがアセットの公開版を変えずにシェーダーを再ロードできる。
    void RefreshCapabilitiesEpoch();

    static bool CanShareSynchronization(const MaterialSlot& slot);

    struct SynchronizedMaterial {
        renderer::RenderMaterial material;
        uint64_t shaderVersion = 0;
        renderer::ResourceEpoch resourceEpoch; ///< 同期時の ResourceManager の世代。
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
        uint64_t resourceOwner = 0;                        ///< ResourceManager のインスタンス ID。
        renderer::ResourceEpoch resourceEpoch;             ///< ResourceManager の世代。
        uint64_t shaderVersion = 0;                        ///< シェーダー再読み込みの版。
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
    renderer::ResourceManager* m_resources = nullptr; ///< 描画に使う資源の管理先。形状単独抽出では未設定。
    uint64_t m_resourceOwner = 0; ///< 解決器を作った（更新した）時点の ResourceManager のインスタンス ID。
    renderer::ResourceEpoch m_epoch; ///< 解決器を作った（更新した）時点の ResourceManager の世代。
    uint64_t m_shaderVersion = 0; ///< 解決器を作った（更新した）時点のシェーダー再読み込みの版。
    int m_assetGeneration = -1;
    std::unordered_map<std::string, bool> m_shaderCapabilities;
    std::unordered_map<asset::MaterialAsset::AuthoringSnapshotPtr, CachedMaterial> m_prepared; ///< 同一ハンドルへの差し替えを区別し、コールバックの間も既定値を所有する。
};

}
