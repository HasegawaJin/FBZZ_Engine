/// @file    GpuGeometrySelection.cpp
/// @brief   候補とビューを検査し、GPU選択・間接引数生成をビュー別バッファで実行する。
/// @author  Hasegawa Jin
/// @date    2026-10-10
/// @note 同じ頂点・インデックスバッファを共有するメッシュ候補ごとに、GPU が「視錐台に入るか」と「画面上の大きさに合う LOD (詳細度) はどれか」を決め、
/// @note 描画用の間接引数 (ExecuteIndirect の引数) まで作る。CPU は候補の一覧とビュー情報を渡すだけで、結果は CPU に戻さず GPU 上で描画に使う。
/// @note 1 フレームの流れでは、描画物を集めた後・描画コマンドを出す前に、ビュー (メインカメラ・影など) ごとに 1 度呼ばれる。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Visibility/GpuGeometrySelection.hpp>

#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/Scalar/MathUtils.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace fbzz::renderer {
namespace {

/// Dispatch の 1 軸あたりのグループ数の上限 (D3D12 の制限)。
constexpr uint32_t kMaximumDispatchGroups = 65535;
/// 1 回で扱える候補数の上限 (1 グループのスレッド数 × グループ数の上限)。候補 1 つに 1 スレッドを割り当てる。
constexpr uint32_t kMaximumCandidates = kGpuGeometrySelectionGroupSize * kMaximumDispatchGroups;
/// 選択結果 1 件のバイト数。
constexpr uint32_t kDecisionStride = sizeof(GpuGeometryDecision);
/// フレームインフライト数。CPU が GPU より先に進められるフレーム数で、GPU がまだ前のフレームのバッファを読んでいる間に
/// 同じバッファへ書き込まないよう、フレームごとに別のバッファ列 (レーン) を使うために数える。
constexpr uint32_t kFramesInFlight = 3;
/// 視錐台の平面の法線が「長さ 1」からどれだけずれてよいか。シェーダーは法線が単位長である前提で距離を比べる。
constexpr float kPlaneLengthTolerance = 0.01f;
/// 選択用コンピュートシェーダーのパス。
constexpr const char* kSelectionShaderPath = "Assets/Shaders/Pipeline/GpuGeometrySelection.cs.hlsl";

bool ValidateView(const GpuGeometrySelectionView& view)
{
    // ビュー情報を GPU に渡す前に検証する。NaN や、法線が単位長でない平面などの不正な値があれば false を返す
    // (壊れた値のまま渡すと、可視判定や LOD 選択が不定になる)。

    // 視錐台の 6 平面: 全成分が有限で、法線 (xyz) の長さがほぼ 1 であること。
    for (const auto& plane : view.frustumPlanes) {
        float lengthSquared = 0.0f;
        for (float component : plane) {
            if (!math::IsFinite(component)) {
                return false;
            }
        }
        for (uint32_t axis = 0; axis < 3; ++axis) {
            lengthSquared += plane[axis] * plane[axis];
        }
        if (!math::IsFinite(lengthSquared) || std::abs(lengthSquared - 1.0f) > kPlaneLengthTolerance) {
            return false;
        }
    }

    // カメラ位置と投影の係数、投影に関する補助値が有限であること。
    for (float component : view.cameraAndProjectionScale) {
        if (!math::IsFinite(component)) {
            return false;
        }
    }
    for (float component : view.projectionMetrics) {
        if (!math::IsFinite(component)) {
            return false;
        }
    }

    // 投影の値の意味 (GpuGeometrySelectionView の説明を参照): 透視は「ワールドの 1m が距離 1 で何ピクセルか」の係数、
    // 平行投影は距離に依存しない px/m。targetCellPixels は LOD を選ぶときの目標とするセルの画面上の大きさ [px]。
    const float projectionScale = view.cameraAndProjectionScale[3];
    const float orthographicPixelsPerWorld = view.projectionMetrics[0];
    const float targetCellPixels = view.projectionMetrics[1];
    const float minPerspectiveDepth = view.projectionMetrics[2];
    const float orthographicFlag = view.projectionMetrics[3];
    // 係数はどれも正で、平行投影フラグは 0 か 1、平行投影のときは px/m も正であること。
    return projectionScale > 0.0f
        && targetCellPixels > 0.0f
        && minPerspectiveDepth > 0.0f
        && (orthographicFlag == 0.0f || orthographicFlag == 1.0f)
        && (orthographicFlag == 0.0f || orthographicPixelsPerWorld > 0.0f);
}

bool ValidateLodRange(const GpuGeometryLodRange& lod, float previousCellSize, bool first,
    uint32_t indexCapacityElements, uint32_t vertexCapacityElements)
{
    // LOD 1 つの範囲を検証する。32 ビットの足し算が溢れないよう、終端は 64 ビットで計算する。
    const uint64_t indexEnd = static_cast<uint64_t>(lod.startIndex) + lod.indexCount;
    const uint64_t vertexEnd = static_cast<uint64_t>(static_cast<uint32_t>(lod.baseVertex))
        + lod.vertexCount;
    // 生成する間接引数が三角形の単位に揃い、二つの共有バッファに収まることを確かめる。
    const bool validIndexRange = lod.indexCount != 0 && lod.indexCount % 3u == 0
        && indexEnd <= indexCapacityElements;
    const bool validVertexRange = lod.baseVertex >= 0 && lod.vertexCount != 0
        && vertexEnd <= vertexCapacityElements;
    if (!validIndexRange || !validVertexRange) {
        return false;
    }
    // 同じ候補内の LOD はセル幅の小さい順に並び、GPU が選択順をたどれる必要がある。
    if (!math::IsFinite(lod.cellSizeWorld) || lod.cellSizeWorld <= 0.0f) {
        return false;
    }
    return first || lod.cellSizeWorld >= previousCellSize;
}

bool ValidateCandidate(const GpuGeometryCandidate& candidate, uint32_t indexCapacityElements, uint32_t vertexCapacityElements)
{
    // LOD 数は 1 以上で、固定長の配列の大きさ以内。
    if (candidate.lodCount == 0 || candidate.lodCount > kGpuGeometryMaxLods) {
        return false;
    }
    // ワールド空間の AABB (軸並行の箱) が有限で、最小点が最大点を超えていないこと。
    for (uint32_t axis = 0; axis < 3; ++axis) {
        if (!math::IsFinite(candidate.boundsMin[axis]) || !math::IsFinite(candidate.boundsMax[axis])
            || candidate.boundsMin[axis] > candidate.boundsMax[axis]) {
            return false;
        }
    }
    // 各 LOD の範囲を検証する。LOD は細かいもの (0) から粗いものの順に並ぶ。
    float previousCellSize = 0.0f;
    for (uint32_t lodIndex = 0; lodIndex < candidate.lodCount; ++lodIndex) {
        const GpuGeometryLodRange& lod = candidate.lods[lodIndex];
        if (!ValidateLodRange(lod, previousCellSize, lodIndex == 0, indexCapacityElements, vertexCapacityElements)) {
            return false;
        }
        previousCellSize = lod.cellSizeWorld;
    }
    return true;
}

bool ValidateCandidates(std::span<const GpuGeometryCandidate> candidates,
    uint32_t indexCapacityElements, uint32_t vertexCapacityElements)
{
    // 候補の一覧を GPU に渡す前に検証する。件数がシェーダーで扱える範囲か、LOD の範囲が実在するインデックス/頂点バッファに収まるか、
    // LOD がセル幅の昇順に並んでいるかを確かめる。1 つでも不正なら false (範囲外のバッファ読み取りで GPU が不正な動作をするのを防ぐ)。

    // 候補が 0 件、多すぎる、またはバッファが空なら選択できない。
    if (candidates.empty() || candidates.size() > kMaximumCandidates
        || indexCapacityElements == 0 || vertexCapacityElements == 0) {
        return false;
    }

    // 必要なグループ数 (切り上げ) が Dispatch の上限内かを 64 ビットで確かめる。
    const uint64_t groupCount =
        (static_cast<uint64_t>(candidates.size()) + kGpuGeometrySelectionGroupSize - 1u)
        / kGpuGeometrySelectionGroupSize;
    if (groupCount == 0 || groupCount > kMaximumDispatchGroups) {
        return false;
    }

    // 候補を 1 つずつ検証する。
    return std::all_of(candidates.begin(), candidates.end(), [&](const GpuGeometryCandidate& candidate) {
        return ValidateCandidate(candidate, indexCapacityElements, vertexCapacityElements);
    });
}

/// GPU が書き込める (UAV を持つ) 構造化バッファの貸し出し置き場。
/// 要素数は 2 の累乗に切り上げ (似た大きさを同じバッファで使い回すため)、フレームごとのレーン (kFramesInFlight 本) に分けて、
/// GPU がまだ使っているかもしれない過去フレームのバッファを現在のフレームが上書きしないようにする。
/// 1 フレームの間は借りるたびに次のバッファを返し、フレームが変わると借り始めの位置に戻る。
class WritableStructuredBufferPool {
public:
    /// 要素数 elementCount・要素の大きさ stride のバッファを 1 つ借りる。確保できなければ無効なハンドルを返す。
    ResourceHandle<StructuredBufferTag> Acquire(ResourceManager& resources,
        uint32_t elementCount, uint32_t stride)
    {
        if (elementCount == 0 || stride == 0) {
            return {};
        }
        // フレームが変わっていれば、借り始めの位置を戻す。
        ResetForResources(resources);

        // 要素数を 2 の累乗へ切り上げる (32 ビットを超える場合は失敗)。
        uint32_t capacity = 1;
        while (capacity < elementCount) {
            if (capacity > std::numeric_limits<uint32_t>::max() / 2u) {
                return {};
            }
            capacity *= 2u;
        }

        // 大きさが同じバッファのまとまり (バケット) のうち、現在のフレームのレーンを選ぶ。借りられるバッファが残っていなければ新しく作る。
        Bucket& bucket = BucketFor(capacity, stride);
        auto& lane = bucket.lanes[m_lane];
        if (bucket.next >= lane.size()) {
            const auto handle = resources.Buffers().CreateRWStructured(nullptr, capacity, stride);
            const auto* buffer = resources.Get(handle);
            if (!handle.IsValid() || !buffer || buffer->GetElementCount() < capacity
                || buffer->GetStride() != stride || buffer->GetSize() < static_cast<size_t>(capacity) * stride
                || buffer->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX) {
                // 作ったバッファが条件 (大きさ・要素幅・書き込み用の番号) を満たさなければ、プールの持ち物にならないので、ここで解放する。
                // 解放しないと、ディスクリプター (GPU がバッファを参照するための番号) が尽きた後に不良バッファが溜まり続ける。
                if (handle.IsValid()) {
                    resources.Release(handle);
                }
                return {};
            }
            lane.push_back(handle);
        }
        return lane[bucket.next++];
    }

