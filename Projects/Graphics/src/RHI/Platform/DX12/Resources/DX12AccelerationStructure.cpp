/// @file    DX12AccelerationStructure.cpp
/// @brief   静的 DXR の入力を検証し、加速構造の状態と GPU メモリの遅延解放を管理する。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#include "DX12AccelerationStructure.hpp"
#include "DX12Buffer.hpp"
#include "../DX12Context.hpp"
#include "../Commands/DX12StateTracker.hpp"
#include "../Commands/DX12UploadArena.hpp"
#include "../../../Geometry/PreparedSkinningBackend.hpp"
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Util/HResult.hpp>
#include <cmath>
#include <cstring>
#include <limits>

namespace fbzz::renderer {
namespace {

// インスタンスの変換行列を DXR (DirectX Raytracing: GPU での光線追跡機能) へ渡してよいか調べる。
// NaN や無限大が混じる、最下行が (0,0,0,1) でない (アフィン変換でない)、行列式が 0 (つぶれた変換) のものは、GPU が不定の結果を返すため弾く。
bool ValidRayTransform(const math::Matrix4& transform)
{
    for (const auto& row : transform.m) {
        for (float value : row) {
            if (!std::isfinite(value)) {
                return false;
            }
        }
    }
    if (transform.m[3][0] != 0.0f || transform.m[3][1] != 0.0f
        || transform.m[3][2] != 0.0f || transform.m[3][3] != 1.0f) {
        return false;
    }
    // 3x3 部分の行列式を倍精度で求める。0 だと逆行列が無く、形が平らにつぶれてしまう。
    const auto& m = transform.m;
    const double determinant = static_cast<double>(m[0][0]) * (static_cast<double>(m[1][1]) * m[2][2] - static_cast<double>(m[1][2]) * m[2][1])
        - static_cast<double>(m[0][1]) * (static_cast<double>(m[1][0]) * m[2][2] - static_cast<double>(m[1][2]) * m[2][0])
        + static_cast<double>(m[0][2]) * (static_cast<double>(m[1][0]) * m[2][1] - static_cast<double>(m[1][1]) * m[2][0]);
    return determinant != 0.0 && std::isfinite(determinant);
}

// 加速構造 (光線と三角形の交差を高速に調べるための階層データ。BLAS = 個々のメッシュ、TLAS = それらを配置したシーン全体) を構築するための入力設定を作る。
D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS BuildInputs(
    AccelerationStructureKind kind, uint32_t count)
{
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.Type = kind == AccelerationStructureKind::BOTTOM_LEVEL
        ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL
        : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.NumDescs = count;
    // 構築に時間がかかっても光線追跡を速くする設定。静的なシーンで一度だけ作る用途なので、構築速度より追跡速度を優先している。
    inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    return inputs;
}

// 加速構造本体やスクラッチ (構築中の作業用メモリ) のための、GPU 専用のバッファを作る。
bool CreateRayStorage(ID3D12Device& device, uint64_t bytes, D3D12_RESOURCE_STATES state,
                      Microsoft::WRL::ComPtr<ID3D12Resource>& storage)
{
    // GPU 専用 (DEFAULT) のメモリに置く。CPU からは触らない。
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    // 加速構造の構築は UAV (GPU が読み書きするビュー) として書き込むため、このフラグが必須。
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    // リソースとその置き場を作る。初期状態 (state) は呼び出し側が、用途に合わせて指定する。
    FBZZ_HR_CHECK(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        state, nullptr, IID_PPV_ARGS(&storage)));
    return true;
}

}

// 後始末。GPU が構築や光線追跡でまだ使っているかもしれないので、リソースはフェンス (GPU の進行番号) が追いついてから解放する予約をする。
DX12AccelerationStructure::~DX12AccelerationStructure()
{
    if (m_tracker) {
        // 状態追跡から外す。残すと、同じアドレスの別リソースの状態と取り違える。
        m_tracker->Remove(m_result.Get());
    }
    if (m_tracker) {
        m_tracker->Remove(m_scratch.Get());
    }
    if (m_context) {
        // シェーダーから番号で引くための枠 (バインドレス: 大きな表の番号で参照する方式) を返す。
        m_context->GetDescriptors().FreeBindlessSlot(m_bindlessIndex);
        m_context->GetFrameSync().DeferRelease(m_result);
        m_context->GetFrameSync().DeferRelease(m_scratch);
        // TLAS はそれが指す BLAS のメモリを GPU が読むので、TLAS が解放されるまで BLAS を生かしておく (参照を持っておいた分をここで予約解放する)。
        for (auto& bottomLevel : m_bottomLevels) {
            m_context->GetFrameSync().DeferRelease(bottomLevel);
        }
    }
}

