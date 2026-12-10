/// @file    RenderFiberExtraction.hpp
/// @brief   繊維の材質・面・流れを引き渡す描画抽出用の状態。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include <Engine/Rendering/Extraction/Effects/RenderFiberMask.hpp>
#include <Graphics/Frame/Constants/ParticleConstantsCB.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Material/FiberMaterialSettings.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Engine/Scene/Fields/FlowFieldFrame.hpp>
#include "FiberSurfaceSources.hpp"
#include "FiberContacts.hpp"
#include "FiberPlacementResources.hpp"
#include "FiberAppearanceResources.hpp"
#include "../../Passes/Geometry/SceneGeometryPasses.hpp"
#include <array>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::scene {
class Scene;
class GameObject;
struct FiberComponent;
struct RenderViewInputs;
}

namespace fbzz::scene::fiber_extraction_detail {

/// @note Fin は頂点/インデックスバッファ、Blade は根元の StructuredBuffer だけを持つ。
struct FiberFinBuffers {
    renderer::ResourceHandle<renderer::BufferTag> m_vertices;
    renderer::ResourceHandle<renderer::BufferTag> m_indices;
    uint32_t m_indexCount = 0;
    renderer::ResourceHandle<renderer::StructuredBufferTag> m_blades;
    uint32_t m_bladeCount = 0;
    uint64_t m_seen = 0;
    bool m_terrain = false;
};

/// @note 1 フレーム内の全パス・全カスケードで共有する解決結果。フレームが進むと読み直す。
struct FiberMaterialEntry {
    asset::FiberMaterialSettings m_settings;
    FiberMaskSlot m_mask;
    FiberAppearanceResources m_appearance;
    asset::MaterialAsset::AuthoringSnapshotPtr m_snapshot;
    uint64_t m_shaderVersion = UINT64_MAX;
    uint64_t m_frame = (std::numeric_limits<uint64_t>::max)();
    bool m_valid = false;
};

/// @note シーンに置いた FlowField を 1 フレーム 1 回だけ詰め、前フレームの一覧を velocity 用に後ろへ連結する。
/// @note 環境流は renderer::FiberFrameCB の風が持つため含めない (FlowFieldFrame::sceneFieldCount で切る)。
struct FiberFlowCache {
    uint64_t m_frame = (std::numeric_limits<uint64_t>::max)();
    std::vector<ActiveFlowField> m_current; ///< 物体ごとの交差判定用。前フレームの vectorField は解放済みかもしれないので null にして持つ。
    std::vector<ActiveFlowField> m_previous;
    std::vector<renderer::GpuFlowField> m_currentPacked;
    std::vector<renderer::GpuFlowField> m_previousPacked;
    std::vector<renderer::GpuFlowField> m_upload;
    renderer::ResourceHandle<renderer::StructuredBufferTag> m_buffer;
};

/// @note ResourceManager が GPU 実体を単独所有する。保持するのは失効検出付き参照だけ。
struct FiberResources {
    uint64_t m_sweptFrame = (std::numeric_limits<uint64_t>::max)();
    std::map<std::array<uint32_t, 8>, FiberFinBuffers> m_fins;
    std::map<std::pair<uint64_t,std::string>,FiberTerrainCache> m_terrains;
    std::map<std::pair<uint64_t,std::string>,FiberPlacementResources> m_placements;
    std::map<uint64_t,FiberContactCache> m_contactStates;
    std::unordered_map<std::string, FiberMaterialEntry> m_materials;
    std::unordered_map<std::string, FiberMaskSlot> m_maskOverrides; ///< FiberComponent::m_maskPath による個体ごとの差し替え。パスごとに 1 枠。
    std::map<uint64_t, FiberFlowCache> m_flows;
    /// @note 流れの一覧は毎フレーム書き換える。GPU が読んでいる前フレームのバッファを上書きしないよう借り直す。
    /// @note プールの既定コンストラクターは explicit。集成体の {} 初期化から呼べるよう明示的に構築する。
    renderer::DynamicStructuredBufferPool m_flowBuffers = renderer::DynamicStructuredBufferPool();
};

struct FiberSurface {
    renderer::Mesh* mesh=nullptr;
    renderer::ResourceHandle<renderer::BufferTag> vertices;
    renderer::ResourceHandle<renderer::ConstantBufferTag> skin,previousSkin;
    bool cast=true;
    bool validPreviousSkin=true;
    float dither=0;
    bool densityFromAlpha=false; ///< 地形の層指定時だけ true。葉の密度を頂点色 A で間引く
    renderer::ResourceHandle<renderer::BufferTag> skinnedVertices; ///< コンピュートスキニング済みの頂点 (静的メッシュと同じ並び)。有効なら Shell は VS でスキニングし直さない。
    std::shared_ptr<renderer::PreparedSkinningTicket> preparedSkinning;
    uint32_t preparedSkinningWrite = UINT32_MAX;
    bool hasSkinBounds=false; ///< スキンの今の姿勢のワールド球 (毛丈込み)。得られないときは false で、カリングせずに描く。
    renderer::WorldBounds skinBounds{};
    bool terrain = false;
};

/// @param[in] frameCount 現在のフレーム番号 (RenderViewInputs::frameCount)。未使用キャッシュの掃除に使う。
FiberResources& GetFiberResources(renderer::ResourceManager& resources, uint64_t frameCount);
/// @param[in] frameCount 現在のフレーム番号 (RenderViewInputs::frameCount)。前フレームとの連続判定に使う。
FiberFlowCache& UpdateFiberFlows(FiberResources& cache, Scene& scene, renderer::ResourceManager& resources, uint64_t frameCount);
uint32_t CountFiberFlows(const std::vector<ActiveFlowField>& fields, uint32_t channels, const math::Vector3& center, float radius);
/// @param[in] frameCount 現在のフレーム番号 (RenderViewInputs::frameCount)。同一フレームの再読込を省く判定に使う。
const FiberMaterialEntry& GetFiberMaterial(FiberResources& cache, renderer::ResourceManager& resources, const std::string& path,
    uint64_t frameCount);
asset::FiberMaterialSettings ApplyFiberOverrides(const asset::FiberMaterialSettings& base, const FiberComponent& fiber,
    FiberResources& cache, renderer::ResourceManager& resources);
/// @brief GetFiberFinBuffers に渡す、解決する形状の種別と設定。
struct FiberShapeRequest {
    float bladeDensity = 0.0f;     ///< ブレードの密度 (blades が真のときだけ使う)
    bool blades = false;           ///< ブレードの根元を解決するか (偽ならフィン)
    bool densityFromAlpha = false; ///< 葉の密度を頂点色 A で間引くか
    bool terrain = false;          ///< 地形パッチ由来か (キャッシュの保持フレームが短い)
};
const FiberFinBuffers& GetFiberFinBuffers(FiberResources& cache, renderer::ResourceManager& resources,
    const renderer::Mesh& mesh, const FiberComponent& fiber, const FiberShapeRequest& request);
bool HasFiberSurface(GameObject& owner, fbzz::LayerMask mask);
void CollectFiberSurfaces(GameObject& owner, const FiberComponent& fiber, float fiberPadding,
    FiberResources& cache, const RenderViewInputs& context, std::vector<FiberSurface>& surfaces);

} // namespace fbzz::scene::fiber_extraction_detail
