/// @file    ViewRenderInputs.hpp
/// @brief   Scene から Graphics へ描画入力を組み立てて公開する。
/// @author  Hasegawa Jin
/// @date    2026-09-20
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/RenderData/RenderInputs.hpp>
#include <cstddef>
#include <memory>

namespace fbzz::renderer { class ResourceManager; }
namespace fbzz::scene {
class Scene;
struct EntityID;
struct RenderPassContext;
namespace render_extraction_detail { class RenderMaterialResolver; }
/// @brief 同じフレームの複数ビューでメッシュ候補だけを共有する一時領域。
/// @note 呼び出し元がフレーム末尾で破棄し、描画中に Scene を変更するスクリプトがある場合は使わない。
/// @note 退役後も各 snapshot が共通姿勢の所有権を保持する。材質・選択・変形入力はビューごとに解決する。
/// @see Docs/design/runtime-workset-optimization.md
struct RenderFrameGeometryCache {
    const Scene* scene = nullptr; ///< キャッシュが対象とする Scene の非所有参照。
    const renderer::ResourceManager* resources = nullptr; ///< ハンドルの所有元を照合する資源管理器の非所有参照。
    uint64_t frameStamp = 0; ///< 同一フレームのビューに限定して再利用するための描画フレーム番号。
    uint64_t resetVersion = 0; ///< 資源管理器のリセット後に古いハンドルを再利用しないための世代番号。
    bool rayTracingInputs = false; ///< レイ描画専用のメッシュ入力を含めて抽出したか。
    renderer::ResourceHandle<renderer::ConstantBufferTag> identityPalette; ///< 骨変換を持たない場合に使う単位行列パレットの資源ハンドル。
    std::shared_ptr<const renderer::RenderInputs> geometry; ///< ビュー間で共有する不変のジオメトリスナップショット。
    std::vector<std::shared_ptr<renderer::RenderMeshGeometry>> itemGeometry; ///< フレーム内で共有する形状への参照。
    std::shared_ptr<render_extraction_detail::RenderMaterialResolver> materialResolver; ///< フレーム内で材質の解決結果を共有する。
    uint64_t staticGeometryRevision = 0; ///< 静的メッシュ入力を構築した版。異なる版の抽出結果は再利用しない。
    const renderer::RenderInputs* skinnedObjectRangeOwner = nullptr; ///< スキンドメッシュの半開区間は所有者と公開番号がともに一致するときだけ有効。不明なら全件を調べる。
    uint64_t skinnedObjectRangeSerial = 0; ///< スキンドオブジェクト範囲を得たスナップショットの公開番号。
    size_t skinnedObjectBegin = 0; ///< RenderInputs のオブジェクト配列でスキンドメッシュが始まる添字。
    size_t skinnedObjectEnd = 0; ///< オブジェクト配列でスキンドメッシュの末尾の次を指す添字。
};
/// @note シーンの更新・抽出スレッドで MeshRenderer への書き込み後に呼ぶ。コンポーネントへの参照を保持せずにキャッシュを無効化する。
/// @note 直接のフィールド更新も、次の形状構築時に現在の入力を照合して検出する。
/// @see Docs/design/static-mesh-render-reuse.md
FBZZ_ENGINE_API void InvalidateCachedMeshInputs(Scene& scene, EntityID entity);
/// @return 品質要求用の投影直径 [px]。境界・射影が不明なら 0 (最高品質)。
[[nodiscard]] FBZZ_ENGINE_API float EstimateRenderTexturePixels(const renderer::RenderObject& object,
    const renderer::RenderMeshItem& item, const math::Vector3& cameraPosition,
    float projectionScaleY, uint32_t height, bool orthographic);

/// @note 更新・スキニング完了後に呼ぶ。GPU 操作と材質ロードを行わず、全レイヤーの候補を抽出する。
/// @param[in] rayTracingInputs 実験 RT の実行を許可したビューだけ true。既定では RT 専用の LOD 収集を行わない。
[[nodiscard]] FBZZ_ENGINE_API renderer::RenderInputs CollectSceneMeshInputs(
    Scene& scene, uint64_t frameStamp,
    renderer::ResourceHandle<renderer::ConstantBufferTag> identityPalette = {}, bool rayTracingInputs = false);

/// @note 材質・テクスチャを解決してから const としてパスへ公開する。GPU スキニング完了後に呼ぶ。
FBZZ_ENGINE_API void PrepareViewRenderInputs(RenderPassContext& ctx, RenderFrameGeometryCache* frameGeometry = nullptr);

/// @note 成功済み ticket の参照だけを COW 完成し、旧 geometry/material と旧 snapshot を保持する。
/// @return 差替前の所有 snapshot。callback handler は返値を handler の外まで退役保持する。
[[nodiscard]] FBZZ_ENGINE_API std::shared_ptr<const renderer::RenderInputs> PublishCompletedSkinningOutputs(RenderPassContext& ctx);

}