namespace {

/// @brief 位置 (float3 = 12 バイト) が、4 バイト境界に揃い、1 頂点の中に収まるか。
bool ValidPositionLayout(uint32_t stride, uint32_t positionOffset)
{
    return stride >= 12 && stride % 4 == 0 && positionOffset % 4 == 0 && positionOffset <= stride - 12;
}

/// @brief バッファが存在し、期待する種類 (頂点・インデックス) か。
bool IsBufferOfKind(const DX12Buffer* buffer, DX12Buffer::Kind kind)
{
    return buffer && buffer->GetKind() == kind;
}

/// @brief [first, first + count) が available 個の範囲に収まるか。足し算の桁あふれを避けて、引き算で比べる。
bool FitsRange(uint64_t first, uint64_t count, uint64_t available)
{
    return count <= available && first <= available - count;
}

/// @brief スキニング済みの出力が、同じデバイスの有効なリソースとして使えるか。
bool UsablePreparedOutput(const auto& prepared, const auto* context, uint32_t row)
{
    return context && prepared.DeviceIdentity() == context->GetDevice() && prepared.OutputResource(row);
}

/// @brief インデックスありなら、三角形 (3 の倍数) で、すべてのインデックスが頂点数未満か。無しなら、頂点が 3 の倍数で先頭からそのまま三角形になるか。
bool ValidTriangleIndices(const auto& source, const DX12Buffer* indices)
{
    if (!source.indices.IsValid()) {
        return source.indexCount == 0 && source.firstIndex == 0 && source.vertexCount % 3 == 0;
    }
    return IsBufferOfKind(indices, DX12Buffer::Kind::Index)
        && source.indexCount != 0 && source.indexCount % 3 == 0
        && indices->ValidateIndexRange(source.firstIndex, source.indexCount, source.vertexCount);
}

/// @brief バッファの GPU アドレス。アリーナを使う場合は、共有資源全体の先頭ではなく個別のバッファビューを参照する。
D3D12_GPU_VIRTUAL_ADDRESS BufferAddress(DX12Buffer* buffer, DX12UploadArena* arena, bool vertex)
{
    if (!arena) {
        return buffer->GetResource()->GetGPUVirtualAddress();
    }
    return vertex ? buffer->GetVertexView(*arena).BufferLocation : buffer->GetIndexView(*arena).BufferLocation;
}

} // namespace

