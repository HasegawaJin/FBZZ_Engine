/// @file    InstanceResidentSet.hpp
/// @brief   配置物の常駐データ (InstanceSource) と、ResourceManager ごとに 1 つ持つ GPU 資源 (InstanceResources)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/RHI/Geometry/RenderInstanceInput.hpp>
#include <Graphics/RHI/Geometry/RenderGeometryInput.hpp>
#include <Graphics/RHI/Materials/RenderMaterial.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace fbzz::renderer {
class ResourceManager;
struct RenderPassOutputs;
} // namespace fbzz::renderer

namespace fbzz::renderer::instancing {
/// @brief 配置物を描くパスの種類。シェーダーと描画状態の選択、対象の絞り込みに使う。
enum class InstancePass { GBUFFER, FORWARD, SHADOW, SELECTION, VELOCITY, CAPTURE };

/// @brief InstanceResources::shaders と読み込みパス配列に共通する添字。
enum InstanceShaderSlot : size_t {
    RESIDENT_GBUFFER_SHADER,
    RESIDENT_FORWARD_SHADER,
    RESIDENT_SHADOW_SHADER,
    RESIDENT_ALPHA_SHADOW_SHADER,
    RESIDENT_SELECTION_SHADER,
    RESIDENT_VELOCITY_SHADER,
    INSTANCE_CULL_SHADER,
    DRAW_ALPHA_SHADOW_SHADER,
    DRAW_ALPHA_SELECTION_SHADER,
    DRAW_VELOCITY_SHADER,
    INSTANCE_SHADER_COUNT,
};

/// @brief 常駐バッファの 1 要素。GPU の InstanceLodCull.cs.hlsl と各常駐シェーダーが同じ配置で読む。
struct ResidentInstanceRecord {
    math::Matrix4 world; ///< このフレームのインスタンスからワールド空間への変換。
    math::Matrix4 normal; ///< 法線をワールド空間へ移すための逆転置行列。
    math::Matrix4 previousWorld; ///< 速度パスが使う前フレームのワールド変換。
    math::Vector4 bounds; ///< 全 LOD を覆うワールド空間の境界球。xyz は中心、w は半径 [m]。
};
static_assert(sizeof(ResidentInstanceRecord) == 208);

constexpr uint32_t TERRAIN_HIZ_SLOT=srv::TERRAIN_HIZ;
constexpr uint32_t VEGETATION_SLOTS=srv::VEGETATION_SLOTS;
constexpr uint32_t MIN_GPU_PLACEMENTS=64;
constexpr uint32_t INSTANCE_GROUP_SIZE=64;
constexpr uint32_t MAX_DISPATCH_X=65535;
struct InstanceBoundsNode {
    math::Vector3 low{}, high{};  ///< ノードの AABB の最小点と最大点。
    uint32_t first = 0, count = 0, left = 0, right = 0;  ///< 配下の先頭番号・個数・左右の子ノード番号。
};
struct VegetationCell {
    math::Vector3 low, high;  ///< セルの AABB の最小点と最大点。
    uint32_t first, count;  ///< セルに含まれる先頭番号と個数。
};
struct VegetationCandidates {
    uint32_t active = 0; ///< GPU で個別に可視性を調べる配置数。
    uint32_t frustum = 0; ///< 視錐台の外にある区画の配置数。
    uint32_t distance = 0; ///< 描画距離を超えた区画の配置数。
    uint32_t occluded = 0; ///< 現在のビューで区画全体が遮蔽された配置数。
    bool partitioned = false; ///< 候補数が区画単位で確定しているか。
};
/// @brief 1 つの配置元 (identity) の常駐データ。CPU 側の行・境界・空間分割と、GPU の常駐バッファのハンドルを持つ。
struct InstanceSource {
    ResourceHandle<StructuredBufferTag> gpu;  ///< GPU 側に常駐させる配置データ。
    ResourceHandle<StructuredBufferTag> vegetationGpu;  ///< 植生用の GPU 側の配置データ。
    uint64_t gpuBytes=0;  ///< GPU 資源のバイト数。
    std::vector<ResidentInstanceRecord> rows;  ///< CPU 側の配置行。
    std::vector<math::Vector4> spheres;  ///< rows の bounds だけを同じスロット順に詰めた写し。可視判定が、1 配置ごとに 208 バイトの行を読まないために持つ。
    std::shared_ptr<const InstanceSetData> data;  ///< 配置データ (共有する不変値)。
    math::Matrix4 world=math::Matrix4::Identity();  ///< 配置元のワールド行列。
    math::Vector3 center{};  ///< ローカル境界球の中心。
    float radius=0;  ///< ローカル境界球の半径。
    uint64_t preparedFrame=UINT64_MAX, lastSeen=0;  ///< 準備したフレームと最後に使ったフレーム。
    std::vector<uint32_t> motionSlots;  ///< 動いた配置のスロット番号。
    bool moved=false;  ///< 今フレームで動いたか。
    uint32_t activeCount=0;  ///< 有効な配置の数。
    math::Vector3 boundsMin{}, boundsMax{};  ///< 配置全体の AABB の最小点と最大点。
    float maxActiveRadius=0;  ///< 有効な配置の最大半径。
    bool hasBounds=false, finiteBounds=true;  ///< 境界を持つか・境界が有限か。
    std::vector<uint32_t> spatialSlots;  ///< 空間分割に使うスロット番号。
    std::vector<InstanceBoundsNode> spatialNodes;  ///< 空間分割の境界階層ノード。
    std::vector<uint32_t> vegetationSlots;  ///< 植生セルへ並べ替えたスロット番号。
    std::vector<VegetationCell> vegetationCells;  ///< 植生のセル。
    bool vegetationPrepared=false;  ///< 植生セルを準備済みか。

