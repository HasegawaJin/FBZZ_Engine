/// @file    DebugPasses.hpp
/// @brief   デバッグ描画パス (RenderPassWith) の宣言。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>
#include <Engine/Scene/Ragdoll/RagdollRig.hpp>
#include <Engine/Rendering/Passes/RenderPassWith.hpp>
#include <Engine/Rendering/Passes/SceneViewState.hpp>
#include <Graphics/Frame/Passes/Context/RenderDebugDrawState.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <Graphics/Frame/View/Settings/SelectionSettings.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace fbzz::renderer { struct RenderPassOutputs; }
namespace fbzz::scene {

class GameObject;
class RenderPipeline;

/// @brief HDR の深度を利用する診断パスを描画順に登録する。
/// @param[in,out] pipeline ビューのパスを追加する登録先。
/// @param[in] capture 描画パスの実行終了まで生存するスクリプトのギズモ記録。
void RegisterDepthDebugPasses(RenderPipeline& pipeline, const renderer::DebugDrawCapture& capture);

/// @brief トーンマップ後の出力へ重ねる診断パスを描画順に登録する。
/// @param[in,out] pipeline ビューのパスを追加する登録先。
/// @param[in] output ビューの LDR チェーン終端の描画先。
/// @param[in] capture 描画パスの実行終了まで生存するスクリプトのギズモ記録。
void RegisterOverlayDebugPasses(RenderPipeline& pipeline, renderer::GraphTargetId output,
    const renderer::DebugDrawCapture& capture);

/// @brief 線を描くデバッグパスが読む部品。全てのデバッグ線パスの Inputs がこの型を使う (部品の宣言が 1 か所)。
/// @note 表示の入り切りは Scene 側の診断スイッチ (view.debugView) を IsEnabled が読んで決める。
/// @note Plan を書かない理由: DebugOverlayPass は描き先 (m_target) を Setup が読むため、計画を省けない。
struct DebugLineInputs {
    const renderer::ViewCore& core; ///< コマンドの記録・資源・カメラ・描画レイヤー・TAA ジッター・フレーム時刻。
    const SceneViewState& view; ///< Scene と診断表示のスイッチ (debugView)・物理世界・UI 設定。
    const renderer::RenderDebugDrawState& draw; ///< このビューのデバッグ線の記録器。
    const renderer::SelectionSettings& selection; ///< エディターで選択中のオブジェクト。選択だけ濃く描くパスが読む。

    /// @return このビューのデバッグ線の記録器。BeginLines か BeginFrame の後に線を足す。
    [[nodiscard]] renderer::DebugDraw& Draw() const { return *draw.debugDraw; }

    /// @brief カメラの射影で線の記録を始める。呼び出し側が最後に Flush で閉じる。
    /// @note TAA のジッターを加えた射影が要るパスは、Draw().BeginFrame を自分で呼ぶ。
    void BeginLines() const
    {
        Draw().BeginFrame(core.Commands(), core.Resources(), core.GetCamera().GetGpuViewProjection());
    }

    /// @brief 以降の線を、シーンの物に隠れた部分だけ薄くして描く。BeginLines の後に呼ぶ。
    /// @param[in] target 線を重ねる描画先。深度と大きさが違うときに位置を合わせる。
    /// @param[in] hiddenOpacity 隠れた部分の不透明度に掛ける倍率 (0〜1)。
    /// @pre このパスの Setup が HDR を DEPTH_READ で読むと申告していること。
    void DimHiddenLines(renderer::GraphTargetId target, float hiddenOpacity) const;
};

/// @brief 描き先 1 枚へ ReadWrite で線を重ねるデバッグパスの共通部。
/// @tparam Self 派生するパス自身 (CRTP)。
/// @note 表示の入り切りは IsEnabled に置く。Run の早期 return ではグラフに依存が残る。
/// @note 描き先 (m_target) は登録時に決まる。Setup が読むので、このパスは Plan を持たず計画を省かない。
/// @see RegisterOverlayDebugPasses
template<class Self>
class DebugOverlayPass : public RenderPassWith<Self> {
public:
    /// @brief 描画グラフ上の出力を指定する。
    /// @param[in] target 深度なしの線はトーンマップ後の終端 (UpscaleSrc または Output)、シーン深度で遮蔽する線は HDR。
    explicit DebugOverlayPass(renderer::GraphTargetId target) : m_target(target) {}

