/// @file    IRenderExtension.hpp
/// @brief   ビューの準備・構築へ機能ごとの処理を差し込む Graphics の拡張点。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 通常経路 (ViewPipeline) は拡張の一覧を順に呼ぶだけで、どの拡張が登録されているかを知らない。
/// @note 開発保留中の RayTracing / PathTracing は、この拡張点の向こうに置く (RayTracingRenderExtension)。
/// @note 拡張を登録しなければ、拡張が足すパス・計画値・準備は一切走らない。
/// @see Docs/design/graphics-library.md 拡張点 (IRenderExtension)
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <memory>
#include <span>
#include <string_view>

namespace fbzz::renderer {

class RenderPipeline;
class ResourceManager;
struct RenderAvailability;
struct RenderPassContext;
struct RenderPassHandles;
struct RenderSettings;
struct SceneRayCoverage;
struct RenderViewResources;
struct RenderSharedResources;
struct ResolvedRenderPlan;
struct ViewPipelineExtensions;

/// @brief 描画計画の解決へ渡す入力を、拡張が読むための借用。呼び出しの間だけ有効。
struct RenderPlanInputs {
    ResourceManager& resources; ///< GPU 資源の管理器。ハンドルの実在・寸法を確かめる。
    const RenderSettings& settings; ///< 当該ビューの描画設定。
    const RenderViewResources& view; ///< 当該ビューの資源 (拡張が預けた状態を含む)。
    const RenderSharedResources& shared; ///< ビューをまたいで共有する資源 (拡張が預けた状態を含む)。
    const RenderPassHandles& handles; ///< 当該ビューのパス間で共有するハンドル。
};

/// @brief ビューを組む 1 回の呼び出しの間に、順番に呼ばれるフックの集合。
/// @note 描画スレッドだけが呼ぶ。1 つのビューの構築は 1 回の BuildViewPipeline で完結し、呼び出しは入れ子にならない。
/// @note 実装は構築の途中経過を、次のフックへの引き継ぎとしてメンバーに持ってよい (次の BeginViewBuild で捨てる)。
/// @note フックの呼び出し順: BeginViewBuild → PrepareView → (通常経路の計画の解決: ContributeAvailability) → PlanView →
/// @note       BuildWholeView → AddAfterGBufferPasses → AddPresentationDiagnostics。
/// @note 拡張がビュー単位・共有で持つ状態は、RenderViewResources / RenderSharedResources の extensionState に
/// @note       拡張 ID (Name) をキーに預ける (RenderExtensionState)。通常経路は状態の型を知らない。
class IRenderExtension {
public:
    virtual ~IRenderExtension() = default;

    /// @return 拡張を識別する名前。同じ名前の拡張は 1 つしか登録されない。
    [[nodiscard]] virtual std::string_view Name() const = 0;

    /// @brief ビューの構築を始めるときに、前回の構築が残したビュー単位の値を戻す。
    /// @param[in,out] context 当該ビューの描画文脈。拡張が書く計画値をここで既定値へ戻す。
    virtual void BeginViewBuild([[maybe_unused]] RenderPassContext& context) {}

    /// @brief 通常経路が描画計画を解決する前に、拡張が必要とする資源・入力を準備する。
    /// @param[in,out] context 当該ビューの描画文脈。
    /// @param[in,out] view 当該ビューの資源。
    /// @param[in,out] shared ビューをまたいで共有する資源。
    virtual void PrepareView([[maybe_unused]] RenderPassContext& context, [[maybe_unused]] RenderViewResources& view,
        [[maybe_unused]] RenderSharedResources& shared)
    {
    }

    /// @brief 通常経路が描画計画を解決した後に、拡張が持つ計画値を決める。
    /// @param[in,out] context 当該ビューの描画文脈。通常パスが読む計画値はここで書く。
    /// @param[in,out] view 当該ビューの資源。
    /// @param[in] plan 通常経路が解決した描画計画。
    virtual void PlanView([[maybe_unused]] RenderPassContext& context, [[maybe_unused]] RenderViewResources& view,
        [[maybe_unused]] const ResolvedRenderPlan& plan)
    {
    }

    /// @brief 描画計画の解決へ渡す「実行可能か」の入力に、拡張が持つ資源の準備状況を足す。
    /// @param[in] inputs 資源・設定・ビュー・共有資源・パスのハンドル。
    /// @param[in,out] available 通常経路が埋めた準備状況。拡張が担う項目 (レイ追跡のパイプラインなど) を書き足す。
    /// @param[in,out] coverage 通常経路が空のまま渡す、シーンの被覆。拡張が持つ準備結果から埋める。
    virtual void ContributeAvailability([[maybe_unused]] const RenderPlanInputs& inputs,
        [[maybe_unused]] RenderAvailability& available, [[maybe_unused]] SceneRayCoverage& coverage) const
    {
    }

    /// @brief ビュー全体の構築を通常経路の代わりに引き受ける。
    /// @param[in,out] pipeline 当該ビューのグラフ。
    /// @param[in,out] context 当該ビューの描画文脈。
    /// @param[in,out] view 当該ビューの資源。
    /// @param[in,out] shared ビューをまたいで共有する資源。
    /// @param[in] extensions ホストが渡したビュー構築のフック。
    /// @return 引き受けた場合は true。true を返した時点で通常経路はそのビューのパスを登録しない。
    [[nodiscard]] virtual bool BuildWholeView([[maybe_unused]] RenderPipeline& pipeline,
        [[maybe_unused]] RenderPassContext& context, [[maybe_unused]] RenderViewResources& view,
        [[maybe_unused]] RenderSharedResources& shared, [[maybe_unused]] const ViewPipelineExtensions& extensions)
    {
        return false;
    }

    /// @brief 表面入力 (G-Buffer) が揃った後、照明合成より前にパスを足す。
    /// @param[in,out] pipeline 当該ビューのグラフ。
    /// @param[in,out] context 当該ビューの描画文脈。
    /// @param[in,out] view 当該ビューの資源。
    /// @param[in,out] shared ビューをまたいで共有する資源。
    virtual void AddAfterGBufferPasses([[maybe_unused]] RenderPipeline& pipeline,
        [[maybe_unused]] RenderPassContext& context, [[maybe_unused]] RenderViewResources& view,
        [[maybe_unused]] RenderSharedResources& shared)
    {
    }

    /// @brief 提示の直前 (診断線の重ね描きの前) に、診断表示のパスを足す。
    /// @param[in,out] pipeline 当該ビューのグラフ。
    /// @param[in,out] context 当該ビューの描画文脈。
    /// @param[in,out] view 当該ビューの資源。
    /// @param[in,out] shared ビューをまたいで共有する資源。
    /// @param[in] source 診断表示の入力になる、LDR チェーンの終端の資源名。
    virtual void AddPresentationDiagnostics([[maybe_unused]] RenderPipeline& pipeline,
        [[maybe_unused]] RenderPassContext& context, [[maybe_unused]] RenderViewResources& view,
        [[maybe_unused]] RenderSharedResources& shared, [[maybe_unused]] std::string_view source)
    {
    }
};

/// @brief 登録された拡張の一覧への借用。呼び出しの間だけ有効。
using RenderExtensionList = std::span<const std::shared_ptr<IRenderExtension>>;

} // namespace fbzz::renderer
