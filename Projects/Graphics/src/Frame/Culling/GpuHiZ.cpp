/// @file    GpuHiZ.cpp
/// @brief   実描画深度から最遠値の GPU 階層を構築する。
/// @author  Hasegawa Jin
/// @date    2026-11-07
/// @note Hi-Z (Hierarchical Z = 階層化した深度) の構築。遮蔽カリング (手前の物に隠れて見えない物を省く処理) のために、
/// @note 実際に描いた深度バッファを段ごとに縮小した「ピラミッド」にする。各段の 1 要素は、下の段の 2x2 要素のうち最も奥 (遠い) の深度。
/// @note 1 フレームの流れでは、不透明物の深度を描いた直後 (遮蔽用の深度プリパスの後) に呼ばれ、後続の CullOccludedMeshes が
/// @note 物体の範囲をこのピラミッドと比べて「完全に隠れているか」を GPU 上で判定する。
/// @note 最も遠い値を保持するのは、そこより奥にある物体は確実に隠れる、という保守的 (見えるものを消さない) な判定にできるため。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include "../../RHI/Commands/GpuCullDrawQueue.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <array>
#include <limits>

namespace fbzz::renderer {
namespace {

/// 以下の定数はシェーダー (GpuHiZ.cs.hlsl) の同名の定数と一致させる。
/// 最下段 1 要素が覆う元の深度ピクセル数 (4x4)。最下段を粗くして、バッファの量と構築の負荷を減らす。
constexpr uint32_t BASE_TILE = 4;
/// コンピュートシェーダーのスレッドグループの 1 辺 (8x8 = 64 スレッド)。
constexpr uint32_t THREAD_GROUP_SIDE = 8;
/// 1 回の Dispatch で作る段数。グループ共有メモリ内で 2x2 の集約を重ねられる回数 (8x8 → 1x1 の 3 回 + 最初の 1 段)。
constexpr uint32_t LEVELS_PER_DISPATCH = 4;
/// D3D12 の Dispatch の 1 軸あたりのグループ数の上限。
constexpr uint32_t MAX_DISPATCH_GROUPS = 65535;
/// 段数の上限。幅・高さは 32 ビット整数なので半分にしていっても 32 段を超えない。
constexpr uint32_t MAX_LEVELS = std::numeric_limits<uint32_t>::digits;
/// 全段を作るのに必要な Dispatch 回数の上限 (4 段ずつ、切り上げ)。
constexpr uint32_t MAX_DISPATCHES = (MAX_LEVELS + LEVELS_PER_DISPATCH - 1) / LEVELS_PER_DISPATCH;

struct PyramidLevel {
    uint32_t width;  ///< 階層の 1 段の幅 [px]。
    uint32_t height;  ///< 階層の 1 段の高さ [px]。
    uint32_t offset;  ///< バッファ内の先頭位置。
};

struct HiZBuildConstants {
    std::array<uint32_t, 4> sourceRect;  ///< 元の深度の矩形。
    std::array<uint32_t, LEVELS_PER_DISPATCH> outputOffsets;  ///< 1 回の Dispatch で書く各段の出力位置。
    uint32_t sourceOffset;  ///< 元の深度の先頭位置。
    uint32_t levelCount;  ///< この Dispatch で作る段数。
    uint32_t readDepth;  ///< 深度バッファを読むか。
    uint32_t reversedZ;  ///< 反転 Z か。
};
static_assert(sizeof(HiZBuildConstants) == 48);

/// @brief HiZ 構築が ResourceManager ごとに持つ GPU 資源の持ち主。
/// @note 寿命は IGpuResourceOwner のフックが持つ。Reset では ReleaseResources で返し、次の構築で作り直す。
struct HiZResources final : IGpuResourceOwner {
    DynamicRWStructuredBufferPool depths; ///< 階層の深度を書き出すバッファの貸出プール。
    std::array<ResourceHandle<ConstantBufferTag>, MAX_DISPATCHES> constants; ///< Dispatch ごとの定数バッファ。
    ResourceHandle<ShaderTag> shader; ///< 階層構築のコンピュートシェーダー。

    void CreateResources(ResourceManager&) override
    {
        // 作成は構築のたびに必要なぶんだけ行うので、ここでは何もしない。
        // 使う時に作る。ReleaseResources 後は空の状態から始まる。
    }

