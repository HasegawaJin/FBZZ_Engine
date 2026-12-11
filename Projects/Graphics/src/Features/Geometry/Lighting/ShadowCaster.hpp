/// @file    ShadowCaster.hpp
/// @brief   影パスの caster 1 件分の情報と、収集・提出の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ShadowPass.cpp とその分割先 (ShadowCasterCollection / ShadowCasterSubmission / ShadowTileRenderer /
/// @note StaticShadowCache) だけが使う内部ヘッダー。公開 API ではない。
#pragma once
#include "../RenderScenePassHelpers.hpp"
#include "../../../Frame/Visibility/RenderSceneSpatialQueries.hpp"
#include "ShadowCasterKeys.hpp"
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include "ShadowViewParts.hpp"
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <tuple>
#include <vector>

namespace fbzz::renderer::shadow_detail {

/// @brief 近い側で投影サイズ LOD を保つカスケードの数。
inline constexpr int NEAR_VEGETATION_SHADOW_CASCADES = 2;
/// @brief 材質の gbufferParams 内で風の強さが入るバイト位置。
inline constexpr size_t WIND_STRENGTH_OFFSET = 68;

/// @brief 材質から風の強さを読む。
/// @param[in] material 読む材質。
/// @return 風の強さ。0 なら風で揺れない。
inline float ReadShadowWindStrength(const RenderMaterial& material)
{
    float strength = 0.0f;
    std::memcpy(&strength, material.gbufferParams.data() + WIND_STRENGTH_OFFSET, sizeof(strength));
    return strength;
}

/// @brief 切り抜き・風のある材質の影が ResourceManager ごとに 1 つ持つ GPU 資源。
/// @note 寿命は ResourceManager::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note 影の提出と PSO の要求は作られた資源を使うだけで、リセット世代は見ない。
struct MaskedShadowResources final : IGpuResourceOwner {
    std::array<ResourceHandle<ShaderTag>,3> shaders{}; ///< 静的・束ね描き・スキンドの順の切り抜き影シェーダー。
    ResourceHandle<ConstantBufferTag> material; ///< 切り抜き材質の定数。
    std::array<uint8_t,96> lastMaterial{}; ///< 直前に material へ書いた内容。同じなら書き直さない。
    bool hasMaterial=false; ///< lastMaterial が有効か。

    void CreateResources(ResourceManager& resources) override;
    void ReleaseResources(ResourceManager& resources) override;
};

/// @brief ResourceManager が持つ切り抜き影の資源を返す。
/// @param[in,out] resources 資源の持ち主。
MaskedShadowResources& MaskedShadows(ResourceManager& resources);

/// @brief ShadowCaster — 深度専用パスへ流す 1 描画分の最小情報。
/// @note 光源に近い順に並べてから描く。シャドウマップは深度専用なので、手前を先に描けば
/// @note GPU の Hi-Z が後続の遮蔽フラグメントを捨てられる。逆順だと同じ画素を描き直す量が
/// @note 増え、床・壁が重なるシーンではそのまま実行時間に効く。
struct ShadowCaster {
    float    depthKey  = 0.0f;   ///< ライト方向に沿った距離 (小さいほど光源に近い)
    uint32_t objectId  = 0;      ///< 同一オブジェクト由来の submesh を判別する
    /// @note このメッシュを描くカスケードのビットマスク (bit i = カスケード i)。収集・bounds 計算・
    /// @note ソートはカスケード間で共有し、描画時はこのマスクを見て投げるだけにする。
    uint32_t cascadeMask = 0;
    /// @note このメッシュを描く Spot / Point シャドウスロットのビットマスク。cascadeMask とは判定
    /// @note 基準が違う (カスケードは正射影でワールド半径から一意、Spot/Point は透視投影で深度依存)。
    uint32_t punctualMask = 0;
    renderer::ResourceHandle<renderer::BufferTag>         vertexBuffer;  ///< 頂点バッファ。
    renderer::ResourceHandle<renderer::BufferTag>         indexBuffer;  ///< インデックスバッファ。
    uint32_t                                              indexCount = 0;  ///< インデックス数。
    const renderer::RenderMeshItem*                       item = nullptr;  ///< 元のメッシュ項目 (非所有)。
    bool                                                  skinned = false;  ///< スキンメッシュか。
    bool                                                  staticCache = false;  ///< 静的シャドウキャッシュへ入れられるか。
    bool                                                  punctualCache = false; ///< 固定 Spot の静的深度へ入れられる形状か。
    bool                                                  directionalBatchable = false; ///< 動的な方向光の描画順を差し替えられる形状か。
    renderer::ResourceHandle<renderer::ShaderTag>         shader;  ///< 影用のシェーダー。
    renderer::ResourceHandle<renderer::ConstantBufferTag> skinningCB; ///< 無効 = 静的メッシュ
    math::Matrix4                                         world;  ///< ワールド行列。
    math::Vector4                                         worldSphere{0, 0, 0, -1};  ///< ワールド空間の境界球 (xyz=中心、w=半径)。w が負なら未設定。
    /// @note LOD クロスフェード中のディザしきい値。影も本体と同じ市松で抜かないと、
    /// @note 遷移中だけ 2 レベルぶんの影が重なって濃くなる。
    float                                                 lodDither = 0.0f;
    float                                                 skinClusterDisplacement = -1.0f;  ///< スキンのクラスター変位。負なら未設定。
    RenderGpuBonePalette gpuBones;  ///< GPU 側のボーンパレット。
};

enum class ShadowCasterFilter { ALL, STATIC_ONLY, DYNAMIC_ONLY }; ///< 提出する caster を静的キャッシュ対象で絞る種類。

/// @brief 光源からの深度帯と、インスタンス描画を共有できるメッシュ・描画状態のキーを作る。
inline auto DirectionalShadowBatchKey(const ShadowCaster& caster)
{
    constexpr float DEPTH_BAND_METERS = 12.0f;
    const auto& vertices = caster.vertexBuffer;
    const auto& indices = caster.indexBuffer;
    const auto& material = caster.item->material;
    return std::tuple{std::floor(caster.depthKey / DEPTH_BAND_METERS),
        vertices.owner, vertices.id, vertices.gen, indices.owner, indices.id, indices.gen,
        caster.indexCount, material.doubleSided, material.depthBias,
        std::bit_cast<uint32_t>(material.depthBiasSlope)};
}

struct DirectionalShadowBatchEntry {
    decltype(DirectionalShadowBatchKey(std::declval<const ShadowCaster&>())) key; ///< 深度帯とメッシュの比較キー。
    size_t casterIndex; ///< 元の深度順配列の位置。同値のときの順序も表す。
};

/// @brief 方向光の全カスケードで共有する、動的メッシュのインスタンス描画順を作る。
/// @param[in,out] casters 光源に近い順に並んだキャスター。差し替え可能な位置を記録する。
/// @param[out] batchOrder 元のキャスター位置と比較キー。呼び出し元のバッファを再利用する。
/// @note カスケードのビットで後から絞っても比較キーと同値時の順序は同じ。
void PrepareDirectionalShadowBatchOrder(std::vector<ShadowCaster>& casters,
    std::vector<DirectionalShadowBatchEntry>& batchOrder);

/// @brief 1 フレーム分の影 caster (静的・スキンドメッシュ) を、更新するビューの mask つきで集める。
/// @note シーン走査・bounds 計算はカスケードと Spot / Point で共有し、描画側は各 caster の mask を見て投げるだけにする。
class ShadowCasterCollector {
public:
    /// @param[in] view 収集が読む部品 (可視性の束と影の状態)。コレクターより長く生きること。
    /// @param[in] updateMask 描き直すカスケードのビットマスク。
    /// @param[in] sortView 光源に近い順の深度キーを取るライトビュー。
    /// @param[in] candidates 空間索引で絞った候補。nullptr なら全オブジェクトを走査する。
    /// @param[in] bakedCascadeBit ベイク済み深度で代替するカスケードのビット。静的メッシュだけが除外される。
    /// @param[in] staticCascadeMask 静的キャッシュを使うカスケードのビット。0 でなければ方向光の静的キャッシュ対象を判定する。
    ShadowCasterCollector(const ShadowViewParts& view, uint32_t updateMask, const math::Matrix4& sortView,
        const spatial_detail::CandidateBatch* candidates, uint32_t bakedCascadeBit, uint32_t staticCascadeMask);