// BLAS の元になるメッシュ (頂点とインデックス) の情報を検証し、DXR が読める D3D12_RAYTRACING_GEOMETRY_DESC の配列へ変換する。
// 範囲外のインデックスや不正な頂点配置は GPU のクラッシュにつながるので、ここで厳しく調べて、不正なら false を返す。
bool DX12AccelerationStructure::ResolveGeometry(ResourceManager& resources, DX12UploadArena* arena,
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC>& geometry) const
{
    geometry.reserve(m_desc.geometries.size());
    uint64_t primitiveCount = 0;
    for (const auto& source : m_desc.geometries) {
        // スキニング (骨で頂点を動かす処理) 済みの出力があれば、その GPU バッファを頂点として使う。
        const auto* prepared = source.preparedSkinning
            ? &prepared_skinning_detail::TicketFactory::Native(*source.preparedSkinning) : nullptr;
        if (prepared && !UsablePreparedOutput(*prepared, m_context, source.preparedSkinningRow)) {
            return false;
        }
        // 頂点とインデックスのバッファを、ハンドルからリソースマネージャー経由で実体に引き直す。
        auto* vertices = static_cast<DX12Buffer*>(resources.Get(source.vertices));
        auto* indices = static_cast<DX12Buffer*>(resources.Get(source.indices));
        if ((!prepared && !IsBufferOfKind(vertices, DX12Buffer::Kind::Vertex)) || source.vertexCount == 0) {
            return false;
        }
        // 頂点 1 つの大きさ。位置は float3 (12 バイト) で、位置の開始オフセットとともに 4 バイト境界に揃っていて、1 頂点の中に収まる必要がある。
        const uint32_t stride = prepared ? sizeof(Vertex) : vertices->GetStride();
        if (!ValidPositionLayout(stride, source.positionOffset)) {
            return false;
        }
        // バッファに入っている頂点の数。要求された範囲 (firstVertex から vertexCount 個) がはみ出さないかを、足し算の桁あふれを避けて引き算で比べる。
        const uint64_t availableVertices = (prepared ? prepared->OutputBytes(source.preparedSkinningRow) : vertices->GetDataSize()) / stride;
        if (!FitsRange(source.firstVertex, source.vertexCount, availableVertices)) {
            return false;
        }
        // インデックスありのとき: 三角形 (3 の倍数) で、すべてのインデックスが頂点数未満であることを確かめる。無しのとき: 頂点が 3 の倍数で、先頭からそのまま三角形になる。
        if (!ValidTriangleIndices(source, indices)) {
            return false;
        }
        // 三角形の合計数を数える。DXR には 1 つの BLAS に入れられる三角形数の上限 (2^29) がある。
        primitiveCount += (indices ? source.indexCount : source.vertexCount) / 3;
        /// @see https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html#geometry-limits DXR per-BLAS primitive limit
        if (primitiveCount > (1u << 29)) {
            return false;
        }
        // 変形出力があれば、その GPU アドレスを BLAS の頂点入力に使う。
        // 頂点データの GPU アドレス (GPU から見たメモリ上の位置) を決める。
        const D3D12_GPU_VIRTUAL_ADDRESS vertexAddress = prepared ? prepared->OutputAddress(source.preparedSkinningRow)
            : BufferAddress(vertices, arena, true);
        // アリーナを使う場合は、共有資源全体の先頭ではなく個別のバッファビューを参照する。
        const D3D12_GPU_VIRTUAL_ADDRESS indexAddress = indices ? BufferAddress(indices, arena, false) : 0;
        if (!vertexAddress || (indices && !indexAddress)) {
            return false;
        }
        // 検証済みの開始頂点・インデックスを GPU アドレスへ足して構築記述を作る。
        // DXR のジオメトリ記述を作る。三角形の頂点は float3 の位置 (R32G32B32_FLOAT)、頂点間の距離は stride。
        // OPAQUE (不透明) と指定すると、GPU が交差のたびにアルファ判定を呼ばなくてよくなり速い。
        D3D12_RAYTRACING_GEOMETRY_DESC target{};
        target.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        target.Flags = source.opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
        target.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        target.Triangles.VertexCount = source.vertexCount;
        target.Triangles.VertexBuffer = { vertexAddress + static_cast<uint64_t>(source.firstVertex) * stride + source.positionOffset, stride };
        target.Triangles.IndexFormat = indices ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_UNKNOWN;
        target.Triangles.IndexCount = source.indexCount;
        target.Triangles.IndexBuffer = indices ? indexAddress + static_cast<uint64_t>(source.firstIndex) * sizeof(uint32_t) : 0;
        geometry.push_back(target);
    }
    return true;
}

// TLAS に並べるインスタンス (BLAS への参照 + 配置の変換行列 + ID など) を検証し、DXR 用の D3D12_RAYTRACING_INSTANCE_DESC の配列へ変換する。
// requireBuilt が true のときは、参照先の BLAS が構築済みであることも要求する。
bool DX12AccelerationStructure::ResolveInstances(ResourceManager& resources,
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& instances, bool requireBuilt) const
{
    instances.reserve(m_desc.instances.size());
    for (const auto& source : m_desc.instances) {
        auto* bottomLevel = static_cast<DX12AccelerationStructure*>(resources.Get(source.bottomLevel));
        if (!bottomLevel || bottomLevel->GetKind() != AccelerationStructureKind::BOTTOM_LEVEL
            || (requireBuilt && !bottomLevel->IsBuilt()) || source.instanceId > 0xFFFFFF
            || !ValidRayTransform(source.transform)) {
            return false;
        }
        D3D12_RAYTRACING_INSTANCE_DESC target{};
        // 列ベクトルに適用するアフィン変換は、Math の行列と同じ行優先の float4 3 行で渡せる。
        /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_raytracing_instance_desc Transform layout
        // 変換行列の上 3 行 (3x4) をそのままコピーする。最下行 (0,0,0,1) は DXR では省略される。
        std::memcpy(target.Transform, source.transform.m, sizeof(target.Transform));
        target.InstanceID = source.instanceId;
        // インスタンスマスク: 光線側のマスクとの AND が 0 になるインスタンスは、その光線から見えない。
        target.InstanceMask = source.mask;
        // 両面なら背面カリングを無効にし、時計回り/反時計回りの面の向きの定義を反転させるかを設定する。
        target.Flags = (source.doubleSided ? D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE : 0)
            | (source.frontCounterClockwise ? D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE : 0);
        // このインスタンスが指す BLAS の GPU アドレス。
        target.AccelerationStructure = bottomLevel->GetResource()->GetGPUVirtualAddress();
        instances.push_back(target);
    }
    return true;
}