    /// プールの全バッファを GPU へ返し、初期状態に戻す。
    void ReleaseAll(ResourceManager& resources)
    {
        for (Bucket& bucket : m_buckets) {
            for (auto& lane : bucket.lanes) {
                for (ResourceHandle<StructuredBufferTag> handle : lane) {
                    if (handle.IsValid()) {
                        resources.Release(handle);
                    }
                }
            }
        }
        m_buckets.clear();
        m_frame = std::numeric_limits<uint64_t>::max();
        m_lane = 0;
    }

private:
    struct Bucket {
        uint32_t capacity = 0;  ///< バケットの容量 (要素数)。
        uint32_t stride = 0;  ///< 要素のバイト数。
        size_t next = 0;  ///< 次に使うバッファの位置。
        std::array<std::vector<ResourceHandle<StructuredBufferTag>>, kFramesInFlight> lanes;  ///< フレームインフライトごとのバッファの列。
    };

    /// フレーム番号が前回と違えば、新しいフレームの最初の貸し出しなので、使うレーンを切り替えて借り始めの位置を戻す。
    void ResetForResources(ResourceManager& resources)
    {
        if (m_frame != resources.Lifetime().FrameStamp()) {
            m_frame = resources.Lifetime().FrameStamp();
            m_lane = static_cast<size_t>(m_frame % kFramesInFlight);
            for (Bucket& bucket : m_buckets) {
                bucket.next = 0;
            }
        }
    }