    void ReleaseResources(ResourceManager& resources) override
    {
        // デバイス再作成や終了時に呼ばれ、持っている GPU リソースをすべて返す。
        depths.ReleaseAll(resources);
        for (const auto handle : constants) {
            if (handle.IsValid()) {
                resources.Release(handle);
            }
        }
        constants = {};
        shader = {};
    }
};

uint32_t RoundUpDivide(uint32_t value, uint32_t divisor)
{
    // 切り上げ除算。端数が出るとき 1 つ多く数える (例: 5 ピクセルを 4 ピクセルずつ → 2 タイル)。
    return value / divisor + (value % divisor != 0);
}

/// ビューポート指定を描画先の大きさで確定する。すべて 0 なら描画先全体を対象にする。
/// 指定範囲が空、または描画先からはみ出すときは false を返す。
bool ResolveHiZViewport(HiZViewport& viewport, uint32_t targetWidth, uint32_t targetHeight)
{
    if (viewport.width == 0 && viewport.height == 0 && viewport.x == 0 && viewport.y == 0) {
        viewport.width = targetWidth;
        viewport.height = targetHeight;
    }
    return !(viewport.width == 0 || viewport.height == 0 || viewport.x >= targetWidth || viewport.y >= targetHeight
        || viewport.width > targetWidth - viewport.x || viewport.height > targetHeight - viewport.y);
}

/// 階層の各段のサイズとバッファ内の位置を、1x1 になるまで半分にしながら求める。全段を 1 本のバッファに連結して置く。
/// 最下段は、ビューポートを 4x4 ピクセルごとにまとめた個数。1 軸のグループ数が D3D12 の上限を超える巨大な解像度や、全体のバイト数が 32 ビットに収まらない場合は false を返す。
bool ComputePyramidLevels(const HiZViewport& viewport, std::array<PyramidLevel, MAX_LEVELS>& levels, uint32_t& levelCount, uint32_t& depthCount)
{
    uint32_t width = RoundUpDivide(viewport.width, BASE_TILE), height = RoundUpDivide(viewport.height, BASE_TILE);
    if (RoundUpDivide(width, THREAD_GROUP_SIDE) > MAX_DISPATCH_GROUPS
        || RoundUpDivide(height, THREAD_GROUP_SIDE) > MAX_DISPATCH_GROUPS) {
        return false;
    }
    levelCount = 0;
    depthCount = 0;
    for (;;) {
        // 全体のバイト数が 32 ビットに収まらなければ、シェーダー側のオフセットが表せないので諦める。
        const auto size = uint64_t{width} * height;
        if (size + depthCount > (std::numeric_limits<uint32_t>::max)() / sizeof(float)) {
            return false;
        }
        levels[levelCount++] = {width, height, depthCount};
        depthCount += static_cast<uint32_t>(size);
        if (width == 1 && height == 1) {
            return true;
        }
        width = RoundUpDivide(width, 2);
        height = RoundUpDivide(height, 2);
    }
}

/// 1 回の Dispatch ぶんの構築設定 (ComputeCall と定数) を作る。4 段ずつ Dispatch に分けるうちの index 番目。
/// 定数バッファを Dispatch ごとに別にするのは、実行時にすべてが同じ内容を見てしまうのを防ぐため。作れなければ false。
struct HiZDispatchInput {
    ResourceHandle<TextureTag> depth;                   ///< 元の深度テクスチャ。
    ResourceHandle<StructuredBufferTag> output;         ///< ピラミッドの書き出し先。
    const std::array<PyramidLevel, MAX_LEVELS>& levels; ///< 各段のサイズと位置。
    uint32_t levelCount;                                ///< 段数。
    HiZViewport viewport;                               ///< 確定したビューポート。
    bool reversedZ;                                     ///< 反転 Z か。
};

bool MakeHiZDispatch(ResourceManager& resources, HiZResources& cache, const HiZDispatchInput& in, uint32_t index, ComputeCall& compute)
{
    auto& bufferHandle = cache.constants[index];
    if (!resources.Get(bufferHandle)) {
        bufferHandle = resources.Buffers().CreateConstant(sizeof(HiZBuildConstants));
    }
    if (!resources.Get(bufferHandle)) {
        return false;
    }
    // シェーダー・定数バッファ・出力バッファ (UAV) を結び付ける。
    compute.shader = cache.shader;
    compute.constantBuffers[cb::HIZ_BUILD] = bufferHandle;
    compute.uavBuffers[StructuredUavIndex(uav::HIZ_PYRAMID)] = in.output;
    const uint32_t first = index * LEVELS_PER_DISPATCH;
    HiZBuildConstants constants{};
    constants.levelCount = (std::min)(LEVELS_PER_DISPATCH, in.levelCount - first);
    constants.reversedZ = in.reversedZ;
    // 最初の Dispatch は実際の深度テクスチャから読み、2 回目以降は直前に作った最後の段 (バッファ内) から読む。
    if (first == 0) {
        constants.sourceRect = {in.viewport.x, in.viewport.y, in.viewport.width, in.viewport.height};
        constants.readDepth = 1;
        compute.srvInputs[srv::DEPTH] = in.depth;
    } else {
        const auto& previous = in.levels[first - 1];
        constants.sourceRect = {0, 0, previous.width, previous.height};
        constants.sourceOffset = previous.offset;
    }
    // この Dispatch が書く各段のバッファ内の位置。
    for (uint32_t i = 0; i < constants.levelCount; ++i) {
        constants.outputOffsets[i] = in.levels[first + i].offset;
    }
    // 設定を定数バッファへ書き込む。
    resources.Update(bufferHandle, &constants, sizeof(constants));
    // 1 グループ (8x8 スレッド) が 1 つの 8x8 要素を担当するので、そのグループ数を求める。
    compute.dispatchX = RoundUpDivide(in.levels[first].width, THREAD_GROUP_SIDE);
    compute.dispatchY = RoundUpDivide(in.levels[first].height, THREAD_GROUP_SIDE);
    return true;
}

/// 深度テクスチャが、Hi-Z の入力として使えるか。単一サンプルの通常 2D で、bindless の番号があり、描画先と同じ大きさのときだけ true。
template<class Texture>
bool IsUsableHiZDepth(const Texture* depthTexture, uint32_t targetWidth, uint32_t targetHeight)
{
    return depthTexture && depthTexture->GetBindlessIndex() != INVALID_BINDLESS_INDEX
        && depthTexture->GetWidth() == targetWidth && depthTexture->GetHeight() == targetHeight
        && depthTexture->GetDepth() == 1;
}

/// ピラミッドの出力バッファが使えるか。SRV と UAV の両方の bindless 番号が必要。
template<class Buffer>
bool IsUsableHiZOutput(const Buffer* buffer)
{
    return buffer && buffer->GetBindlessIndex() != INVALID_BINDLESS_INDEX
        && buffer->GetBindlessUavIndex() != INVALID_BINDLESS_INDEX;
}

/// 構築の途中でフレームが進んだり、描画先の深度が差し替わったりしていないか。変わっていたら中身が信用できない。
bool IsHiZBuildStale(ResourceManager& resources, ResourceHandle<RenderTargetTag> source,
    uint64_t frame, ResourceHandle<TextureTag> depth)
{
    return resources.Lifetime().FrameStamp() != frame || resources.RenderTargets().GetDepthTexture(source) != depth;
}

} // namespace

GpuHiZ BuildGpuHiZ(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources,
    ResourceHandle<RenderTargetTag> source, const HiZViewport& requestedViewport)
{
    // 描画先 source の深度から Hi-Z を作り、結果のバッファを返す。作れなかったとき (GPU 非対応・条件を満たさないなど) は空の結果を返し、
    // 呼び出し側は遮蔽カリングなしで進める。
    // 流れ: 条件の確認 → 各段のサイズ計算 → バッファ・シェーダーの用意 → 4 段ずつ Dispatch (GPU 並列計算) の記録。
    FBZZ_PROFILE_SCOPE("ViewOcclusion::GpuHiZ");
    // 間接描画 (GPU が決めた引数で描く) に対応しない環境や、描画先が無効なときは構築しない。
    if (!info.SupportsIndirectDraw() || !source.IsValid()) {
        return {};
    }
    // 構築の途中でフレームが進んだり深度が差し替わったりしていないか、最後に確かめるために現在値を覚える。
    const auto frame = resources.Lifetime().FrameStamp();
    const auto* target = resources.Get(source);
    if (!target) {
        return {};
    }
    const uint32_t targetWidth = target->GetWidth(), targetHeight = target->GetHeight();
    // Reversed-Z (近い=1、遠い=0 の深度) か。最遠値が min か max かが変わるので、シェーダーへ伝える。
    const bool reversedZ = target->IsReversedZ();
    HiZViewport viewport = requestedViewport;
    if (!ResolveHiZViewport(viewport, targetWidth, targetHeight)) {
        return {};
    }

    // 登録済みの通常 2D RT 深度だけを読む。DX12 の SRV は単一サンプルの R32_FLOAT。
    const auto depth = resources.RenderTargets().GetDepthTexture(source);
    const auto* depthTexture = resources.Get(depth);
    if (!IsUsableHiZDepth(depthTexture, targetWidth, targetHeight)) {
        return {};
    }

    std::array<PyramidLevel, MAX_LEVELS> levels;
    uint32_t levelCount = 0, depthCount = 0;
    if (!ComputePyramidLevels(viewport, levels, levelCount, depthCount)) {
        return {};
    }

    // 同じ CPU フレームの別ビュー・別光源には別のバッファを貸し出す。
    // GPU リソースの持ち主を取得し、シェーダーを (初回だけ) 読み込む。
    HiZResources& cache = resources.Lifetime().AcquireOwnedSystem<HiZResources>();
    if (!resources.Get(cache.shader)) {
        cache.shader = resources.Shaders().Load("Assets/Shaders/Pipeline/GpuHiZ.cs.hlsl");
    }
    if (!resources.Get(cache.shader)) {
        return {};
    }
    // ピラミッドを書き出すバッファを借りる。UAV (シェーダーから書ける) と SRV (読める) の両方の番号が必要。
    // 借りている間にフレームが変わった・深度が差し替わった場合は、中身が信用できないので諦める。
    const auto output = cache.depths.Acquire(resources, depthCount, sizeof(float));
    const auto* buffer = resources.Get(output);
    if (!IsUsableHiZOutput(buffer) || IsHiZBuildStale(resources, source, frame, depth)) {
        return {};
    }

    // 段ごとの定数を分離し、依存する Dispatch の記録結果を 1 回の同期で受け取る。
    // 4 段ずつ Dispatch に分け、Dispatch ごとの設定 (ComputeCall) を作る。
    const uint32_t dispatchCount = RoundUpDivide(levelCount, LEVELS_PER_DISPATCH);
    const HiZDispatchInput dispatchInput{depth, output, levels, levelCount, viewport, reversedZ};
    std::array<ComputeCall, MAX_DISPATCHES> calls;
    for (uint32_t index = 0; index < dispatchCount; ++index) {
        if (!MakeHiZDispatch(resources, cache, dispatchInput, index, calls[index])) {
            return {};
        }
    }
    // 設定を作る間にフレームや深度が変わっていないかの最終確認。
    if (IsHiZBuildStale(resources, source, frame, depth)) {
        return {};
    }

    // 読み取り中は source を DSV として束縛しない。失敗時も描画先を復元する。
    // 深度を書き込み先 (DSV) として束縛したままでは、同じ深度をシェーダーから読めないので、いったん描画先を外す。
    commands.SetRenderTarget({}, resources);
    // 各 Dispatch が記録できたかの受け取り (receipts)。
    std::array<uint8_t, MAX_DISPATCHES> receipts{};
    auto recorded = std::span{receipts}.first(dispatchCount);
    // 段の順に Dispatch を記録する。後の Dispatch は前の結果を読むので、各 Dispatch の間にバリア (書き込み完了を待つ印) が入る。
    // 最後の引数 true は、途中で記録に失敗したら依存する後続の Dispatch を記録せずに止める指定。
    gpu_cull_detail::TryDispatchSequence(commands, resources, std::span{calls}.first(dispatchCount), recorded, true);
    // 描画先とビューポートを元に戻し、呼び出し側が続けて描画できるようにする。
    commands.SetRenderTarget(source, resources);
    if (viewport.x != 0 || viewport.y != 0 || viewport.width != targetWidth || viewport.height != targetHeight) {
        commands.SetViewport(viewport.x, viewport.y, viewport.width, viewport.height);
    }
    // どれかの Dispatch が記録できなかった、またはフレームが変わったなら、ピラミッドは不完全なので使わない。
    if (std::find(recorded.begin(), recorded.end(), uint8_t{0}) != recorded.end()
        || resources.Lifetime().FrameStamp() != frame) {
        return {};
    }
    return {output, viewport.width, viewport.height, reversedZ};
}

} // namespace fbzz::renderer