// 加速構造の GPU メモリを確保する (構築はまだ行わない)。
// DXR の入力を検証し、DXR に必要なサイズを問い合わせて、結果用とスクラッチ用のバッファを作る。TLAS ならシェーダーから見える SRV も用意する。
bool DX12AccelerationStructure::Init(DX12Context& context, DX12StateTracker& tracker,
    const AccelerationStructureDesc& desc, ResourceManager& resources)
{
    // インライン光線追跡 (シェーダーの中から直接光線を飛ばす DXR 1.1 の機能) とバインドレスが使えない GPU では作れない。
    if (!context.GetDevice() || !context.SupportsInlineRaytracing() || !context.SupportsBindless()) {
        return false;
    }
    m_context = &context;
    // BLAS ならジオメトリだけ、TLAS ならインスタンスだけを持つ必要がある。両方・どちらも無し・多すぎる数は拒否する。
    const bool bottomLevel = desc.kind == AccelerationStructureKind::BOTTOM_LEVEL;
    if ((!bottomLevel && desc.kind != AccelerationStructureKind::TOP_LEVEL)
        || (bottomLevel ? (desc.geometries.empty() || !desc.instances.empty())
                        : (desc.instances.empty() || !desc.geometries.empty()))
        || desc.geometries.size() > (1u << 24) || desc.instances.size() > (1u << 24)) {
        return false;
    }
    m_desc = desc;
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometry;
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC> instances;
    if (bottomLevel ? !ResolveGeometry(resources, nullptr, geometry)
                    : !ResolveInstances(resources, instances, false)) {
        return false;
    }
    auto inputs = BuildInputs(desc.kind, static_cast<uint32_t>(bottomLevel ? geometry.size() : instances.size()));
    if (bottomLevel) {
        inputs.pGeometryDescs = geometry.data();
    }
    // DXR の API は ID3D12Device5 以降にあるので、デバイスから取得し直す。
    Microsoft::WRL::ComPtr<ID3D12Device5> device;
    FBZZ_HR_CHECK(context.GetDevice()->QueryInterface(IID_PPV_ARGS(&device)));
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO sizes{};
    // この入力で構築すると、結果と作業用 (スクラッチ) にそれぞれ何バイト必要かを GPU ドライバーへ問い合わせる。
    // @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device5-getraytracingaccelerationstructureprebuildinfo GetRaytracingAccelerationStructurePrebuildInfo
    device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &sizes);
    if (sizes.ResultDataMaxSizeInBytes == 0 || sizes.ScratchDataSizeInBytes == 0
        || sizes.ResultDataMaxSizeInBytes > (std::numeric_limits<size_t>::max)() - sizes.ScratchDataSizeInBytes) {
        return false;
    }
    m_context = &context;
    m_tracker = &tracker;
    m_size = static_cast<size_t>(sizes.ResultDataMaxSizeInBytes + sizes.ScratchDataSizeInBytes);
    // 結果用のバッファは加速構造専用の状態 (RAYTRACING_ACCELERATION_STRUCTURE) で作る。この状態は固定で、他の用途へは切り替えられない。スクラッチは UAV として使うので COMMON から始める。
    if (!CreateRayStorage(*device.Get(), sizes.ResultDataMaxSizeInBytes,
        D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, m_result)
        || !CreateRayStorage(*device.Get(), sizes.ScratchDataSizeInBytes,
            D3D12_RESOURCE_STATE_COMMON, m_scratch)) {
        return false;
    }
    // 状態追跡へ登録し、以後のバリアを正しく出せるようにする。
    tracker.Register(m_result.Get(), D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    tracker.Register(m_scratch.Get(), D3D12_RESOURCE_STATE_COMMON);
    // TLAS だけは、シェーダーが「シーン」として参照するための SRV を、バインドレスの表へ直接書き込む。加速構造の SRV にはリソースを渡さず、アドレスを Location に指定する。
    if (!bottomLevel) {
        m_bindlessIndex = context.GetDescriptors().AllocateBindlessSlot();
        if (m_bindlessIndex == UINT32_MAX) {
            return false;
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.RaytracingAccelerationStructure.Location = m_result->GetGPUVirtualAddress();
        device->CreateShaderResourceView(nullptr, &view, context.GetDescriptors().GetBindlessCpu(m_bindlessIndex));
    }
    return true;
}

// GPU 上で加速構造を構築する命令をコマンドリストへ記録する。BLAS を先、TLAS をその後に呼ぶ。1 回だけ構築する (静的なシーン向け)。
bool DX12AccelerationStructure::Build(ID3D12GraphicsCommandList4& commands,
    DX12UploadArena& arena, ResourceManager& resources)
{
    if (m_built || !m_result || !m_scratch) {
        return false;
    }
    const bool bottomLevel = m_desc.kind == AccelerationStructureKind::BOTTOM_LEVEL;
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometry;
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC> instances;
    if (bottomLevel ? !ResolveGeometry(resources, &arena, geometry)
                    : !ResolveInstances(resources, instances, true)) {
        return false;
    }
    // 構築の記述。入力 (ジオメトリまたはインスタンス) と、出力先・スクラッチの GPU アドレスを指定する。
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
    build.Inputs = BuildInputs(m_desc.kind, static_cast<uint32_t>(bottomLevel ? geometry.size() : instances.size()));
    if (bottomLevel) {
        build.Inputs.pGeometryDescs = geometry.data();
        // GPU が書いたスキニング結果などを頂点に使う場合、構築の前に NON_PIXEL_SHADER_RESOURCE (読み取り) の状態へ切り替えておく必要がある。ここでは予約だけして、後でまとめてバリアを出す。
        for (const auto& source : m_desc.geometries) {
            if (source.preparedSkinning) {
                const auto& prepared = prepared_skinning_detail::TicketFactory::Native(*source.preparedSkinning);
                auto* resource = const_cast<ID3D12Resource*>(static_cast<const ID3D12Resource*>(prepared.OutputResource(source.preparedSkinningRow)));
                if (!resource) {
                    return false;
                }
                m_tracker->QueueTransition(resource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_context->GetFrameSync().RetainPreparedSkinning(source.preparedSkinning);
                continue;
            }
            auto* vertices = static_cast<DX12Buffer*>(resources.Get(source.vertices));
            if (vertices->IsGpuWritable()) {
                m_tracker->QueueTransition(vertices->GetResource(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
        }
    } else {
        // TLAS のインスタンス配列は GPU が読むので、転送用メモリ (Upload Arena) へコピーする。DXR は先頭アドレスを 16 バイト境界に揃えることを要求する。
        const auto upload = arena.Allocate(instances.size() * sizeof(instances[0]),
            D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT);
        if (!upload) {
            return false;
        }
        std::memcpy(upload.cpu, instances.data(), upload.size);
        build.Inputs.InstanceDescs = upload.gpu;
        for (const auto& source : m_desc.instances) {
            // TLAS が指す BLAS を保持して、TLAS が生きている間は解放されないようにする。
            m_bottomLevels.emplace_back(static_cast<DX12AccelerationStructure*>(resources.Get(source.bottomLevel))->GetResource());
        }
    }
    build.DestAccelerationStructureData = m_result->GetGPUVirtualAddress();
    build.ScratchAccelerationStructureData = m_scratch->GetGPUVirtualAddress();
    // スクラッチを UAV の状態にして、予約してあったバリアをまとめて発行する (FlushBarriers)。
    m_tracker->QueueTransition(m_scratch.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    m_tracker->FlushBarriers(&commands);
    if (bottomLevel) {
        for (const auto& source : m_desc.geometries) {
            if (source.preparedSkinning && !source.preparedSkinning->IsWriteCurrent(source.preparedSkinningRow)) {
                return false;
            }
        }
    }
    // 実際に加速構造を構築する命令。ここで GPU に構築を依頼する。
    commands.BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    // 加速構造は構築後も専用の状態のままなので、状態切り替えではなく UAV バリアで「構築の書き込み完了」を待たせる。
    // これで、後続の TLAS (上位の加速構造) の構築や光線追跡が完成した内容を読める。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html#synchronizing-acceleration-structure-memory-writesreads AS synchronization
    // UAV バリア: 構築の書き込みが終わるまで、後続の命令が加速構造を読まないよう待たせる。
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barrier.UAV.pResource = m_result.Get();
    commands.ResourceBarrier(1, &barrier);
    m_built = true;
    return true;
}

// シェーダーがこの加速構造を参照する番号を返す。構築前は無効値 (UINT32_MAX)。
uint32_t DX12AccelerationStructure::GetBindlessIndex() const
{
    return m_built ? m_bindlessIndex : UINT32_MAX;
}

}