    /// 要素数と要素幅が同じバケットを探し、無ければ作る。
    Bucket& BucketFor(uint32_t capacity, uint32_t stride)
    {
        for (Bucket& bucket : m_buckets) {
            if (bucket.capacity == capacity && bucket.stride == stride) {
                return bucket;
            }
        }
        m_buckets.push_back(Bucket{capacity, stride, 0, {}});
        return m_buckets.back();
    }

    std::vector<Bucket> m_buckets;  ///< サイズ別のバケット。
    uint64_t m_frame = std::numeric_limits<uint64_t>::max();  ///< 最後に使ったフレーム。
    size_t m_lane = 0;  ///< 現在のレーン。
};

} // namespace

/// GPU 選択が使う GPU リソース (入力・出力バッファのプールとシェーダー) の入れ物。
struct GpuGeometrySelection::State {
    DynamicStructuredBufferPool candidateInputs{1};  ///< 候補入力の動的バッファプール。
    DynamicStructuredBufferPool viewInputs{1};  ///< ビュー入力の動的バッファプール。
    WritableStructuredBufferPool decisions;  ///< 選択結果のバッファプール。
    WritableStructuredBufferPool arguments;  ///< 間接引数のバッファプール。
    ResourceHandle<ShaderTag> computeShader{};  ///< 選択用のコンピュートシェーダー。

