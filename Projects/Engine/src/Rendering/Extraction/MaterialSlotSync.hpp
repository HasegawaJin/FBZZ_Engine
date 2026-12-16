/// @file    MaterialSlotSync.hpp
/// @brief   材質スロットの設定を、描画に使う GPU 材質へ同期する入口。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ShaderEpoch.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::renderer {
class ResourceManager;
class Material;
struct ShaderDescriptor;
}

namespace fbzz::scene {

struct MaterialComponent;

/// @brief 材質アセットの既定値を、シェーダーの定数の配置へ詰めた準備結果。
/// @note 抽出呼び出しが不変のアセット・記述子と CPU データを所有し、その後に個別上書き・Sprite の UV・テクスチャ束縛を適用する。
struct PreparedMaterialParams {
    asset::MaterialAsset::AuthoringSnapshotPtr source; ///< 準備に使った材質アセットの原本。
    std::shared_ptr<const renderer::ShaderDescriptor> descriptor; ///< bytes の配置を決めるシェーダーの記述子。
    renderer::ResourceHandle<renderer::ShaderTag> shader; ///< 準備時に解決したシェーダー。
    std::string shaderPath; ///< shader を解決したパス。
    renderer::ShaderEpoch shaderEpoch; ///< 準備時の資源の世代とシェーダーの版。
    bool standardDescriptorVerified = false; ///< 標準の頂点契約の記述子だと確かめてあるか。
    std::vector<uint8_t> bytes; ///< 材質の定数バッファの中身 (個別上書きの前)。
};

/// @brief submesh 単位 (slotIndex) でスロットを同期する。SkinnedMeshRenderer のように 1 GameObject が複数 submesh を描くケースでも使う。
/// @note slotIndex が SlotCount() を超える場合は MaterialComponent::SlotAt() が主スロットへフォールバックする。
/// @param[in] screenPixels 描く物体の画面上の直径 [px] (EstimateRenderTexturePixels)。テクスチャの品質段の自動選択に使う。0 は不明。
/// @param[in] prepared nullptr なら準備結果を使わず通常の同期を行う。
/// @note 実行中は mc が生存すること。資源のコールバックの間に編集が入り得るため、スロットはそのつど mc から引き直す。
/// @note アセット、シェーダー記述子、資源管理者の世代が一致する場合だけ再利用し、準備結果が無効なら通常の同期を行う。
FBZZ_ENGINE_API renderer::Material* SyncMaterialSlotPrepared(MaterialComponent& mc, size_t slotIndex,
    renderer::ResourceManager& resources, bool preferSkinnedFallback, float screenPixels,
    const PreparedMaterialParams* prepared);

} // namespace fbzz::scene
