/// @file    GpuHiZ.hpp
/// @brief   現在の描画深度から作る GPU 遮蔽階層。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

namespace fbzz::math {
struct Frustum;
}

namespace fbzz::renderer {

class IRenderContext;
class IRendererInfo;
class ResourceManager;
struct DrawCall;
struct RenderPassOutputs;
struct ViewVisibility;

inline constexpr GraphTargetId OCCLUDER_DEPTH{"OccluderDepth"}; ///< 遮蔽物だけを描いた深度。Hi-Z の元になる。
inline constexpr GraphStructuredBufferId OCCLUSION_HIZ{"OcclusionHiZ"}; ///< 深度から作った遮蔽階層 (Hi-Z)。段を row-major で連結した float の並び。
inline constexpr GraphStructuredBufferId OCCLUSION_DRAW_ARGUMENTS{"OcclusionDrawArguments"}; ///< 遮蔽判定を通ったメッシュの間接描画引数。
inline constexpr std::string_view DEPTH_PREPASS = "DepthPrePass";
inline constexpr std::string_view BUILD_OCCLUSION_HIZ = "BuildOcclusionHiZ";
inline constexpr std::string_view CULL_OCCLUDED_MESHES = "CullOccludedMeshes";
inline constexpr uint32_t OCCLUSION_DRAW_ARGUMENT_STRIDE = 20;
/// @note MeshOcclusionView::flags のビット。MeshOcclusionCull.cs.hlsl と同じ値。
inline constexpr uint32_t MESH_CULL_FRUSTUM = 1u; ///< 視錐台の 6 平面で判定する。
inline constexpr uint32_t MESH_CULL_OCCLUSION = 2u; ///< Hi-Z で遮蔽を判定する。

/// @brief GPU のメッシュ判定シェーダーへ渡す、候補メッシュ 1 件ぶんの入力。HLSL 側の Candidate と同じ並びで、32 バイト固定。
struct MeshOcclusionCandidate {
    math::Vector4 bounds;  ///< 視錐台の判定に使うワールド空間の境界球 (xyz=中心、w=半径)。
    uint32_t indexCount;  ///< メッシュのインデックス数。
    math::Vector3 extents;  ///< 遮蔽の判定に使うワールド AABB の半分の大きさ [m]。中心は bounds と共通。0 なら遮蔽では省かない。
};
static_assert(sizeof(MeshOcclusionCandidate) == 32);

/// @brief GPU のメッシュ判定シェーダーへ渡す、ビュー全体の定数。HLSL 側の OcclusionView と同じ並びで、176 バイト固定。
struct MeshOcclusionView {
    math::Matrix4 viewProjection;  ///< 遮蔽の判定に使うビュー射影行列。
    math::Vector4 planes[6]{};  ///< 視錐台の 6 平面 (xyz = 内向きの単位法線、w = 距離)。MESH_CULL_FRUSTUM のときだけ読む。
    uint32_t width = 0;  ///< Hi-Z の元になった深度の幅 [px]。
    uint32_t height = 0;  ///< Hi-Z の元になった深度の高さ [px]。
    uint32_t candidateCount = 0;  ///< 候補数。
    uint32_t flags = 0;  ///< MESH_CULL_FRUSTUM と MESH_CULL_OCCLUSION の組み合わせ。
};
static_assert(sizeof(MeshOcclusionView) == 176);

/// @note float の各段を row-major で連結する。先頭段は 4×4 ピクセルを覆い、各軸の段寸法は切り上げる。
/// @note 寸法はビュー内のピクセル数。描画を続ける同じビューと深度書き込みだけに対応する。
struct GpuHiZ {
    ResourceHandle<StructuredBufferTag> depths; ///< 遮蔽判定で読む縮約済み深度バッファのハンドル。
    uint32_t width = 0; ///< 縮約済み深度の横方向の要素数。
    uint32_t height = 0; ///< 縮約済み深度の縦方向の要素数。
    bool reversedZ = false; ///< 手前ほど深度が大きくなる投影を使用したか。
};

/// @brief Hi-Z を作る描画先上の矩形 [px]。すべて 0 なら描画先全体を示す。
struct HiZViewport {
    uint32_t x = 0; ///< 矩形の左端。
    uint32_t y = 0; ///< 矩形の上端。
    uint32_t width = 0; ///< 矩形の幅。
    uint32_t height = 0; ///< 矩形の高さ。
};

/// @param[in] source 現在の描画先。深度を書いた後、後続の描画が始まる前に呼ぶ。
/// @param[in] viewport 対象の矩形。すべて 0 なら描画先全体。
/// @return 構築できなければ depths は無効。構築後は source と指定ビューポートを復元する。
/// @pre DIRECT queue の独立 dispatch。相互依存のない compute batch 内で呼ばないこと。
[[nodiscard]] FBZZ_GRAPHICS_API GpuHiZ BuildGpuHiZ(IRenderContext& commands, const IRendererInfo& info,
    ResourceManager& resources,
    ResourceHandle<RenderTargetTag> source, const HiZViewport& viewport = {});

/// @brief このビューで GPU による遮蔽判定を使えるか。ビューを組む側 (RenderPipeline・ViewPipeline) が呼ぶ。
/// @param[in] visibility このビューの可視性の部品の束 (遮蔽の設定・描画方式・表示モード・解像度・シーン入力・デバイスの能力を読む)。
/// @return 遮蔽カリングが有効で、間接描画で GPU 駆動かメッシュシェーダーの描画方式のときだけ true。
[[nodiscard]] bool SupportsViewGpuOcclusion(const ViewVisibility& visibility);

/// @brief 大きな不透明物を、遮蔽判定に使う深度として先に描く。
/// @param[in] visibility このビューの可視性の部品の束。
/// @param[in,out] out 統計と提出数の書き込み先。
/// @return 1 つでも描けたら true。
[[nodiscard]] bool DrawOpaqueOccluderDepth(const ViewVisibility& visibility, RenderPassOutputs& out);

/// @brief GPU で、各メッシュが Hi-Z に隠れているか (gpuFrustumCulling なら視錐台の外か) を一括で判定する。
/// @param[in] visibility このビューの可視性の部品の束。
/// @param[in] hierarchy 判定に読む Hi-Z。無効なら何もしない。
FBZZ_GRAPHICS_API void CullOccludedMeshes(const ViewVisibility& visibility, const GpuHiZ& hierarchy);

/// @brief GPU の遮蔽判定が読む Hi-Z を、ブラックボードから読む。
/// @param[in] visibility このビューの可視性の部品の束。
/// @return 遮蔽の深度が準備できていないとき、または古いときは空の値。
[[nodiscard]] GpuHiZ ReadViewGpuHiZ(const ViewVisibility& visibility);

/// @brief 遮蔽判定の結果 (描画引数) を、描画コールの間接引数として結び付ける。
/// @param[in] visibility このビューの可視性の部品の束。
/// @param[in,out] out 統計の書き込み先。
/// @param[in] scene 描画データ。ビューが今持つ描画データと同じ物でなければ結び付けない。
/// @param[in] itemIndex scene 内のメッシュ項目の番号。
/// @param[in] arguments GPU の判定結果の描画引数バッファ。
/// @param[in,out] draw 結び付ける描画コール。
/// @return 結び付けたら true。
[[nodiscard]] bool BindMeshOcclusionArguments(const ViewVisibility& visibility, RenderPassOutputs& out, const RenderInputs& scene,
    std::size_t itemIndex, ResourceHandle<StructuredBufferTag> arguments, DrawCall& draw);

/// @brief 視錐台の 6 平面を、MeshOcclusionView::planes の形 (xyz = 内向きの単位法線、w = 距離) で書き込む。
/// @param[in] frustum CPU の視錐台判定と同じ視錐台。並びは Frustum::GetPlane と同じ。
/// @param[out] view 平面を書き込む先。ほかの項目は変えない。
FBZZ_GRAPHICS_API void WriteFrustumPlanes(const math::Frustum& frustum, MeshOcclusionView& view);

/// @brief 候補を GPU へ送り、メッシュ判定のコンピュート (MeshOcclusionCull.cs.hlsl) を 1 回呼ぶ。
/// @param[in] view ビューの定数。candidateCount は candidates の数で上書きする。
/// @param[in] candidates 判定する候補。空なら何もしない。
/// @param[in] hierarchy MESH_CULL_OCCLUSION のとき読む Hi-Z。視錐台だけのときも、シェーダーの束縛のため有効なバッファを渡す。
/// @param[in] isCurrent バッファを借りた後と dispatch の後に呼び、false ならそこで打ち切る。空なら確かめない。
/// @return 描画引数 (候補 1 件につき OCCLUSION_DRAW_ARGUMENT_STRIDE バイトの D3D12_DRAW_INDEXED_ARGUMENTS) のバッファ。呼べなければ無効なハンドル。
[[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<StructuredBufferTag> DispatchMeshCull(IRenderContext& commands,
    ResourceManager& resources, MeshOcclusionView view, std::span<const MeshOcclusionCandidate> candidates,
    ResourceHandle<StructuredBufferTag> hierarchy, const std::function<bool()>& isCurrent = {});

} // namespace fbzz::renderer
