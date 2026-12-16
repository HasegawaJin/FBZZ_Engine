/// @file    RenderFrameStats.hpp
/// @brief   ビューの描画統計。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <cstdint>
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace fbzz::renderer {

/// @brief カメラ視点・影・スキニング・粒子の描画統計。パスは SubmitCounted() 経由で集計する。
/// @note RenderPassOutputs::stats が保持する描画統計。
/// @see Docs/design/graphics-library.md
struct RenderFrameStats {
    /// @note カメラ視点で実際に発行した描画の統計。
    /// @note パスごとに手書きで加算すると新パス追加時に数え漏れるため、ジオメトリ系パスは
    /// @note SubmitCounted() 経由で Submit し集計を 1 か所に集める。
    int totalObjects    = 0; ///< カメラ視点の描画候補として数えた物体数。
    int frustumCulled   = 0; ///< 視錐台判定で除外した物体数。
    int occlusionCulled = 0; ///< 深度遮蔽で除外した物体数。
    int distanceCulled    = 0; ///< 距離上限で除外した物体数。
    int smallObjectCulled = 0; ///< 画面高さが閾値未満で除外した物体数。
    /// @note GPU が可視判定する未読戻し候補数。可視数やカリング数へ推測で加えない。
    int gpuVisibilityUnknownObjects = 0; ///< GPU が可視判定し、CPU へ結果を戻さない候補数。
    /// @note 棄却数の欄 (frustumCulled など) には、この候補を CPU で同じ規則で判定した見積もりが入る。配置物は Stats を要求したフレームだけ見積もり、見積もれない Hi-Z の遮蔽は gpuVisibilityUnknownObjects に残る。
    /// @see Docs/design/view-culling.md
    int gpuVisibilityEstimatedObjects = 0; ///< GPU が可視判定し、統計のために CPU で同じ規則で見積もった候補数。
    int drawCalls       = 0; ///< カメラ視点で発行した描画コマンド数。
    int vertexCount     = 0; ///< カメラ視点の描画で提出した頂点数。インスタンス数を含む。
    int triangleCount   = 0; ///< カメラ視点の描画で提出した三角形数。インスタンス数を含む。
    /// @note インスタンス数を GPU が決める間接描画は、CPU で個数を見積もったときだけ三角形数・頂点数へ足す。見積もらなかった描画はここで数える。
    int gpuDeterminedDrawCalls = 0; ///< カメラ視点の間接描画のうち、個数が GPU で決まり三角形数・頂点数へ足さなかった描画コマンド数。
    /// @note 束ねて発行した Instanced Draw の回数と、それによって減ったドロー数。
    /// @note カメラ視点と影で分けない。«束ねが効いているか» を見る数字で、発行先の区別は
    /// @note drawCalls / shadowDrawCalls 側が既に持っているため。
    /// @see Docs/design/gpu-instancing.md
    int instancedBatches    = 0; ///< 複数個を束ねて発行したインスタンシング描画の件数。
    int instancedDrawsSaved = 0; ///< インスタンシングによって発行を省けた描画コマンド数。
    /// @note 永続配置行のコピー量 [バイト]。配置が変わらなければウォームアップ後は 0。
    uint64_t instanceUploadBytes = 0; ///< 永続配置の更新でコピーしたデータ量 [byte]。
    /// @note SkinningComputePass がこのフレームのポーズについて実際に処理した仕事量。
    /// @note Scene/Game View が結果を共有した場合も、後側のビューへ同じ値を引き継ぐ。
    uint64_t skinningVertexCount = 0; ///< GPU スキニングが実際に処理した頂点数。
    uint32_t skinningDispatchCount = 0; ///< GPU へ記録したスキニングのディスパッチ数。
    uint64_t skinningPaletteUploadBytes = 0; ///< ボーン行列パレットの GPU 転送量 [byte]。
    uint32_t skinningPaletteUploads = 0; ///< ボーン行列パレットを転送した回数。
    /// @note demand の候補・準備・実投入を分け、CPU 側の保留を GPU 省略として誤計上しない。
    uint64_t skinningDemandMode = 0; ///< 計測時に選択されていたスキニング要求の処理モード。
    uint64_t skinningDemandCandidates = 0; ///< スキニング要求の候補数。
    uint64_t skinningDemandRequired = 0; ///< パス構成によってスキニングが必要になった要求数。
    uint64_t skinningDemandPrepared = 0; ///< 実行用の資源を準備できたスキニング要求数。
    uint64_t skinningDemandSubmitted = 0; ///< GPU 記録まで進んだスキニング要求数。
    uint64_t skinningDemandSkipped = 0; ///< 不要と判断して省略したスキニング要求数。
    /// @note シャドウマップ描画は同じジオメトリを光源視点で再描画するため、
    /// @note カメラ統計に混ぜず独立したカウンターへ集計する。
    int shadowDrawCalls     = 0; ///< 光源視点で発行した影の描画コマンド数。
    int shadowTriangleCount = 0; ///< 影パスで提出した三角形数。カメラ統計には含めない。個数を GPU が決める配置物の間接描画は含まない。
    int particleEmitters = 0; ///< 当該ビューで評価した粒子エミッター数。
    int particleVisible = 0; ///< 抽出時に描画を割り当てた全エミッターの粒子スロット数の合計。
    int particleCulled = 0; ///< 当該ビューのカリングで描画しなかったエミッター数。
    int particleBudgetDropped = 0; ///< 粒子の一部または全部が描画上限から外れたエミッター数。

    /// @return GPU 未確定候補を除いた可視数。gpuVisibilityUnknownObjects > 0 なら全体の下限。
    [[nodiscard]] constexpr int64_t KnownVisibleObjects() const noexcept
    {
        const int64_t count = static_cast<int64_t>(totalObjects) - frustumCulled - occlusionCulled
            - distanceCulled - smallObjectCulled - gpuVisibilityUnknownObjects;
        return count > 0 ? count : 0;
    }
};

}
