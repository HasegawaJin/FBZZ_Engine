/// @file    ProbeCaptureInternal.hpp
/// @brief   リフレクションプローブの撮影と補助ビューの撮影が共有する、描画候補・可視項目・命令キャッシュ・1 面ぶんの入力。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "CubemapCapture.hpp"
#include <Core/Util/Fnv1a.hpp>
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/Pipeline/View/AuxiliaryViews.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <Graphics/Frame/Capture/RenderProbeCapture.hpp>
#include <Graphics/Features/Pipeline/Resources/ReflectionProbeResources.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::renderer::probe_capture_detail {

struct CaptureCandidate {
    const RenderObject* object; ///< 借用した描画オブジェクト。シーン入力と同じ期間だけ有効。
    const RenderMeshItem* mesh; ///< このオブジェクトの描画範囲とジオメトリ。
    const RenderMaterial* material; ///< 補助ビューでバインドする Forward 材質。
};

struct VisibleCaptureItem {
    const CaptureCandidate* candidate; ///< 共有候補列の要素への参照。
    float depth; ///< 当該カメラの前方に沿った境界球中心の距離 [m]。
};

struct PreparedCaptureDraw {
    DrawCall draw; ///< 同じ描画入力を使う撮影ビューに共通する資源束縛。
    PerObjectCB constants; ///< カメラの行列を含まないオブジェクト定数。
};

/// @brief 1 回の撮影パス内で、実際に可視になった候補のコマンドを共有する。
/// @note 公開済み描画入力とパスの照明・定数バッファが同じ間だけ保持する。
struct CaptureCommandCache {
    explicit CaptureCommandCache(size_t candidateCount) : rows(candidateCount, SIZE_MAX) {}

    std::vector<size_t> rows; ///< 候補番号からコマンド番号への対応。SIZE_MAX は未準備。
    std::vector<PreparedCaptureDraw> commands; ///< 最初の可視ビューで作ったコマンド。
};

/// @brief 1 面ぶんの周辺メッシュ描画の入力。
struct CaptureFaceScene {
    const RenderReflectionProbeInput& probeObject; ///< 撮影するプローブ。
    const PerFrameCB& frame; ///< この面のカメラ定数。
    CubemapFaceBasis faceBasis; ///< この面の向き (前方・上方向)。
    std::span<const CaptureCandidate> candidates; ///< 描画候補。
    std::vector<VisibleCaptureItem>& items; ///< 可視選別の結果を受ける作業用配列。
    CaptureCommandCache* cache; ///< 準備済み命令のキャッシュ。無ければ毎回準備する。
    const Camera* surfaceCamera = nullptr; ///< 補助ビューのカメラ。無ければキューブの面のカメラ。
    std::span<const uint32_t> excludedIndices = {}; ///< 描かない元物体の添字。
};

std::vector<CaptureCandidate> CollectCaptureCandidates(const RenderViewInputs& context, bool auxiliary);

void RenderSceneFace(const RenderViewInputs& ctx, const CaptureFaceScene& scene);

} // namespace fbzz::renderer::probe_capture_detail
