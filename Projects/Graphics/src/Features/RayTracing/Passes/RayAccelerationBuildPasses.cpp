/// @file    RayAccelerationBuildPasses.cpp
/// @brief   加速構造 (BLAS・TLAS) を描画グラフの中で構築する 2 つのパス。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#include "RayAccelerationBuildPasses.hpp"
#include <Graphics/RHI/IRayTracingDevice.hpp>

namespace fbzz::renderer {

void RayBlasBuildPass::Setup(PassBuilder& builder) const
{
    // 頂点 (とインデックス) を構築の入力として読み、BLAS を書く。
    // 書いた BLAS は TLAS の構築が BUILD_INPUT で読むので、グラフがこのパスを TLAS の構築より前に並べる。
    using Purpose = PassBuilder::Purpose;
    builder.Read(m_ids.vertices, Purpose::BUILD_INPUT).Write(m_ids.bottomLevel, Purpose::AS_WRITE);
    if (m_ids.indices) {
        builder.Read(*m_ids.indices, Purpose::BUILD_INPUT);
    }
}

void RayBlasBuildPass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    // BLAS の構築命令を DIRECT キューへ記録する。構築は 1 つの AS につき 1 度だけ。
    // 失敗したとき (非同期コンピュートの区間・入力の欠け) は記録しない。その AS は構築済みにならないので、
    // それを読む TLAS の構築も、TLAS を読むディスパッチもバックエンドが拒み、次のフレームの準備が作り直す。
    static_cast<void>(in.core.RayTracing().BuildAccelerationStructure(
        resources.AccelerationStructure(m_ids.bottomLevel), in.core.Resources()));
}

void RayTlasBuildPass::Setup(PassBuilder& builder) const
{
    // すべての BLAS を構築の入力として読み、TLAS を書く。
    // ビューのレイ追跡のパスは同じ TLAS を TRACE_READ で読むので、グラフがこのパスをその前に並べる。
    using Purpose = PassBuilder::Purpose;
    builder.Write(m_topLevel, Purpose::AS_WRITE);
    for (const auto bottom : m_bottomLevels) {
        builder.Read(bottom, Purpose::BUILD_INPUT);
    }
}

void RayTlasBuildPass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    // TLAS の構築命令を記録する。BLAS が構築済みでなければバックエンドが拒み、TLAS は未構築のまま残る。
    static_cast<void>(in.core.RayTracing().BuildAccelerationStructure(
        resources.AccelerationStructure(m_topLevel), in.core.Resources()));
}

FBZZ_DEFINE_PASS_WITH(RayBlasBuildPass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(RayTlasBuildPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
