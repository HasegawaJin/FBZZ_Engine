/// @file    MeshletClusterStreaming.cpp
/// @brief   クラスター LOD のページ (深さごとの meshlet の塊) を GPU へ段階的に読み込み、使われなくなったストリームを解放する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "MeshletDrawInternal.hpp"
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>

#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "../../../RHI/Commands/GpuCullDrawQueue.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>


namespace fbzz::renderer::meshlet_draw_detail {

namespace {

/// @brief ストリームが持つ GPU バッファ (ページとページ表) を解放し、全体の使用量から差し引く。
void ReleaseStream(ResourceManager& resources, MeshletDrawResources& state, const MeshletDrawResources::Stream& stream)
{
    for (const auto page : stream.pages) {
        resources.Release(page);
    }
    if (stream.table.IsValid()) {
        resources.Release(stream.table);
    }
    state.streamBytes -= stream.bytes;
}

/// @brief フレームが変わったときの整理。そのフレームの転送量を 0 に戻し、使われなくなったストリーム (元データが消えた、または 90 フレーム未使用) を解放する。
/// @note 容量が逼迫しているときは、新しいページを受け入れる前に、使われていない古いエントリーも解放する。
void SweepStreams(ResourceManager& resources, MeshletDrawResources& state, uint64_t frame)
{
    constexpr size_t STREAM_BUDGET = 64u * 1024u * 1024u;
    constexpr size_t UPLOAD_BUDGET = 512u * 1024u;
    state.streamFrame = frame;
    state.uploadedBytes = 0;
    for (auto it = state.streams.begin(); it != state.streams.end();) {
        if (!it->second.source.expired() && frame - it->second.lastFrame < 90u) {
            ++it;
            continue;
        }
        ReleaseStream(resources, state, it->second);
        it = state.streams.erase(it);
    }
    if (state.streamBytes < STREAM_BUDGET - UPLOAD_BUDGET) {
        return;
    }
    for (auto it = state.streams.begin(); it != state.streams.end();) {
        if (frame - it->second.lastFrame < 3u) {
            ++it;
            continue;
        }
        ReleaseStream(resources, state, it->second);
        it = state.streams.erase(it);
        if (state.streamBytes < STREAM_BUDGET - UPLOAD_BUDGET) {
            break;
        }
    }
}

/// @brief 浅い階層 (大まかな形) のページから順に、予算の範囲内でできるだけ GPU へ送る。
void UploadStreamPages(ResourceManager& resources, MeshletDrawResources& state, MeshletDrawResources::Stream& stream,
                       const MeshletClusterData& source, uint32_t desiredDepth)
{
    constexpr size_t STREAM_BUDGET = 64u * 1024u * 1024u;
    constexpr size_t UPLOAD_BUDGET = 512u * 1024u;
    while (stream.nextPage < source.streamPages.size()) {
        const auto& page = source.streamPages[stream.nextPage];
        if (page.depth > desiredDepth) {
            break;
        }
        const size_t bytes = page.wordCount * sizeof(uint32_t);
        if (bytes > STREAM_BUDGET - state.streamBytes || bytes > UPLOAD_BUDGET - state.uploadedBytes) {
            break;
        }
        const auto words = source.PackStreamPage(stream.nextPage);
        const auto handle = resources.Buffers().CreateGpuLocalStructured(words.data(), page.wordCount, sizeof(uint32_t));
        if (!handle.IsValid()) {
            break;
        }
        stream.pages.push_back(handle);
        ++stream.nextPage;
        stream.bytes += bytes;
        state.streamBytes += bytes;
        state.uploadedBytes += bytes;
    }
}

/// @brief ページ表 (ページの場所を引く表) を作り直す。どのページも GPU 上の番号 (bindless index) が付いてからでないと作れない。
bool RebuildPageTable(ResourceManager& resources, IRenderResourceOperations& resourceOps, MeshletDrawResources::Stream& stream,
                      const MeshletClusterData& source, uint32_t residentDepth, uint32_t nodeCount)
{
    resourceOps.ExecuteResourceOperation([&] {
        while (stream.descriptors.size() < stream.pages.size()) {
            const auto* buffer = resources.Get(stream.pages[stream.descriptors.size()]);
            const auto descriptor = buffer ? buffer->GetBindlessIndex() : INVALID_BINDLESS_INDEX;
            if (descriptor == INVALID_BINDLESS_INDEX) {
                break;
            }
            stream.descriptors.push_back(descriptor);
        }
    });
    if (stream.descriptors.size() != stream.pages.size()) {
        return false;
    }
    auto rows = source.streamTable;
    for (size_t i = nodeCount; i < rows.size(); i += 3) {
        const uint32_t page = rows[i];
        rows[i] = page < stream.descriptors.size() && source.streamPages[page].depth <= residentDepth
            ? stream.descriptors[page] : INVALID_BINDLESS_INDEX;
    }
    const auto table = resources.Buffers().CreateGpuLocalStructured(rows.data(),
        static_cast<uint32_t>(rows.size()), sizeof(uint32_t));
    if (!table.IsValid()) {
        return false;
    }
    if (stream.table.IsValid()) {
        resources.Release(stream.table);
    }
    stream.table = table;
    stream.tableDepth = residentDepth;
    return true;
}

} // namespace

bool PrepareClusterPages(ResourceManager& resources, IRenderResourceOperations& resourceOps, MeshletDrawResources& state, const RenderMeshItem& item,
    uint32_t desiredDepth, MeshletDrawBuild& build)
{
    // クラスター LOD の詳細データ (ページ) を、予算の範囲内で GPU へ少しずつ送り (ストリーミング)、描画命令へ結び付ける。
    // 呼ばれる時期: 描画の準備で、メッシュごとに。成功したら true。
    // 予算: 全体で 64MiB、1 フレームで送る量は 512KiB まで。frame が変わったときだけ、古いストリームの掃除を行う。
    FBZZ_PROFILE_SCOPE("Meshlet::PreparePages");
    const auto frame = resources.Lifetime().FrameStamp();
    if (state.streamFrame != frame) {
        SweepStreams(resources, state, frame);
    }
    // このメッシュ専用のストリームを取り出す。メッシュの元データが入れ替わっていたら、古いページを解放して作り直す。
    const auto& source = *item.Geometry().clusterLod;
    if (source.streamPages.empty()) {
        return false;
    }
    const uint64_t key = (static_cast<uint64_t>(item.Geometry().vertexBuffer.gen) << 32u) | item.Geometry().vertexBuffer.id;
    auto& stream = state.streams[key];
    if (stream.source.lock() != item.Geometry().clusterLod) {
        ReleaseStream(resources, state, stream);
        stream = {};
        stream.source = item.Geometry().clusterLod;
    }
    stream.lastFrame = frame;
    UploadStreamPages(resources, state, stream, source, desiredDepth);
    if (stream.nextPage == 0) {
        return false;
    }
    // いま GPU に載っている階層の深さ (residentDepth) を求める。同じ深さのページが一部しか載っていなければ、1 つ浅い深さまでを使う。
    uint32_t residentDepth = source.streamPages[stream.nextPage - 1].depth;
    if (stream.nextPage < source.streamPages.size() && source.streamPages[stream.nextPage].depth == residentDepth) {
        if (residentDepth == 0) {
            return false;
        }
        --residentDepth;
    }
    const auto nodeCount = static_cast<uint32_t>(source.streamTable.size() - source.meshletCount * 3u);
    if (stream.tableDepth != residentDepth && !RebuildPageTable(resources, resourceOps, stream, source, residentDepth, nodeCount)) {
        return false;
    }
    // 必要な値をシェーダーの定数と描画命令へ設定して終了する。
    build.pageConstants.nodeCount = nodeCount;
    build.pageConstants.residentDepth = residentDepth;
    build.meshCall.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::MESHLET_PAGE_TABLE)] = stream.table;
    build.meshCall.meshletPages = stream.pages;
    return true;
}

} // namespace fbzz::renderer::meshlet_draw_detail