    /// @brief 静的メッシュの caster を末尾へ追加する。
    void CollectStatic(std::vector<ShadowCaster>& outCasters) const;

    /// @brief スキンドメッシュの caster を末尾へ追加する。
    void CollectSkinned(std::vector<ShadowCaster>& outCasters) const;

private:
    void Collect(std::vector<ShadowCaster>& outCasters, bool skinned, uint32_t bakedCascadeBit) const;

    const ShadowViewParts& m_view; ///< 収集が読む部品への参照。
    uint32_t m_updateMask; ///< 描き直すカスケードのビットマスク。
    const math::Matrix4& m_sortView; ///< 深度キーを取るライトビュー。
    const spatial_detail::CandidateBatch* m_candidates; ///< 空間索引の候補。nullptr なら全走査。
    uint32_t m_bakedCascadeBit; ///< ベイク深度で代替するカスケードのビット。
    uint32_t m_staticCascadeMask; ///< 静的キャッシュを使うカスケードのビット。
};

/// @brief caster を描く 1 つの影ビュー (カスケード 1 枚、またはライトの 1 面) の指定。
struct ShadowEmitView {
    int viewIndex = 0; ///< カスケード番号、または Spot / Point のスロット番号。
    bool punctual = false; ///< false なら cascadeMask の bit viewIndex を、true なら punctualMask を見る。
    const math::Matrix4& viewProjection; ///< このビューのビュー射影行列。
    uint32_t viewportSize = 0; ///< タイルの 1 辺のピクセル数。
    ShadowCasterFilter filter = ShadowCasterFilter::ALL; ///< 静的キャッシュ対象で絞る種類。
    std::span<const DirectionalShadowBatchEntry> directionalBatchOrder = {}; ///< 動的な方向光を描くときに共有するソート済みキャスター。空なら差し替えない。
};

/// @brief 収集済み caster のうち、指定ビューに属するものを描画する。
/// @param[in] vis 可視性の束 (共通部分・設定の節)。
/// @param[out] out 統計の書き込み先。
/// @param[in] casters 光源に近い順に並んだ caster。
/// @param[in] view 描く影ビューの指定。
/// @pre 配列は呼び出し前にソート済みであること (`ComputeLightDepthKey` 参照。ソートは 1 回でよい)。
void EmitShadowCasters(const ViewVisibility& vis, RenderPassOutputs& out, const std::vector<ShadowCaster>& casters, const ShadowEmitView& view);

} // namespace fbzz::renderer::shadow_detail
