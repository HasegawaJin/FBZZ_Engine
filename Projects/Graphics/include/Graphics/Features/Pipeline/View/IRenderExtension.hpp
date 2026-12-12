/// @file    IRenderExtension.hpp
/// @brief   ビューの準備・構築へ機能ごとの処理を差し込む Graphics の拡張点。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 通常経路 (ViewPipeline) は拡張の一覧を順に呼ぶだけで、どの拡張が登録されているかを知らない。
/// @note 開発保留中の RayTracing / PathTracing は、この拡張点の向こうに置く (RayTracingRenderExtension)。
/// @note 拡張を登録しなければ、拡張が足すパス・計画値・準備は一切走らない。
/// @note フックの引数はすべて Features の型 (RenderPipeline・RenderViewResources・ResolvedRenderPlan など) なので、拡張点は Features の組み立て (ViewPipeline) と同じ階層に置く。
/// @note       Frame と RHI はこの型を知らない (拡張の状態は RenderExtensionState、入力は RenderExtensionPayloads の箱だけを知る)。
/// @see Docs/design/graphics-library.md 拡張点 (IRenderExtension)
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <Graphics/Frame/Passes/Context/RenderExtensionDemands.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <memory>
#include <span>
#include <string_view>

namespace fbzz::renderer {

class RenderPipeline;
class ResourceManager;
struct GraphicsCapabilities;
struct RenderAvailability;
struct RenderViewInputs;
struct RenderModeRequest;
struct RenderSettings;
struct RenderViewResources;
struct CommonRenderResources;
struct ResolvedRenderPlan;
struct ViewPipelineExtensions;

/// @brief 描画計画の解決へ渡す入力を、拡張が読むための借用。呼び出しの間だけ有効。
struct RenderPlanInputs {
    ResourceManager& resources; ///< GPU 資源の管理器。ハンドルの実在・寸法を確かめる。
    const RenderSettings& settings; ///< 当該ビューの描画設定。
    const RenderViewResources& view; ///< 当該ビューの資源 (拡張が預けた状態を含む)。
    const CommonRenderResources& shared; ///< ビューをまたいで共有する資源 (拡張が預けた状態を含む)。
    const GraphicsCapabilities& capabilities; ///< GPU の能力。
    bool experimentalFeaturesEnabled; ///< ホストが当該セッションで実験機能 (開発保留中の機能) を許可したか。
};

/// @brief ビューを組む 1 回の呼び出しの間に、順番に呼ばれるフックの集合。
/// @note 描画スレッドだけが呼ぶ。1 つのビューの構築は 1 回の BuildViewPipeline で完結し、呼び出しは入れ子にならない。
/// @note 実装は構築の途中経過を、次のフックへの引き継ぎとしてメンバーに持ってよい (次の BeginViewBuild で捨てる)。
/// @note フックの呼び出し順: BeginViewBuild → RegisterStates → PrepareView → (通常経路の計画の解決: ResolveRenderMode) → PlanView →
/// @note       BuildWholeView → AddAfterGBufferPasses → AddPresentationDiagnostics。
/// @note 拡張がビュー単位・共有で持つ状態は、RenderViewResources / CommonRenderResources の extensionState に
/// @note       拡張 ID (Name) をキーに預ける (RenderExtensionState)。通常経路は状態の型を知らない。
class IRenderExtension {
public:
    virtual ~IRenderExtension() = default;

    /// @return 拡張を識別する名前。同じ名前の拡張は 1 つしか登録されない。
    [[nodiscard]] virtual std::string_view Name() const = 0;

    /// @brief ビューの構築を始めるときに、前回の構築が残したビュー単位の値を戻す。
    /// @param[in,out] context 当該ビューの描画文脈。拡張が書く計画値をここで既定値へ戻す。
    virtual void BeginViewBuild([[maybe_unused]] RenderViewInputs& context) {}

    /// @brief 拡張がビュー単位・共有で持つ状態を、ビューと共有資源の extensionState へ登録する (無ければ作る)。
    /// @note 状態を作るのはここだけ。以降のフックと拡張の関数は、登録済みの状態を読むだけにする。
    /// @param[in,out] view 当該ビューの資源。
    /// @param[in,out] shared ビューをまたいで共有する資源。
    virtual void RegisterStates([[maybe_unused]] RenderViewResources& view, [[maybe_unused]] CommonRenderResources& shared) {}

    /// @brief 通常経路が描画計画を解決する前に、拡張が必要とする資源・入力を準備する。
    /// @param[in,out] context 当該ビューの描画文脈。
    /// @param[in,out] view 当該ビューの資源。
    /// @param[in,out] shared ビューをまたいで共有する資源。
    virtual void PrepareView([[maybe_unused]] RenderViewInputs& context, [[maybe_unused]] RenderViewResources& view,
        [[maybe_unused]] CommonRenderResources& shared)
    {
    }

    /// @brief 拡張が通常経路の処理 (スキニングの出力の省略・プローブの捕捉の予算など) へ求める要求を足す。
    /// @note ビューの描画文脈を作った直後、スキニングと抽出の前に呼ぶ。描画方式・設定・実験機能の許可だけから決めること。
    /// @param[in] context 描画方式・設定・実験機能の許可を持つビューの描画文脈。
    /// @param[in,out] demands 要求の集合。拡張が必要な要求だけを true にする (false へ戻さない)。
    virtual void ContributeDemands([[maybe_unused]] const RenderViewInputs& context,
        [[maybe_unused]] RenderExtensionDemands& demands) const
    {
    }

