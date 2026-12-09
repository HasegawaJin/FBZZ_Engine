/// @file    BakedBoneReplay.cpp
/// @brief   GPU に常駐させた骨のサンプルから、既存の RHI プールを使ってボーン行列 (パレット) を描画ごとに再生する。
/// @author  Hasegawa Jin
/// @date    2026-10-12
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Animation/BakedBoneReplay.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <cmath>
#include <limits>
#include <mutex>

namespace fbzz::renderer {
namespace {
/// @brief // 再生 (ベイク済みの骨の動きから骨パレットを作る処理) に使うコンピュートシェーダーと定数バッファの組。
struct ReplayProgram {
    ResourceHandle<ShaderTag> shader; ///< 再生のコンピュートシェーダー。
    ResourceHandle<ConstantBufferTag> constants; ///< 再生の定数バッファ。
};
/// @brief // シェーダーの cbuffer (定数バッファ: 全スレッド共通の小さな引数置き場) と同じ並びの構造体。
/// 並びや大きさが食い違うとシェーダーが誤った値を読むので、static_assert で 80 バイトを固定している。
struct ReplayConstants {
    math::Matrix4 rootInverse;  ///< ルートの逆行列。
    uint32_t nodes, bones, samples, rows;  ///< ノード数・骨数・サンプル数・行数。
};
static_assert(sizeof(ReplayConstants) == 80);

/// @brief 骨姿勢の再生が ResourceManager ごとに 1 つ持つパレット・行の貸出プールと再生プログラムの持ち主。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、Reset では ReleaseResources で返して次の再生で作り直す。
/// @note 再生と解放の直列化に mutex を持つ。解放は描画スレッドへの同期待ちに入り得るため、
/// @note       mutex を持ったまま資源を返してはならない (ReleaseResources は状態を退避してから mutex の外で返す)。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
/// @brief // このクラスは、再生に必要な GPU 資源 (パレット用・行用のバッファプールと再生プログラム) をまとめて持つ。
/// ResourceManager が資源を作り直す・解放するとき、持ち主として通知を受ける。
class BoneReplaySystem final : public IGpuResourceOwner {
public:
    void CreateResources(ResourceManager&) override {}

    void ReleaseResources(ResourceManager& resources) override
    {
        // 資源の返却。mutex の中では「持ち物を手元の変数へ移すだけ」にして、実際の返却は外で行う。
        // 返却は描画スレッドの同期待ちに入ることがあり、mutex を持ったままだと再生側と互いに待ち合ってしまうため。
        DynamicRWStructuredBufferPool palettes;
        DynamicStructuredBufferPool rows;
        ReplayProgram retired;
        {
            std::lock_guard lock(mutex);
            palettes = std::move(palettePool);
            rows = std::move(rowPool);
            retired = program;
            program = {};
        }
        // 返却は描画スレッドへ同期して待つことがある。再生側が同じ mutex を待っていても止まらないよう、ここでは持たない。
        palettes.ReleaseAll(resources);
        rows.ReleaseAll(resources);
        if (retired.shader.IsValid()) {
            resources.Release(retired.shader);
        }
        if (retired.constants.IsValid()) {
            resources.Release(retired.constants);
        }
    }

