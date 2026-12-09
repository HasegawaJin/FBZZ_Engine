/// @file    DebugPasses.hpp
/// @brief   デバッグ描画 IRenderPass の宣言。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>
#include <Engine/Scene/Ragdoll/RagdollRig.hpp>
#include <Engine/Rendering/Passes/IRenderPass.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace fbzz::renderer { struct RenderPassOutputs; }
namespace fbzz::scene {

struct RenderViewInputs;
class GameObject;
class RenderPipeline;

/// @brief HDR の深度を利用する診断パスを描画順に登録する。
/// @param[in,out] pipeline ビューのパスを追加する登録先。
/// @param[in] capture 描画パスの実行終了まで生存するスクリプトのギズモ記録。
void RegisterDepthDebugPasses(RenderPipeline& pipeline, const renderer::DebugDrawCapture& capture);

/// @brief トーンマップ後の出力へ重ねる診断パスを描画順に登録する。
/// @param[in,out] pipeline ビューのパスを追加する登録先。
/// @param[in] output ビューの LDR チェーン終端の論理名。
/// @param[in] capture 描画パスの実行終了まで生存するスクリプトのギズモ記録。
void RegisterOverlayDebugPasses(RenderPipeline& pipeline, std::string_view output,
    const renderer::DebugDrawCapture& capture);

/// @brief 描き先 1 枚へ ReadWrite で線を重ねるデバッグパスの共通部。
/// @note 表示の入り切りは IsEnabled に置く。Execute の早期 return ではグラフに依存が残る。
/// @see RegisterOverlayDebugPasses
class DebugOverlayPass : public IRenderPass {
public:
    /// @brief 描画グラフ上の出力を指定する。
    /// @param[in] target 深度なしの線はトーンマップ後の終端 (UpscaleSrc または Output)、シーン深度で遮蔽する線は HDR。
    explicit DebugOverlayPass(std::string_view target) : m_target(target) {}
    FBZZ_ENGINE_API void Setup(renderer::PassBuilder& builder, const RenderViewInputs& ctx) const override;

protected:
    std::string m_target; ///< 線を重ねる描画グラフのリソース名。
};

/// @brief 選択判定。選択の子孫も選択扱い (エディターが selectedObjects へ子孫を展開する)。
[[nodiscard]] FBZZ_ENGINE_API bool IsSelectedForDebug(const GameObject& go, const RenderViewInputs& ctx);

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
FBZZ_ENGINE_API void CaptureScriptGizmos(RenderViewInputs& ctx, renderer::DebugDrawCapture& out);

/// @brief CaptureScriptGizmos の結果のうち 1 層を描き先へ流す。
class ScriptGizmoPass final : public DebugOverlayPass {
public:
    ScriptGizmoPass(std::string_view target, std::string_view name,
                    renderer::DebugDrawLayer layer, const renderer::DebugDrawCapture& capture)
        : DebugOverlayPass(target), m_name(name), m_layer(layer), m_capture(capture) {}
    std::string_view Name() const override { return m_name; }
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;

private:
    std::string                        m_name;
    renderer::DebugDrawLayer           m_layer;
    const renderer::DebugDrawCapture&  m_capture;
};

class DebugCollidersPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

class AnimatorDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

/// @brief グリッドは深度テストありの線なので、シーン深度を持つ HDR へ固定で描く。
class GridDebugPass final : public IRenderPass {
public:
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API void Setup(renderer::PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

class LightRangeDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

/// @brief エミッターの発生形状と初速。
/// @note 流れの場は FlowFieldDebugPass へ分けた。同じスイッチだと粒子の形を見たいだけで場の球が画面を埋める。
class VFXGizmoDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

/// @brief FlowField の効く範囲 (球 / Baked の箱)・減衰の目安・流れの向き。
/// @note 選択中は濃く、それ以外は薄く描く。channels を絞った場は破線。
class FlowFieldDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

/// @brief 格子点で SampleFlow を評価した実効流速の矢印。
/// @note 範囲は選択中の FlowField を囲む箱、無ければカメラ前方。channels は全ビットで引く。
class FlowSampleDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;

private:
    std::vector<math::Vector3> m_positions;
    std::vector<math::Vector3> m_velocities;
};

/// @brief 全 WaterComponent の水流・渦・浮力の届く深さ。
/// @note 範囲は浮力 (MakeWaterFluidDesc) と同じ «回転を無視した軸平行の矩形» で描く。
class WaterFlowDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

/// @brief VolumeComponent (重力・渦・爆風・時間・磁場) のトリガー形状と効果の向き・残り時間。
/// @note トリガーが無い・判定できない形状の Volume は赤で知らせる (物理側では黙って効かない)。
class PhysicsVolumeDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

class TerrainCollisionDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

/// @brief NavMesh の面は深度テストありの塗りなので、シーン深度を持つ HDR へ固定で描く。
class NavMeshDebugPass final : public IRenderPass {
public:
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API void Setup(renderer::PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

class DecalDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

class ConstraintDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

/// @brief ラグドールの剛体・可動域・接触点。飽和した関節を色で分ける。
class RagdollDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;

private:
    std::vector<RagdollDebugLine> m_lines;
};

/// @brief 選択中 RigidBody の速度矢印と重心。
class RigidBodyDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

/// @brief IKSolver のチェーン・ターゲット・ポール。
class IKDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

/// @brief SpringBone のチェーン (シミュレーション済みの尾端) とコライダー。
class SpringBoneDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

/// @brief SocketAttachment / TransformConstraint から追従先への線。
class AttachmentDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

/// @brief 選択中の線状エフェクト (VFXLine / VFXBeam / Trail / MeshTrail / LineRenderer) の経路。
class VFXPathDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;

private:
    std::vector<math::Vector3> m_points;
};

/// @brief Terrain の範囲箱と LODGroup の判定球。
class BoundsDebugPass final : public DebugOverlayPass {
public:
    using DebugOverlayPass::DebugOverlayPass;
    FBZZ_ENGINE_API std::string_view Name() const override;
    FBZZ_ENGINE_API bool IsEnabled(const RenderViewInputs& ctx) const override;
    FBZZ_ENGINE_API void Execute(renderer::PassResources& resources, RenderViewInputs& ctx, renderer::RenderPassOutputs&) override;
};

} // namespace fbzz::scene