    /// @brief 持ち主の ReleaseResources から呼ぶ。プールの GPU バッファを返し、シェーダーの控えを空にする。
    void ReleaseAll(ResourceManager& resources)
    {
        // 入力・出力のバッファプールを返し、シェーダーも読み直せるよう空にする。
        candidateInputs.ReleaseAll(resources);
        viewInputs.ReleaseAll(resources);
        decisions.ReleaseAll(resources);
        arguments.ReleaseAll(resources);
        computeShader = {};
    }
};

GpuGeometrySelection::GpuGeometrySelection()
    : m_state(std::make_unique<State>())
{
    // 生成時は GPU リソースを持たず、空の State だけ作る。
}

GpuGeometrySelection::~GpuGeometrySelection()
{
    // メンバーの破棄前に登録を外し、ReleaseResources が破棄済みの State に触れないようにする。
    m_binding.Unbind();
}

void GpuGeometrySelection::CreateResources(ResourceManager&)
{
    // バッファとシェーダーは使う時に確保する。作り直しは ReleaseResources 後の最初の Prepare が行う。
}

void GpuGeometrySelection::ReleaseResources(ResourceManager& resources)
{
    // ResourceManager のリセットや終了の通知で呼ばれ、借りていた GPU バッファを返す。
    if (m_state) {
        m_state->ReleaseAll(resources);
    }
}

bool GpuGeometrySelection::Prepare(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources,
    const GpuGeometrySelectionInput& input, GpuGeometryDispatch& out)
{
    // 選択処理を準備してすぐに Dispatch (コンピュートシェーダーの実行を GPU に依頼) する。成功すると out に結果バッファの情報が入る。
    // 準備 (PrepareDispatch) と実行 (TryDispatch) のどちらかが失敗したら false を返し、out は変えない。
    ComputeCall compute;
    GpuGeometryDispatch prepared;
    if (!PrepareDispatch(commands, info, resources, input, compute, prepared) || !commands.TryDispatch(compute, resources)) {
        return false;
    }
    out = prepared;
    return true;
}

