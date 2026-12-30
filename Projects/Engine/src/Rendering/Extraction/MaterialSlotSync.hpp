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
struct RenderMaterial;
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

/// @brief 前のフレームから何も変わっていないスロットの束縛を、同期し直さずに output へ写す。
/// @param[in,out] mc スロットを持つコンポーネント。呼び出し中は生存すること。
/// @param[in] slotIndex スロットの番号。SyncMaterialSlotPrepared と同じ規則で読み替える。
/// @param[in] resources 描画に使う資源の管理先。
/// @param[in] skinned スキンメッシュへ描くか。
/// @param[in] screenPixels 描く物体の画面上の直径 [px]。テクスチャは、使い回すときもこの大きさで要求する。0 は不明。
/// @param[in,out] output 写し先。スロットの設定だけで決まる描画状態 (ブレンド・描画キューなど) には触れない。
/// @return 写せたら true。設定・材質アセット・シェーダー・テクスチャ・定数バッファのどれかが変わっていれば false で、output は変えない。
[[nodiscard]] bool CopyUnchangedSlotMaterial(MaterialComponent& mc, size_t slotIndex, renderer::ResourceManager& resources,
    bool skinned, float screenPixels, renderer::RenderMaterial& output);

/// @brief 同期した結果を、次のフレームの CopyUnchangedSlotMaterial のためにスロットへ覚えさせる。
/// @param[in,out] mc スロットを持つコンポーネント。
/// @param[in] slotIndex SyncMaterialSlotPrepared へ渡したスロットの番号。
/// @param[in] resources SyncMaterialSlotPrepared へ渡した資源の管理先。
/// @param[in] synchronized SyncMaterialSlotPrepared の戻り値。
/// @param[in] output synchronized から作った描画入力。
/// @note 設定と材質アセットだけでは決まらない結果 (エラー材質・実行時のテクスチャ・Sprite の UV) は覚えない。
void RememberSlotMaterial(MaterialComponent& mc, size_t slotIndex, renderer::ResourceManager& resources,
    const renderer::Material* synchronized, const renderer::RenderMaterial& output);

} // namespace fbzz::scene