    /// @brief 通常経路が描画計画を解決した後に、拡張が持つ計画値を決める。
    /// @param[in,out] context 当該ビューの描画文脈。通常パスが読む計画値はここで書く。
    /// @param[in,out] view 当該ビューの資源。
    /// @param[in] plan 通常経路が解決した描画計画。
    virtual void PlanView([[maybe_unused]] RenderViewInputs& context, [[maybe_unused]] RenderViewResources& view,
        [[maybe_unused]] const ResolvedRenderPlan& plan)
    {
    }

    /// @brief RASTER 以外の描画方式 (HYBRID / PATH_TRACING) の解決を引き受ける。
    /// @note 通常経路は RASTER だけを解決する。拡張が引き受けなければ RASTER へ戻し、理由に RENDER_MODE_EXTENSION_UNAVAILABLE を返す。
    /// @note 拡張は自分の状態 (extensionState) から準備状況と被覆を決め、方式・効果・復帰を plan へ書く。
    /// @param[in] inputs 資源・設定・ビュー・共有資源・パスのハンドル・能力・実験機能の許可。
    /// @param[in] request 保存された描画方式の要求。mode は RASTER 以外。
    /// @param[in] available 通常経路が埋めた準備状況 (出力面・ラスタ経路)。
    /// @param[in,out] plan 通常経路がラスタの計画まで埋めた描画計画。引き受けたら結果を書く。
    /// @return この拡張が方式を引き受けた場合は true。引き受けた時点で以降の拡張は呼ばれない。
    [[nodiscard]] virtual bool ResolveRenderMode([[maybe_unused]] const RenderPlanInputs& inputs,
        [[maybe_unused]] const RenderModeRequest& request, [[maybe_unused]] const RenderAvailability& available,
        [[maybe_unused]] ResolvedRenderPlan& plan) const
    {
        return false;
    }

    /// @brief ビュー全体の構築を通常経路の代わりに引き受ける。
    /// @param[in,out] pipeline 当該ビューのグラフ。
    /// @param[in,out] context 当該ビューの描画文脈。
    /// @param[in,out] view 当該ビューの資源。
    /// @param[in,out] shared ビューをまたいで共有する資源。
    /// @param[in] extensions ホストが渡したビュー構築のフック。
    /// @return 引き受けた場合は true。true を返した時点で通常経路はそのビューのパスを登録しない。
    [[nodiscard]] virtual bool BuildWholeView([[maybe_unused]] RenderPipeline& pipeline,
        [[maybe_unused]] RenderViewInputs& context, [[maybe_unused]] RenderViewResources& view,
        [[maybe_unused]] CommonRenderResources& shared, [[maybe_unused]] const ViewPipelineExtensions& extensions)
    {
        return false;
    }

    /// @brief 表面入力 (G-Buffer) が揃った後、照明合成より前にパスを足す。
    /// @param[in,out] pipeline 当該ビューのグラフ。
    /// @param[in,out] context 当該ビューの描画文脈。
    /// @param[in,out] view 当該ビューの資源。
    /// @param[in,out] shared ビューをまたいで共有する資源。
    virtual void AddAfterGBufferPasses([[maybe_unused]] RenderPipeline& pipeline,
        [[maybe_unused]] RenderViewInputs& context, [[maybe_unused]] RenderViewResources& view,
        [[maybe_unused]] CommonRenderResources& shared)
    {
    }

    /// @brief 提示の直前 (診断線の重ね描きの前) に、診断表示のパスを足す。
    /// @param[in,out] pipeline 当該ビューのグラフ。
    /// @param[in,out] context 当該ビューの描画文脈。
    /// @param[in,out] view 当該ビューの資源。
    /// @param[in,out] shared ビューをまたいで共有する資源。
    /// @param[in] source 診断表示の入力になる、LDR チェーンの終端の描画先。
    virtual void AddPresentationDiagnostics([[maybe_unused]] RenderPipeline& pipeline,
        [[maybe_unused]] RenderViewInputs& context, [[maybe_unused]] RenderViewResources& view,
        [[maybe_unused]] CommonRenderResources& shared, [[maybe_unused]] GraphTargetId source)
    {
    }
};

/// @brief 登録された拡張の一覧への借用。呼び出しの間だけ有効。
/// @note 要素が shared_ptr なのは、同じ拡張を複数のビュー・抽出側の登録簿が同時に持つため (持ち主が 1 か所に決まらない)。
using RenderExtensionList = std::span<const std::shared_ptr<IRenderExtension>>;

/// @param[in] extensions 登録された拡張の一覧。
/// @param[in] context 描画方式・設定・実験機能の許可を持つビューの描画文脈。
/// @return すべての拡張の ContributeDemands を合わせた要求。拡張が無ければ何も求めない。
[[nodiscard]] inline RenderExtensionDemands CollectExtensionDemands(
    const RenderExtensionList& extensions, const RenderViewInputs& context)
{
    RenderExtensionDemands demands;
    for (const auto& extension : extensions) {
        extension->ContributeDemands(context, demands);
    }
    return demands;
}

} // namespace fbzz::renderer