    /// @note 編集のポンプからの解放は、描画スレッドの再生と重なり得る。再生は全体をこの mutex の下で行う。
    std::recursive_mutex mutex; ///< 再生と状態の退避を直列化する。
    DynamicRWStructuredBufferPool palettePool; ///< 骨パレットの貸出元。
    DynamicStructuredBufferPool rowPool; ///< 再生行の貸出元。
    ReplayProgram program; ///< 再生プログラム。使う時に作る。
};

bool BoneReplayValidBuffer(ResourceManager& resources, ResourceHandle<StructuredBufferTag> h, uint32_t count, uint32_t stride)
{
    // 構造化バッファ (要素が同じ大きさで並ぶ GPU バッファ) が、期待する要素の大きさと数を満たしているか確かめる。
    // GPU に渡す前の検証で、範囲外読み出しを防ぐ。
    const auto* b = resources.Get(h);
    return b && b->GetStride() == stride && b->GetElementCount() >= count && b->GetSize() / stride >= count;
}
bool BoneReplayValidOffset(uint32_t offset, uint32_t nodes, uint32_t samples)
{
    // フレーム先頭の添字 (offset) が正しいか確かめる。1 フレームは nodes 個のサンプルが並ぶので、
    // nodes の倍数であり、そのフレームが全サンプルの範囲に収まっていなければならない。
    return samples >= nodes && offset <= samples - nodes && offset % nodes == 0;
}
}

BoneReplayGpuAsset::~BoneReplayGpuAsset()
{
    // アセットが消えるときに、GPU 上のバッファ 3 つを返す。
    // 作った時と同じ世代 (epoch) の ResourceManager が生きているときだけ返す。リセット後に返すと別の資源を壊すため。
    auto* resources = ResourceLifetime::FindOwner(owner);
    if (!resources || !epoch.IsCurrent(*resources)) {
        return;
    }
    if (samples.IsValid()) {
        resources->Release(samples);
    }
    if (nodes.IsValid()) {
        resources->Release(nodes);
    }
    if (bindings.IsValid()) {
        resources->Release(bindings);
    }
}

/// @brief ノード数と骨数が GPU 側の上限 (ノード 1024、骨 128) 内で、0 でないか。
bool BoneReplayDimensionsValid(uint32_t nodeCount, uint32_t boneCount)
{
    return nodeCount && nodeCount <= 1024 && boneCount && boneCount <= 128;
}

/// @brief 行ごとに、参照するフレームの位置が範囲内か、補間係数 (0 から 1) が正しい数かを調べる。
/// @param[in] asset 参照先のアセット。
/// @param[in] rows 検証する行。
/// @return 全行が正しければ true。不正な値を GPU へ渡すと範囲外を読むため、先に弾く。
bool BoneReplayRowsValid(const BoneReplayGpuAsset& asset, std::span<const BoneReplayRow> rows)
{
    // 0 以上 1 以下の有限な数かを返す補間係数用の検証。
    const auto isUnitWeight = [](float value) {
        return std::isfinite(value) && value >= 0.0f && value <= 1.0f;
    };
    for (const auto& row : rows) {
        const bool validSourceFrames = BoneReplayValidOffset(row.first, asset.nodeCount, asset.sampleCount)
            && BoneReplayValidOffset(row.second, asset.nodeCount, asset.sampleCount);
        const bool validTargetFrames = BoneReplayValidOffset(row.targetFirst, asset.nodeCount, asset.sampleCount)
            && BoneReplayValidOffset(row.targetSecond, asset.nodeCount, asset.sampleCount);
        if (!validSourceFrames || !validTargetFrames) {
            return false;
        }
        if (row.padding || !isUnitWeight(row.alpha) || !isUnitWeight(row.targetAlpha) || !isUnitWeight(row.blendWeight)) {
            return false;
        }
    }
    return true;
}

std::unique_ptr<BoneReplayGpuAsset> UploadBakedBoneReplay(ResourceManager& resources,
    const BoneReplaySource& source, BoneReplayStatus& status)
{
    // ベイク済みの骨のアニメーション (サンプル・ノード・骨の対応付け) を GPU 専用メモリへ一度だけ送る。
    // アセットを読み込んだとき 1 回呼ばれ、以後の再生 (ReplayBakedBones) はこの GPU 上のデータを読む。
    // 検証に失敗したら空を返し、status に理由を入れる。
    status = BoneReplayStatus::INVALID_SOURCE;
    // 1 サンプルは 48 バイト (位置・回転・拡大の float4 を 3 つ)。ノード数と骨数には GPU 側の上限 (1024 と 128) がある。
    // サンプル数をノード数で割る前に、GPU の骨格上限内であることを確認する。
    if (!BoneReplayDimensionsValid(source.nodeCount, source.boneCount)) {
        return {};
    }
    // サンプルの総数がノード数でちょうど割れる (= 全フレームがそろっている) かを確かめる。
    const size_t sampleCount = source.samples.size() / 48;
    const bool wholeFrames = !source.samples.empty() && source.samples.size() % 48 == 0
        && sampleCount <= UINT32_MAX && sampleCount % source.nodeCount == 0;
    if (!wholeFrames) {
        return {};
    }
    // ノードは 1 件 16 バイト、骨の対応付けは 1 件 80 バイト (行列 64 + 添字を含む 16)。表の大きさが件数と合うかを確かめる。
    if (source.nodes.size() != static_cast<uint64_t>(source.nodeCount) * 16
        || source.bindings.size() != static_cast<uint64_t>(source.boneCount) * 80) {
        return {};
    }

    // 3 つの表を GPU 専用バッファへ送る。同時に、どの ResourceManager のどの世代で作ったかを記録しておく。
    // 三つの表を受け渡す所有元と世代を記録し、すべてのアップロード後に照合する。
    auto asset = std::make_unique<BoneReplayGpuAsset>();
    asset->owner = resources.GetInstanceId();
    asset->epoch = resources.Lifetime().CurrentEpoch();
    asset->nodeCount = source.nodeCount;
    asset->boneCount = source.boneCount;
    asset->sampleCount = static_cast<uint32_t>(sampleCount);
    asset->rootInverse = source.rootInverse;
    asset->samples = resources.Buffers().CreateGpuLocalStructured(source.samples.data(), asset->sampleCount, 48);
    asset->nodes = resources.Buffers().CreateGpuLocalStructured(source.nodes.data(), asset->nodeCount, 16);
    asset->bindings = resources.Buffers().CreateGpuLocalStructured(source.bindings.data(), asset->boneCount, 80);
    // 作成の途中でリセットが起きていないかを確かめる関数。所有者と世代が作成時のままなら真。
    const auto matchesResourceEpoch = [&] {
        return asset->owner == resources.GetInstanceId() && asset->epoch.IsCurrent(resources);
    };
    const bool readyInSameEpoch = matchesResourceEpoch()
        && BoneReplayValidBuffer(resources, asset->samples, asset->sampleCount, 48)
        && BoneReplayValidBuffer(resources, asset->nodes, asset->nodeCount, 16)
        && BoneReplayValidBuffer(resources, asset->bindings, asset->boneCount, 80)
        && matchesResourceEpoch();
    if (!readyInSameEpoch) {
        // 生成中にリセットされると新世代の表も混ざり得るため、返されたハンドルを個別に解放する。
        resources.Release(asset->samples);
        resources.Release(asset->nodes);
        resources.Release(asset->bindings);
        asset->samples = {};
        asset->nodes = {};
        asset->bindings = {};
        status = BoneReplayStatus::RESOURCE_FAILED;
        return {};
    }
    // GPU に常駐するバイト数を記録する (統計や予算の確認用)。
    asset->residentBytes = source.samples.size() + source.nodes.size() + source.bindings.size();
    status = BoneReplayStatus::OK;
    return asset;
}

BoneReplayResult ReplayBakedBones(const RenderViewInputs& ctx, const BoneReplayGpuAsset& asset,
                                 std::span<const BoneReplayRow> rows, ResourceHandle<ShaderTag> shaderOverride)
{
    // 骨パレット (各骨の最終的な変換行列の並び) を、GPU のコンピュートシェーダーで作る。
    // 1 行 = 1 体のキャラクターの 1 フレーム分。行ごとに「どの 2 フレームをどれだけ補間するか」を受け取る。
    // フレームの描画準備中に呼ばれ、結果のパレットは後段のスキニングが読む。失敗時は status で理由を返す。
    // 資源の持ち主を取り出し、再生中は mutex で他スレッドの解放と重ならないようにする。
    BoneReplaySystem& system = ctx.resources.Lifetime().AcquireOwnedSystem<BoneReplaySystem>();
    std::lock_guard lock(system.mutex);
    BoneReplayResult result;
    // bindless (テクスチャやバッファを番号で参照する仕組み) が使えない GPU では、この経路は使えない。
    if (!ctx.info.GetCapabilities().bindless) {
        return result;
    }
    // ここから先は入力の検証。アセットが別のデバイス世代のものでないか、上限や大きさが正しいかを調べる。
    result.status = BoneReplayStatus::INVALID_SOURCE;
    if (asset.owner != ctx.resources.GetInstanceId() || !asset.epoch.IsCurrent(ctx.resources)) {
        return result;
    }
    if (!BoneReplayDimensionsValid(asset.nodeCount, asset.boneCount)) {
        return result;
    }
    if (!BoneReplayValidBuffer(ctx.resources, asset.samples, asset.sampleCount, 48)
        || !BoneReplayValidBuffer(ctx.resources, asset.nodes, asset.nodeCount, 16)
        || !BoneReplayValidBuffer(ctx.resources, asset.bindings, asset.boneCount, 80)) {
        return result;
    }

    // 行ごとに、参照するフレームの位置が範囲内か、補間係数 (0 から 1) が正しい数かを調べる。
    // 不正な値を GPU へ渡すと範囲外を読むため、先に弾く。行数の上限 65535 は Dispatch の Y 方向の上限に合わせている。
    // 各行で参照するフレームと補間係数を検証してから、GPU の出力を用意する。
    result.status = BoneReplayStatus::INVALID_ROW;
    if (rows.empty() || rows.size() > 65535 || rows.size() > UINT32_MAX / asset.boneCount) {
        return result;
    }
    if (!BoneReplayRowsValid(asset, rows)) {
        return result;
    }
    // シェーダー (呼び出し元の指定が無ければ既定のもの) と定数バッファを、無ければここで作る。
    ReplayProgram& program = system.program;
    if (!shaderOverride.IsValid() && !ctx.resources.Get(program.shader)) {
        program.shader = ctx.resources.Shaders().Load("Assets/Shaders/Pipeline/Skinning/BakedBoneReplay.cs.hlsl");
    }
    const auto shader = shaderOverride.IsValid() ? shaderOverride : program.shader;
    if (!ctx.resources.Get(program.constants)) {
        program.constants = ctx.resources.Buffers().CreateConstant(sizeof(ReplayConstants));
    }
    // 出力の骨パレットと、行データ用のバッファをプールから借りる。プールは毎フレーム使い回す貸出用の置き場。
    const auto palette = system.palettePool.Acquire(ctx.resources, rows.size() * asset.boneCount, sizeof(math::Matrix4));
    const auto rowBuffer = system.rowPool.Acquire(ctx.resources, rows.size(), sizeof(BoneReplayRow));
    result.status = BoneReplayStatus::RESOURCE_FAILED;
    // 必要な資源がそろい、出力が UAV (シェーダーから書き込めるバッファ) として bindless 番号を持っているかを確かめる。
    const auto* output = ctx.resources.Get(palette);
    if (!ctx.resources.Get(shader) || !ctx.resources.Get(program.constants) || !rowBuffer.IsValid()
        || !output || output->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX) {
        return result;
    }
    // 定数と行データを GPU のバッファへ書き込む。
    const ReplayConstants constants{asset.rootInverse, asset.nodeCount, asset.boneCount, asset.sampleCount, static_cast<uint32_t>(rows.size())};
    ctx.resources.Update(program.constants, &constants, sizeof(constants));
    ctx.resources.Update(rowBuffer, rows.data(), rows.size_bytes());
    // コンピュートの呼び出し内容を組み立てる。入力 (SRV: 読み取り専用) と出力 (UAV: 書き込み可能) をスロットへ割り当てる。
    ComputeCall call;
    call.shader = shader;
    call.constantBuffers[cb::BAKE_REPLAY] = program.constants;
    call.srvBuffers[srv::BAKE_SAMPLES] = asset.samples;
    call.srvBuffers[srv::BAKE_NODES] = asset.nodes;
    call.srvBuffers[srv::BAKE_BINDINGS] = asset.bindings;
    call.srvBuffers[srv::BAKE_ROWS] = rowBuffer;
    call.uavBuffers[StructuredUavIndex(uav::BAKE_PALETTE)] = palette;
    // Dispatch の大きさを決める。X は骨を 64 個ずつ (シェーダーのスレッド数と同じ) に分けた数、Y は行数。
    call.dispatchX = (asset.boneCount - 1) / 64 + 1;
    call.dispatchY = static_cast<uint32_t>(rows.size());
    // コマンドリストへ Dispatch (コンピュートシェーダーの実行) を積む。積めなければ失敗として返す。
    result.status = BoneReplayStatus::DISPATCH_FAILED;
    if (!ctx.commands.TryDispatch(call, ctx.resources)) {
        return result;
    }
    result.status = BoneReplayStatus::OK;
    result.palette = palette;
    result.rowUploadBytes = rows.size_bytes() + sizeof(constants);
    result.dispatchCount = 1;
    return result;
}

void ReleaseBakedBoneReplayCaches(ResourceManager& resources)
{
    // 再生用のキャッシュ (バッファプールと再生プログラム) をすべて返す。リセット時や終了時に呼ばれる。
    // 持ち主が無ければ何も借りていない。解放のために作らない。
    if (auto* system = resources.Lifetime().TryGetOwnedSystem<BoneReplaySystem>()) {
        system->ReleaseResources(resources);
    }
}
}
