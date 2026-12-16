/// @file    RenderSceneViewGeometry.cpp
/// @brief   ビューごとの GPU 変形入力と境界の有効性を更新する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "RenderSceneExtraction.hpp"
#include "RenderObjectBounds.hpp"

#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <utility>

namespace fbzz::scene::render_extraction_detail {

namespace {

/// @brief スキン付き物体 1 つの項目へ、GPU 変形の出力を結び付ける。
void ResolveSkinnedObjectItems(const RenderViewInputs& context, renderer::RenderInputs& snapshot,
    const renderer::RenderObject& object)
{
    auto* owner = context.scene.GetGameObject({object.sourceIndex, object.sourceGeneration});
    const auto* skinnedRenderer = owner ? owner->GetComponent<SkinnedMeshRenderer>() : nullptr;
    for (uint32_t itemIndex = object.firstItem; itemIndex < object.firstItem + object.itemCount; ++itemIndex) {
        auto& geometry = snapshot.items[itemIndex].EditGeometry();
        geometry.deformedVertexBuffer = skinnedRenderer && skinnedRenderer->gpuSkinningFrame == context.frameCount
            && skinnedRenderer->skinnedBufferModel == skinnedRenderer->model ? skinnedRenderer->ResolveSlotSkinnedVertexBuffer(geometry.materialSlot)
            : renderer::ResourceHandle<renderer::BufferTag>{};
    }
}

/// @brief Ray 用に、バッファの内容版と stride を項目へ写す。Raster では宣言済みの stride を使い、RHI キューの同期を避ける。
void RefreshRayContentVersions(const RenderViewInputs& context, renderer::RenderInputs& snapshot)
{
    for (auto& item : snapshot.items) {
        const auto& source = item.Geometry();
        const auto* vertexBuffer = context.resources.Get(source.vertexBuffer);
        const auto* indexBuffer = context.resources.Get(source.indexBuffer);
        const auto* deformedBuffer = context.resources.Get(source.deformedVertexBuffer);
        const uint64_t vertexVersion = vertexBuffer ? vertexBuffer->GetContentVersion() : 0;
        const uint64_t indexVersion = indexBuffer ? indexBuffer->GetContentVersion() : 0;
        const uint64_t deformedVersion = deformedBuffer ? deformedBuffer->GetContentVersion() : 0;
        const uint32_t stride = vertexBuffer ? vertexBuffer->GetStride() : source.vertexStride;
        if (source.vertexContentVersion == vertexVersion && source.indexContentVersion == indexVersion
            && source.deformedContentVersion == deformedVersion && source.vertexStride == stride) {
            continue;
        }
        auto& geometry = item.EditGeometry();
        geometry.vertexContentVersion = vertexVersion;
        geometry.indexContentVersion = indexVersion;
        geometry.deformedContentVersion = deformedVersion;
        geometry.vertexStride = stride;
    }
}

}

void ResolveViewSkinningAndRayInputs(const RenderViewInputs& context, renderer::RenderInputs& snapshot,
    bool rayTracingInputs, SkinnedObjectRange skinnedObjects)
{
    // 後から開いた Ray view が LOD0 を追加変形しても、最初の Raster view の snapshot に閉じ込めない。
    const auto meshInputsProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSceneExtractor::MeshInputs", "Rendering"));
    const auto objects = snapshot.Objects();
    // 静的個体とスキン付き個体は Entity 順で混在するため、範囲内でも種類を確認する。
    for (size_t objectIndex = skinnedObjects.begin; objectIndex < skinnedObjects.end; ++objectIndex) {
        const auto& object = objects[objectIndex];
        if (object.skinned) {
            ResolveSkinnedObjectItems(context, snapshot, object);
        }
    }
    if (rayTracingInputs) {
        RefreshRayContentVersions(context, snapshot);
    }
    profiler::Profiler::EndScope(meshInputsProfile);
}

bool LeafWindBoundsMayHaveExpanded(Scene& scene, const renderer::RenderObject& object)
{
    if (!(object.boundsRadius > 0.0f)) {
        return false;
    }
    auto* owner = scene.GetGameObject({object.sourceIndex, object.sourceGeneration});
    if (!owner) {
        return false;
    }
    const auto* skinnedRenderer = object.skinned ? owner->GetComponent<SkinnedMeshRenderer>() : nullptr;
    const float currentWindPadding = ComputeLeafWindBoundsPadding(*owner, skinnedRenderer ? skinnedRenderer->SubmeshCount() : 1);
    return currentWindPadding < 0.0f || currentWindPadding > object.leafWindBoundsPadding;
}

/// @note コールバックで材質の風変位が増えた場合は、過去のビューが共有する境界を保持したまま現在の境界を無効にする。
void FailOpenChangedLeafWindBounds(Scene& scene, renderer::RenderInputs& snapshot)
{
    auto objects = snapshot.Objects();
    std::span<renderer::RenderObject> editableObjects;
    for (size_t objectIndex = 0; objectIndex < objects.size(); ++objectIndex) {
        if (!LeafWindBoundsMayHaveExpanded(scene, objects[objectIndex])) {
            continue;
        }
        if (editableObjects.empty()) {
            // 他のビューと姿勢を共有している場合だけ配列を複製する。
            editableObjects = snapshot.geometry.EditObjects();
            objects = editableObjects;
        }
        auto& object = editableObjects[objectIndex];
        object.boundsRadius = 0.0f;
        for (uint32_t itemIndex = object.firstItem; itemIndex < object.firstItem + object.itemCount; ++itemIndex) {
            snapshot.items[itemIndex].EditGeometry().boundsRadius = 0.0f;
            snapshot.items[itemIndex].EditGeometry().occluderRadius = 0.0f;
        }
    }
}

}