    /// @brief キャッシュしている配置・変換・境界が、描画入力と一致するか調べる。
    /// @param[in] input このフレームの描画入力。
    /// @return 配置データの版・ワールド変換・ローカル境界球がすべて一致すれば true。
    [[nodiscard]] bool Matches(const RenderInstanceInput& input) const;

    /// @brief 植生用に、配置を 128 m のセルへ並べ替えてセルごとの境界を作る。作成済みなら何もしない。
    /// @note 境界が有限でない配置元では、準備済みの印だけを立てて区画を作らない。
    void PrepareVegetationCells();

    /// @brief CPU 遮蔽用に、常駐球を包む境界階層 (BVH) を作る。作成済みなら何もしない。
    /// @note 個体・owner・モデル境界の変更時に破棄する。ビューごとの可視結果は保存しない。
    void PrepareSpatialBounds();
};

/// @brief 配置物の描画が ResourceManager ごとに 1 つ持つ GPU 資源と常駐データ。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note generation は Reset のたびに進む。1 フレームの途中で資源が作り直されたかを、提出待ちの状態が見分けるために使う。
struct InstanceResources final : IGpuResourceOwner {
    uint64_t generation=0; ///< 解放のたびに進む世代。Reset をまたいだ提出待ちの状態を無効にする。
    using SourceMap=std::map<std::array<uint64_t,2>,InstanceSource>;
    SourceMap sources;  ///< 配置元ごとの常駐データ。
    uint64_t residentGpuBytes=0, lastSweepFrame=UINT64_MAX, evictionFrame=UINT64_MAX;  ///< 常駐している GPU バイト数・最後に掃除したフレーム・退避したフレーム。
    std::vector<SourceMap::iterator> evictionOrder;  ///< 退避の優先順。
    std::array<ResourceHandle<ShaderTag>, INSTANCE_SHADER_COUNT> shaders{}; ///< InstanceShaderSlot で参照する描画・計算シェーダー。
    ResourceHandle<ShaderTag> cascadeCullShader;  ///< カスケード用カリングのシェーダー。
    DynamicStructuredBufferPool views{1}, partLods{1}, cpuIds{64};  ///< ビュー・パーツ LOD・CPU ID の動的バッファプール。
    DynamicStructuredBufferPool occlusion{OcclusionCuller::kGpuRows};  ///< オクルージョン判定用の動的バッファプール。
    DynamicRWStructuredBufferPool ids{64}, arguments{1};  ///< 可視配置 ID と間接引数の書き込み可能プール。
    ResourceHandle<ConstantBufferTag> material;  ///< 材質の定数バッファ。
    ResourceHandle<ConstantBufferTag> windFrame;  ///< 風の定数バッファ。
    uint64_t windStamp = UINT64_MAX;  ///< 風を更新したフレームの印。
    float windTime = 0.0f, previousWindTime = 0.0f;  ///< 風の時間と前フレームの風の時間。
    std::set<std::array<uint32_t,2>> warnedCustom;  ///< 警告済みのカスタムシェーダーの組。
    std::map<std::array<uint32_t,2>,ResourceHandle<ShaderTag>> customForwardShaders;  ///< カスタム Forward シェーダーのキャッシュ。
    std::map<std::array<uint32_t,2>,std::string> missingCustomShaders; ///< customForwardShaders のうち読み込めなかったものの、常駐描画用のパス。
    uint32_t shaderRetryWait = 0; ///< 読み込めなかったシェーダーを次に試すまでのフレーム数。失敗が続くあいだ倍に延ばす。0 なら全部読み込めている。
    uint64_t shaderRetryFrame = 0; ///< 次に試す資源フレーム。
    uint64_t shaderVersion = 0; ///< 最後に試したときの ShaderLibrary::Version。変わったら、待たずに試す。