bool GpuGeometrySelection::PrepareDispatch(IRenderContext& commands, const IRendererInfo& info, ResourceManager& resources,
    const GpuGeometrySelectionInput& input, ComputeCall& compute, GpuGeometryDispatch& out)
{
    const auto& [view, candidates, indexCapacityElements, vertexCapacityElements] = input;
    // 選択処理の準備だけ行い、実行内容 (ComputeCall) を compute に返す。実行は呼び出し側 (別の Dispatch とまとめて出したいとき) に任せる。
    // 流れ: 入力の検証 → シェーダーの読み込み → 4 つのバッファを借りる → 大きさの確認 → 候補とビューを GPU バッファへコピー → ComputeCall の組み立て。

    // 間接描画に対応していない GPU、または入力が不正なときは何もしない。
    if (!m_state || !info.SupportsIndirectDraw() || !ValidateView(view)
        || !ValidateCandidates(candidates, indexCapacityElements, vertexCapacityElements)) {
        return false;
    }

    // 寿命は持ち主のフックが持つ。Reset や Manager の付け替えでは ReleaseResources が先に呼ばれる。
    // この持ち主を ResourceManager に登録 (リセット時に GPU バッファを返してもらうため)。
    m_binding.Bind(resources, *this);
    State& state = *m_state;
    // シェーダーは初回だけ読み込み、以降は使い回す。
    if (!resources.Get(state.computeShader)) {
        state.computeShader = resources.Shaders().Load(kSelectionShaderPath);
    }
    if (!resources.Get(state.computeShader)) {
        return false;
    }

    // 4 つのバッファを借りる: 候補 (入力)、ビュー (入力)、候補ごとの選択結果 (出力)、候補ごとの間接引数 (出力)。
    const uint32_t candidateCount = static_cast<uint32_t>(candidates.size());
    const auto candidateInput = state.candidateInputs.Acquire(
        resources, candidateCount, sizeof(GpuGeometryCandidate));
    const auto viewInput = state.viewInputs.Acquire(resources, 1, sizeof(GpuGeometrySelectionView));
    const auto decisionOutput = state.decisions.Acquire(resources, candidateCount, kDecisionStride);
    const auto argumentOutput = state.arguments.Acquire(
        resources, candidateCount, kGpuGeometryIndexedArgumentStride);
    if (!candidateInput.IsValid() || !viewInput.IsValid()
        || !decisionOutput.IsValid() || !argumentOutput.IsValid()) {
        return false;
    }

    // ハンドルから実際のバッファを引く (無効なら失敗)。
    const auto* candidateBuffer = resources.Get(candidateInput);
    const auto* viewBuffer = resources.Get(viewInput);
    const auto* decisionBuffer = resources.Get(decisionOutput);
    const auto* argumentBuffer = resources.Get(argumentOutput);
    if (!candidateBuffer || !viewBuffer || !decisionBuffer || !argumentBuffer) {
        return false;
    }

    // プールの各バッファがシェーダーの要素形式と今回の入出力の件数を満たすことを確かめる。
    const auto fitsBuffer = [](const IStructuredBuffer& buffer, size_t stride, uint32_t count, size_t bytes) {
        return buffer.GetStride() == stride && buffer.GetElementCount() >= count && buffer.GetSize() >= bytes;
    };
    const size_t candidateBytes = candidates.size_bytes();
    const size_t decisionBytes = static_cast<size_t>(candidateCount) * kDecisionStride;
    const size_t argumentBytes = static_cast<size_t>(candidateCount) * kGpuGeometryIndexedArgumentStride;
    if (!fitsBuffer(*candidateBuffer, sizeof(GpuGeometryCandidate), candidateCount, candidateBytes)
        || !fitsBuffer(*viewBuffer, sizeof(GpuGeometrySelectionView), 1, sizeof(GpuGeometrySelectionView))
        || !fitsBuffer(*decisionBuffer, kDecisionStride, candidateCount, decisionBytes)
        || !fitsBuffer(*argumentBuffer, kGpuGeometryIndexedArgumentStride, candidateCount, argumentBytes)) {
        return false;
    }

    // ビューに実際の件数を添えて転送し、同じ件数で書き込み先と dispatch を設定する。
    // 候補をコピーし、ビュー情報は実際の候補数を書き足してコピーする (シェーダーは候補数を超えるスレッドを無視する)。
    resources.Update(candidateInput, candidates.data(), candidateBytes);
    GpuGeometrySelectionView viewWithCount = view;
    viewWithCount.candidateCount = candidateCount;
    resources.Update(viewInput, &viewWithCount, sizeof(viewWithCount));

    // コンピュートシェーダーの実行内容を組み立てる: 使うシェーダーと、読み取り (SRV)・書き込み (UAV) のバッファを結び付ける。
    ComputeCall call;
    call.shader = state.computeShader;
    call.srvBuffers[srv::CULL_CANDIDATES] = candidateInput;
    call.srvBuffers[srv::CULL_VIEW] = viewInput;
    call.uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)] = decisionOutput;
    call.uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)] = argumentOutput;
    // 候補 1 つにスレッド 1 つ。必要なグループ数 (切り上げ) を X 方向に並べる。Y・Z は使わない。
    call.dispatchX = (candidateCount - 1u) / kGpuGeometrySelectionGroupSize + 1u;
    call.dispatchY = 1;
    call.dispatchZ = 1;
    // 呼び出し側が後で結果を読むための情報 (選択結果と間接引数のバッファ、候補数)。
    GpuGeometryDispatch prepared;
    prepared.decisions = decisionOutput;
    prepared.indirectArguments = argumentOutput;
    prepared.candidateCount = candidateCount;
    prepared.indirectArgumentOffset = 0;
    compute = std::move(call);
    out = prepared;
    return true;
}

void GpuGeometrySelection::Release(ResourceManager& resources)
{
    // 呼び出し側が GPU バッファを明示的に返すための入口。登録先と同じ ResourceManager のときだけ解放する。
    if (!m_state) {
        return;
    }
    if (!m_binding.IsBoundTo(resources.GetInstanceId())) {
        return;
    }
    ReleaseResources(resources);
}

} // namespace fbzz::renderer