    /// @brief 描き先へ ReadWrite し、描き先の束縛をフレームワークへ任せる。
    /// @param[in,out] builder 読み書きの申告先。
    void Setup(renderer::PassBuilder& builder) const
    {
        builder.ReadWrite(m_target).SetAutoTarget(m_target);
    }

protected:
    renderer::GraphTargetId m_target; ///< 線を重ねる描画グラフの描画先。
};

/// @brief DebugOverlayPass 派生が共通で持つ宣言 (継承コンストラクター・Inputs・Name・IsEnabled・Run)。
/// @note 実装は各 .cpp に置く。ファイル末尾で #undef する。
/// @note FBZZ_ENGINE_API は、Engine の外 (テスト) がパスを作っても、RenderPassWith が呼ぶ Run・IsEnabled が DLL から見えるようにするため。
#define FBZZ_DEBUG_OVERLAY_PASS_MEMBERS \
    using DebugOverlayPass::DebugOverlayPass; \
    using Inputs = DebugLineInputs; \
    FBZZ_ENGINE_API std::string_view Name() const override; \
    FBZZ_ENGINE_API bool IsEnabled(const Inputs& in) const; \
    FBZZ_ENGINE_API void Run(renderer::PassResources& resources, const Inputs& in, renderer::RenderPassOutputs& out);

/// @brief 色のアルファだけを alpha 倍する。選択外の線を薄くするのに使う。
inline math::Vector4 DebugColorWithAlpha(const math::Vector4& color, float alpha)
{
    return { color.x, color.y, color.z, color.w * alpha };
}

/// @brief 選択判定。選択の子孫も選択扱い (エディターが selection.selectedObjects へ子孫を展開する)。
/// @param[in] go 調べる GameObject。
/// @param[in] selection エディターの選択 (RenderSettings::selection)。
[[nodiscard]] FBZZ_ENGINE_API bool IsSelectedForDebug(const GameObject& go, const renderer::SelectionSettings& selection);

/// @brief axis に直交する単位ベクトルを 1 本返す。
/// @param[in] axis 正規化済みであること。
[[nodiscard]] FBZZ_ENGINE_API math::Vector3 DebugPerpendicular(const math::Vector3& axis);

/// @brief axis に直交する円。dashed なら破線。
/// @param[in] axis 正規化済みであること。
FBZZ_ENGINE_API void DrawDebugCircle(renderer::DebugDraw& draw, const math::Vector3& center, const math::Vector3& axis,
                     float radius, const math::Vector4& color, bool dashed = false);

/// @brief 直交 3 円の球。DebugDraw::Sphere と違い破線を選べる。
FBZZ_ENGINE_API void DrawDebugSphere(renderer::DebugDraw& draw, const math::Vector3& center, float radius,
                     const math::Vector4& color, bool dashed = false);

/// @brief axis 周りの回転の向きを 3/4 周の弧と矢じりで示す。
/// @param[in] sign 正なら v = Cross(axis, u) の側へ回る (SampleFlow の Vortex と同じ向き)。0 なら描かない。
FBZZ_ENGINE_API void DrawDebugSwirl(renderer::DebugDraw& draw, const math::Vector3& center, const math::Vector3& axis,
                    float radius, float sign, const math::Vector4& color);

/// @brief スクリプトの OnDrawGizmos / OnDrawGizmosSelected を記録する。
/// @note グラフ実行前に 1 ビュー 1 回だけ呼ぶ。深度ありと深度なしを別パスで描き分けるため。
FBZZ_ENGINE_API void CaptureScriptGizmos(const RenderViewInputs& ctx, renderer::DebugDrawCapture& out);

/// @brief CaptureScriptGizmos の結果のうち 1 層を描き先へ流す。
class ScriptGizmoPass final : public DebugOverlayPass<ScriptGizmoPass> {
public:
    using Inputs = DebugLineInputs;

    ScriptGizmoPass(renderer::GraphTargetId target, std::string_view name,
                    renderer::DebugDrawLayer layer, const renderer::DebugDrawCapture& capture)
        : DebugOverlayPass(target), m_name(name), m_layer(layer), m_capture(capture) {}
    std::string_view Name() const override { return m_name; }
    FBZZ_ENGINE_API bool IsEnabled(const Inputs& in) const;
    FBZZ_ENGINE_API void Run(renderer::PassResources& resources, const Inputs& in, renderer::RenderPassOutputs& out);

private:
    std::string                        m_name;
    renderer::DebugDrawLayer           m_layer;
    const renderer::DebugDrawCapture&  m_capture;
};

/// @brief 当たり判定の形。車輪と地形も、どの区分を出すかの設定に従ってこのパスが描く。
/// @note シーンの物に隠れた線を薄くするため、描き先に加えてシーンの深度を読む。
class DebugCollidersPass final : public DebugOverlayPass<DebugCollidersPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS

    /// @brief 描き先へ書き、シーンの深度を読むと申告する。
    /// @param[in,out] builder 読み書きの申告先。
    FBZZ_ENGINE_API void Setup(renderer::PassBuilder& builder) const;
};