    /// @brief 同じフレームで同じ identity に別データが来たとき、確定前の提出待ちを先に描き切るための関数。
    using SubmitPendingFunction = std::function<bool(const InstanceSource&)>;

    /// @brief ResourceManager の持ち主を引き、フレームが変わっていれば長く使われない配置元を解放する。
    /// @param[in,out] manager 持ち主の登録先。
    /// @return ResourceManager ごとの InstanceResources。
    [[nodiscard]] static InstanceResources& Acquire(ResourceManager& manager);

    void CreateResources(ResourceManager& resources) override;
    void ReleaseResources(ResourceManager& resources) override;

    /// @brief まだ読み込めていないシェーダーを読み込む。残ったら、次に試す時刻を決める。
    /// @note 常駐シェーダーが無い配置物は 1 個ずつの描画になり、描画数が配置の数だけ増える。1 度の失敗で、終わるまでそのままにしない。
    /// @param[in,out] resources シェーダーの読み込み先。
    void LoadMissingShaders(ResourceManager& resources);

    /// @brief 読み込めなかったシェーダーを、ホットリロードが成功した直後か、待つ時間が過ぎたときに試し直す。
    /// @param[in,out] resources シェーダーの読み込み先。
    void RetryMissingShaders(ResourceManager& resources);

    /// @brief 読み込めなかったシェーダーを次に試す時刻を決める。失敗が続くほど間隔を延ばす。
    /// @param[in] resources 資源フレームの番号と、シェーダーの版を読む。
    void ScheduleShaderRetry(const ResourceManager& resources);

    /// @brief 配置元の常駐 GPU バッファを解放し、常駐バイト数から差し引く。
    /// @param[in,out] resources バッファの解放先。
    /// @param[in,out] source 解放する配置元。gpu と gpuBytes を空にする。
    void ReleaseResidentGpu(ResourceManager& resources, InstanceSource& source);

    /// @brief 常駐 GPU バイト数の上限に収まるよう、使われていない配置元の GPU バッファを追い出す。
    /// @param[in,out] resources バッファの解放先。
    /// @param[in] requiredBytes これから確保したいバイト数。
    /// @param[in] frame 現在の資源フレーム。このフレームで準備済みの配置元は追い出さない。
    /// @return requiredBytes を確保できる余地ができれば true。
    [[nodiscard]] bool MakeResidentGpuRoom(ResourceManager& resources, uint64_t requiredBytes, uint64_t frame);

    /// @brief このフレームの風の時刻を更新し、風の定数バッファへ書き込む。
    /// @param[in,out] resources 風の定数の書き込み先と、フレーム番号を持つ管理器。
    /// @param[in] time 描画のアニメーションへ渡すシミュレーション経過時間 [s]。
    void UpdateWindFrame(ResourceManager& resources, float time);

    /// @brief Forward 経路で配置物を常駐描画するシェーダーを返す。標準材質は共通の常駐シェーダー、独自シェーダーは ".Resident" 版を読む。
    /// @param[in,out] resources シェーダーの読み込み先。
    /// @param[in] material 描く材質。
    /// @return 常駐描画に使うシェーダー。使えなければ無効なハンドル。
    [[nodiscard]] ResourceHandle<ShaderTag> ForwardShader(ResourceManager& resources, const RenderMaterial& sourceMaterial);

    /// @brief 描画入力に合わせて配置元の常駐データを更新し、変更のあった行だけ GPU へ送る。
    /// @param[in,out] resources 常駐バッファーの確保・更新先。
    /// @param[in,out] out 統計の加算先。
    /// @param[in] input このフレームの描画入力。
    /// @param[in] submitPending 同じフレームで同じ identity の別データが来たとき、先に描き切るための関数。false を返すと中断する。
    /// @return 準備済みの配置元。同一フレームの差し替えを描き切れなければ nullptr。
    [[nodiscard]] InstanceSource* PrepareSource(ResourceManager& resources, RenderPassOutputs& out, const RenderInstanceInput& input,
        const SubmitPendingFunction& submitPending);
};
} // namespace fbzz::renderer::instancing
