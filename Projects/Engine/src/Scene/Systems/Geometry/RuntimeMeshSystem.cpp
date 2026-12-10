/// @file    RuntimeMeshSystem.cpp
/// @brief   手続きメッシュのアップロードと meshPath の再解決
/// @author  Hasegawa Jin
/// @date    2026-08-26
#include <Engine/Scene/Systems/Geometry/RuntimeMeshSystem.hpp>
#include "RuntimeMeshUpload.hpp"
#include "../Water/WaterfallRuntime.hpp"
#include <Engine/Rendering/Extraction/ViewRenderInputs.hpp>

#include <Engine/Core/Scheduler/SystemContext.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/ProceduralMeshComponent.hpp>
#include <Engine/Scene/Components/Water/WaterfallComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Geometry/MeshResolver.hpp>
#include <Engine/Scene/Scene.hpp>

#include <cstdint>

namespace fbzz::scene {

ComponentAccess RuntimeMeshSystem::GetAccess() const { return ComponentAccess{}.Unrestricted(); }

namespace {
/// @brief meshPath が書き換えられた MeshRenderer のメッシュを解決し直す。
void ResolveDirtyMeshPaths(SystemContext& ctx, renderer::ResourceManager& resources)
{
    for (EntityID id : ctx.scene.GetEntities<MeshRenderer>()) {
        auto* meshRenderer = ctx.scene.GetComponent<MeshRenderer>(id);
        if (!meshRenderer || !meshRenderer->meshPathDirty) {
            continue;
        }
        meshRenderer->meshPathDirty = false;
        meshRenderer->mesh = ResolveMeshPath(meshRenderer->meshPath, resources);
        InvalidateCachedMeshInputs(ctx.scene, id);
    }
}

/// @brief 手続きメッシュを GPU へアップロードする。滝の部分ならアップロード後の補正も行う。失敗したら false。
bool UploadProceduralMesh(SystemContext& ctx, renderer::ResourceManager& resources, EntityID id, GameObject& go,
                          ProceduralMeshComponent& procedural)
{
    auto* waterfall = go.GetComponent<WaterfallPart>();
    if (!UploadRuntimeMesh(procedural.runtimeMesh, resources, procedural.builder.Vertices(),
            procedural.builder.Indices(), procedural.dirty)) {
        if (waterfall) {
            if (auto* mesh = go.GetComponent<MeshRenderer>(); mesh && mesh->mesh) {
                mesh->mesh = nullptr;
                InvalidateCachedMeshInputs(ctx.scene, id);
            }
        }
        return false;
    }
    if (waterfall) {
        waterfall->farIndexStart = waterfall->pendingFarIndexStart;
        procedural.runtimeMesh.Current()->boundsRadius += WATERFALL_VERTEX_MARGIN;
    }
    procedural.dirty = MeshDirty::None;
    return true;
}

/// @brief 手続きメッシュの材質パスを MaterialComponent へ反映する。
void ApplyProceduralMaterial(GameObject& go, ProceduralMeshComponent& procedural)
{
    if (procedural.materialPath.empty()
        || procedural.materialPath == procedural.appliedMaterialPath) {
        return;
    }
    auto* material = go.GetComponent<MaterialComponent>();
    if (!material) {
        material = &go.AddComponent<MaterialComponent>();
    }
    // 手続きの材質は既定割当。明示した共有割当と Material.Enabled を差分反映で戻さない。
    if (!material->Authoring().hasPresentationMaterialOverride) {
        material->SetMaterialPath(procedural.materialPath);
    }
    procedural.appliedMaterialPath = procedural.materialPath;
}

/// @brief ProceduralMesh 1 件について、メッシュのアップロード・MeshRenderer への反映・材質の反映を行う。
void UpdateProceduralMesh(SystemContext& ctx, renderer::ResourceManager& resources, EntityID id)
{
    GameObject* go = ctx.scene.GetGameObject(id);
    auto* procedural = ctx.scene.GetComponent<ProceduralMeshComponent>(id);
    if (!go || !procedural) {
        return;
    }

    if (PrepareRuntimeMesh(ctx.scene, id, procedural->runtimeMesh, resources)) {
        procedural->dirty = MeshDirty::All;
    }
    const bool uploaded = procedural->dirty != MeshDirty::None;
    if (uploaded && !UploadProceduralMesh(ctx, resources, id, *go, *procedural)) {
        return;
    }
    if (!procedural->runtimeMesh.HasMesh()) {
        return;
    }

    auto* meshRenderer = go->GetComponent<MeshRenderer>();
    if (!meshRenderer) {
        meshRenderer = &go->AddComponent<MeshRenderer>();
    }
    auto* currentMesh = procedural->enabled && procedural->builder.TriangleCount() > 0
        ? procedural->runtimeMesh.Current() : nullptr;
    if (uploaded || meshRenderer->mesh != currentMesh) {
        meshRenderer->mesh = currentMesh;
        InvalidateCachedMeshInputs(ctx.scene, id);
    }
    ApplyProceduralMaterial(*go, *procedural);
}
}

void RuntimeMeshSystem::Update(SystemContext& ctx)
{
    if (!ctx.resources) {
        return;
    }
    renderer::ResourceManager& resources = *ctx.resources;
    UpdateWaterfallRuntime(ctx.scene, ctx.playing && !ctx.simulating ? 0.0f : ctx.dt);
    ResolveDirtyMeshPaths(ctx, resources);
    for (EntityID id : ctx.scene.GetEntities<ProceduralMeshComponent>()) {
        UpdateProceduralMesh(ctx, resources, id);
    }
}

} // namespace fbzz::scene