class AnimatorDebugPass final : public DebugOverlayPass<AnimatorDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

/// @brief グリッドは深度テストありの線なので、シーン深度を持つ HDR へ固定で描く。
class GridDebugPass final : public RenderPassWith<GridDebugPass> {
public:
    using Inputs = DebugLineInputs;

    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API void Setup(renderer::PassBuilder& builder) const;
    FBZZ_ENGINE_API bool IsEnabled(const Inputs& in) const;
    FBZZ_ENGINE_API void Run(renderer::PassResources& resources, const Inputs& in, renderer::RenderPassOutputs& out);
};

class LightRangeDebugPass final : public DebugOverlayPass<LightRangeDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

/// @brief エミッターの発生形状と初速。
/// @note 流れの場は FlowFieldDebugPass へ分けた。同じスイッチだと粒子の形を見たいだけで場の球が画面を埋める。
class VFXGizmoDebugPass final : public DebugOverlayPass<VFXGizmoDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

/// @brief FlowField の効く範囲 (球 / Baked の箱)・減衰の目安・流れの向き。
/// @note 選択中は濃く、それ以外は薄く描く。channels を絞った場は破線。
class FlowFieldDebugPass final : public DebugOverlayPass<FlowFieldDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

/// @brief 格子点で SampleFlow を評価した実効流速の矢印。
/// @note 範囲は選択中の FlowField を囲む箱、無ければカメラ前方。channels は全ビットで引く。
class FlowSampleDebugPass final : public DebugOverlayPass<FlowSampleDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS

private:
    std::vector<math::Vector3> m_positions;
    std::vector<math::Vector3> m_velocities;
};

/// @brief 全 WaterComponent の水流・渦・浮力の届く深さ。
/// @note 範囲は浮力 (MakeWaterFluidDesc) と同じ «回転を無視した軸平行の矩形» で描く。
class WaterFlowDebugPass final : public DebugOverlayPass<WaterFlowDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

/// @brief VolumeComponent (重力・渦・爆風・時間・磁場) のトリガー形状と効果の向き・残り時間。
/// @note トリガーが無い・判定できない形状の Volume は赤で知らせる (物理側では黙って効かない)。
class PhysicsVolumeDebugPass final : public DebugOverlayPass<PhysicsVolumeDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

/// @brief NavMesh の面は深度テストありの塗りなので、シーン深度を持つ HDR へ固定で描く。
class NavMeshDebugPass final : public RenderPassWith<NavMeshDebugPass> {
public:
    using Inputs = DebugLineInputs;

    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API void Setup(renderer::PassBuilder& builder) const;
    FBZZ_ENGINE_API bool IsEnabled(const Inputs& in) const;
    FBZZ_ENGINE_API void Run(renderer::PassResources& resources, const Inputs& in, renderer::RenderPassOutputs& out);
};

class DecalDebugPass final : public DebugOverlayPass<DecalDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

class ConstraintDebugPass final : public DebugOverlayPass<ConstraintDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

/// @brief ラグドールの剛体・可動域・接触点。飽和した関節を色で分ける。
class RagdollDebugPass final : public DebugOverlayPass<RagdollDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS

private:
    std::vector<RagdollDebugLine> m_lines;
};

/// @brief 選択中 RigidBody の速度矢印と重心。
class RigidBodyDebugPass final : public DebugOverlayPass<RigidBodyDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

/// @brief 物理が最後に解決した接触点。押し返す向きと、食い込みの深さも描く。
/// @note 物理の World が要るので、Scene View だけに出る。
class ContactDebugPass final : public DebugOverlayPass<ContactDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

/// @brief IKSolver のチェーン・ターゲット・ポール。
class IKDebugPass final : public DebugOverlayPass<IKDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

/// @brief SpringBone のチェーン (シミュレーション済みの尾端) とコライダー。
class SpringBoneDebugPass final : public DebugOverlayPass<SpringBoneDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

/// @brief SocketAttachment / TransformConstraint から追従先への線。
class AttachmentDebugPass final : public DebugOverlayPass<AttachmentDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

/// @brief 選択中の線状エフェクト (VFXLine / VFXBeam / Trail / MeshTrail / LineRenderer) の経路。
class VFXPathDebugPass final : public DebugOverlayPass<VFXPathDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS

private:
    std::vector<math::Vector3> m_points;
};

/// @brief Terrain の範囲箱と LODGroup の判定球。
class BoundsDebugPass final : public DebugOverlayPass<BoundsDebugPass> {
public:
    FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
};

} // namespace fbzz::scene

#undef FBZZ_DEBUG_OVERLAY_PASS_MEMBERS
