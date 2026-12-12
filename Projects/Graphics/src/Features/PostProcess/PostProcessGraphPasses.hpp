/// @file    PostProcessGraphPasses.hpp
/// @brief   ビューのポスト処理チェーンを RenderGraph に登録する型付きパス。
/// @author  Hasegawa Jin
/// @date    2026-11-28
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/View/Settings/SelectionSettings.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <cstdint>
#include <string>

namespace fbzz::renderer {

struct RenderViewResources;

/// @return 指定した TAA サンプル位相の履歴を登録・参照する論理名。
[[nodiscard]] inline std::string TaaRawHistoryName(uint32_t phase)
{
    return "TaaRawHistory" + std::to_string(phase);
}

/// @brief モーションブラー — 速度 (なければ深度の再投影) の向きに画像を流し、動きをなめらかに見せる。
/// @note 設定 (motionBlur.enabled) が無効なときは、登録する側がグラフへ載せない。Plan を持たず毎フレーム Setup が呼ばれる。
class MotionBlurPass final : public RenderPassWith<MotionBlurPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録。
        const RenderViewLayout& layout; ///< ビューの内部解像度。
        const CommonRenderResources& common; ///< カメラの定数バッファ。
        const PostProcessResources& postProcessResources; ///< モーションブラーのシェーダー。
        const RenderViewResources& view; ///< ビュー専用の結果テクスチャと拡張グラフィックス定数バッファ。
    };

    explicit MotionBlurPass(bool readsVelocity) : m_readsVelocity(readsVelocity) {}

    std::string_view Name() const override { return "MotionBlur"; }
    void Setup(PassBuilder& builder) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    bool m_readsVelocity; ///< このビューに速度バッファを書くパスが登録されるか。
};
FBZZ_DECLARE_PASS_WITH(MotionBlurPass, FBZZ_GRAPHICS_API);

/// @brief 最終画面の合成 — HDR をトーンマップし、ブルーム・フォグ・色調整・水中表現などを 1 回の全画面描画で仕上げる。
/// @note RenderPassWith で書いたパス。出力の論理名をコンストラクターの引数に持ち、申告 (Setup) がシーンの水域・登録簿・水中の状態も読むので、
/// @note Plan を持たず (計画は省かれず) 毎フレーム Setup が呼ばれる。Setup は Inputs の部品だけを読む。
class CompositePass final : public RenderPassWith<CompositePass> {
public:
    /// @brief 申告 (Setup) と記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・カメラ。
        const RenderViewLayout& layout; ///< 内部解像度・TAA のジッター・専用の表示経路 (dedicatedViewActive) か。
        const RenderPassInputs& passInputs; ///< 照明・環境 (水中・空)・シーンの水域・時刻。
        const RenderPassResourceAccess& access; ///< グラフの資源の登録簿と、水の媒質の失敗の記録を読む経路。
        const RenderScreenSpaceState& screenSpace; ///< 外部反射の計画。
        const RenderWaterState& water; ///< 水の媒質・界面の計画と、光学処理を省略できるタイル。
        const PostProcessSettings& postProcess; ///< ポストプロセスの設定。
        const DisplaySettings& display; ///< 表示設定 (明るさ・発光の強さ)。
        const AutoExposureSettings& autoExposure; ///< 自動露出の設定 (結果を束縛するか)。
        const MotionBlurSettings& motionBlur; ///< モーションブラーの設定 (結果を読むか)。
        const LUTColorGradingSettings& lutColorGrading; ///< LUT カラーグレーディングの設定。
        const VolumetricLightSettings& volumetricLight; ///< 体積光の設定 (水中の光を読むか)。
        const RenderGraphSettings& graph; ///< パスの上書き (体積光が無効にされていないか)。
        const CommonRenderResources& common; ///< カメラ・ライトの定数バッファと全画面描画のパイプライン状態。
        const PostProcessResources& postProcessResources; ///< 合成のシェーダー・ポストプロセス定数バッファ・LUT。
        const SkyResources& skyResources; ///< 大気フォグ用の大気の定数バッファ。
        const FroxelFogResources& froxelFogResources; ///< フロクセル霧の定数バッファ。
        const RenderViewResources& view; ///< ビュー専用のモーションブラー・体積光・霧・水の媒質の資源。
    };

    explicit CompositePass(std::string_view output) : m_output(output) {}

    std::string_view Name() const override { return passname::COMPOSITE; }
    void Setup(PassBuilder& builder, const Inputs& in) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    std::string m_output; ///< 合成後のカラーを書き込む描画ターゲットの論理名。
};
FBZZ_DECLARE_PASS_WITH(CompositePass, FBZZ_GRAPHICS_API);

/// @brief TAA — 毎フレーム小さくずらして描いた画像を、過去の履歴と混ぜて輪郭のちらつきを抑える。
/// @note RenderPassWith で書いたパス。速度バッファ・位相履歴をグラフが持つかをコンストラクターの引数に持つので、Plan を持たず (計画は省かれず) 毎フレーム Setup が呼ばれる。
/// @note ビューごとの TAA の履歴は Inputs の `RenderViewResources& view` から読み書きする (パスは別に借用を持たない)。
class FBZZ_GRAPHICS_API TaaPass final : public RenderPassWith<TaaPass> {
public:
    /// @brief 申告 (Setup) と記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・カメラ・申告した資源の取得。
        const RenderViewLayout& layout; ///< 内部解像度とジッター量。
        const RenderPassInputs& passInputs; ///< フレーム番号 (履歴の位相) とシーンの入力 (静止の証明)。
        const RenderCullingState& culling; ///< カリング設定 (静止の証明の照合キー)。
        const RenderScreenSpaceState& screenSpace; ///< TAA を使うか (taaActive)・外部の反射解決の計画。
        const RenderPlanSettings& plan; ///< 描画パイプラインと表示モード (GBuffer を読むか・静止の証明)。
        const GeometrySettings& geometry; ///< 描画方式 (静止の証明の照合キー)。
        const TAASettings& taa; ///< TAA の設定 (feedback)。
        const LUTColorGradingSettings& lutColorGrading; ///< LUT カラーグレーディングの設定 (履歴を混ぜた後も同じ色調整を掛けるか)。
        const CommonRenderResources& common; ///< カメラの定数バッファ。
        const PostProcessResources& postProcessResources; ///< TAA のシェーダー・パイプライン状態・LUT・ポストプロセス定数バッファ。
        const ClusterLightResources& clusterLightResources; ///< クラスタライティングの定数バッファ。
        RenderViewResources& view; ///< ビュー別の TAA の履歴 (書き換える)・拡張グラフィックス定数バッファ・粒子の反応マスク。
    };

    /// @param[in] readsVelocity このビューのグラフが速度バッファを生成するか。
    /// @param[in] phaseHistoryRegistered 全位相分のカラー履歴がグラフに登録されたか。
    TaaPass(bool readsVelocity, bool phaseHistoryRegistered)
        : m_readsVelocity(readsVelocity), m_phaseHistoryRegistered(phaseHistoryRegistered) {}

    std::string_view Name() const override { return "TAA"; }
    void Setup(PassBuilder& builder, const Inputs& in) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    bool m_readsVelocity; ///< このビューに速度バッファを書くパスが登録されるか。
    bool m_phaseHistoryRegistered; ///< 全位相分のカラー履歴を依存関係として使えるか。
};
FBZZ_DECLARE_PASS_WITH(TaaPass, FBZZ_GRAPHICS_API);

/// @brief 内部解像度で仕上がったチェーンの出力を、出力先の実寸へ拡大 (または縮小) して写す。
/// @note 等倍のフレームでは登録されない (チェーンが出力先へ直接書き終えている)。Plan を持たず毎フレーム Setup が呼ばれる。
class UpscalePass final : public RenderPassWith<UpscalePass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・出力先。
        const RenderViewLayout& layout; ///< 内部解像度・出力解像度・チェーンの出力先。
        const CommonRenderResources& common; ///< ただのコピーのシェーダーとポストプロセス用のパイプライン状態。
        const PostProcessResources& postProcessResources; ///< 拡大・縮小のシェーダーとポストプロセス定数バッファ。
    };

    std::string_view Name() const override { return "Upscale"; }
    void Setup(PassBuilder& builder) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(UpscalePass, FBZZ_GRAPHICS_API);

/// @brief LDR の最新画像を FXAA または等倍コピーでチェーンの終端へ書く。
class PostProcessOutputPass final : public RenderPassWith<PostProcessOutputPass> {
public:
    enum class Filter { FXAA, COPY };

    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録。
        const RenderViewLayout& layout; ///< 内部解像度。
        const CommonRenderResources& common; ///< ただのコピーのシェーダーとポストプロセス用のパイプライン状態。
        const PostProcessResources& postProcessResources; ///< FXAA のシェーダーとポストプロセス定数バッファ。
    };

    /// @param[in] input チェーンで一つ前の描画結果の論理名。
    /// @param[in] output チェーン終端の論理名。
    /// @param[in] filter 終端へ転写する際に使う画素フィルター。
    PostProcessOutputPass(std::string_view input, std::string_view output, Filter filter)
        : m_input(input), m_output(output), m_filter(filter) {}

    std::string_view Name() const override { return m_filter == Filter::FXAA ? "FXAA" : "TAA_Blit"; }
    void Setup(PassBuilder& builder) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    std::string m_input; ///< 読み取る最新 LDR の論理名。
    std::string m_output; ///< 書き込み先の論理名。
    Filter m_filter; ///< 転写に使うフィルター。
};
FBZZ_DECLARE_PASS_WITH(PostProcessOutputPass, FBZZ_GRAPHICS_API);

/// @brief ユーザーシェーダーの効果 (カスタムポストプロセス) のパスが読む部品。HDR の段と LDR の段で共通。
/// @note C# の Render.SetCustomPostProcessParameter の上書きは、設定の節 (postProcess.customEffects の parameters) に合成済みで届く。パスは節を読むだけ。
struct CustomEffectInputs {
    const ViewCore& core; ///< 描画の記録・資源・内部解像度とチェーンの出力先・時刻・シーン入力の効果 (解決済みのシェーダーと材質)。
    const RenderSelectionState& selection; ///< 物体マスクを描くビューか (マスクを読むと申告するか・束縛するか)。
    const PostProcessSettings& postProcess; ///< カスタム効果の設定 (強さ・パラメーター・反復・縮小・追加入力)。
    const CommonRenderResources& common; ///< 全画面描画のパイプライン状態と、色のコピーのシェーダー。
    const PostProcessResources& postProcessResources; ///< ポストプロセス定数バッファ・拡大合成のシェーダー・合成方式ごとのパイプライン状態。
};

/// @brief HDR の段 (トーンマップ前の AfterOpaque / SceneHDR) のユーザーシェーダーの効果 1 つ。HDR をその場で書き換え、書いた値はブルームと露出へ流れる。
/// @note Plan を持たない。申告がパス自身の引数 (効果の添字) と設定の節 (vector を持つので Plan に置けない) を読み、同じ名前でも中身が変わりうるため、計画は省かず毎フレーム呼ぶ。
/// @note 加算は 1 パス、置き換え (OPAQUE) は HDR を作業用へ退避して描き戻し、縮小・反復は作業用 2 枚で回してから実寸へ合成する。
class CustomHdrPass final : public RenderPassWith<CustomHdrPass> {
public:
    using Inputs = CustomEffectInputs;

    /// @param[in] name パス名 (段の接頭辞と連番。パスの上書きと計測に使う)。
    /// @param[in] effectIndex 設定のカスタム効果の並び (postProcess.customEffects) とシーン入力の効果に共通する添字。
    CustomHdrPass(std::string name, uint32_t effectIndex) : m_name(std::move(name)), m_effectIndex(effectIndex) {}

    std::string_view Name() const override { return m_name; }
    void Setup(PassBuilder& builder, const Inputs& in) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    std::string m_name; ///< パス名。
    uint32_t m_effectIndex; ///< 描く効果の添字。
};
FBZZ_DECLARE_PASS_WITH(CustomHdrPass, FBZZ_GRAPHICS_API);

/// @brief LDR の段 (トーンマップ後のチェーン) のユーザーシェーダーの効果 1 つ。直前の結果を読んで新しい画像を作り、後段の入力として公開する。
/// @note Plan を持たない。申告がパス自身の引数 (読む・書く論理名) と設定の節を読み、効果の有効・無効で同じ名前のパスの出力先が変わりうるため、計画は省かない。
/// @note 縮小・反復はこの段では効かない (作業用の 2 枚をチェーンの入出力に使い切っているため。CustomPostProcessPass.cpp の冒頭を参照)。
class CustomPostProcessPass final : public RenderPassWith<CustomPostProcessPass> {
public:
    using Inputs = CustomEffectInputs;

    /// @brief チェーンの中での位置 (どこから読み、どこへ書くか)。
    struct Link {
        std::string_view input; ///< 読む色の論理名 (直前の効果の出力か LDR)。
        std::string_view output; ///< 書く色の論理名 (作業用の CustomPostProcess0/1 か、チェーンの出力)。
        uint32_t outputSlot; ///< 作業用の番号 (0・1)。作業用の数以上ならチェーンの出力先 (chainOutputRT) へ書く。
    };

    /// @param[in] name パス名 (CustomPostProcess と連番。パスの上書きと計測に使う)。
    /// @param[in] effectIndex 設定のカスタム効果の並びとシーン入力の効果に共通する添字。
    /// @param[in] link チェーンの中での位置。
    CustomPostProcessPass(std::string name, uint32_t effectIndex, const Link& link)
        : m_name(std::move(name)), m_effectIndex(effectIndex), m_input(link.input), m_output(link.output),
          m_outputSlot(link.outputSlot) {}

    std::string_view Name() const override { return m_name; }
    void Setup(PassBuilder& builder, const Inputs& in) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    std::string m_name; ///< パス名。
    uint32_t m_effectIndex; ///< 描く効果の添字。
    std::string m_input; ///< 読む色の論理名。
    std::string m_output; ///< 書く色の論理名。
    uint32_t m_outputSlot; ///< 作業用の番号。作業用の数以上ならチェーンの出力先。
};
FBZZ_DECLARE_PASS_WITH(CustomPostProcessPass, FBZZ_GRAPHICS_API);

/// @brief エディターで選択された物の輪郭を、選択マスクから描いて LDR のチェーンへ合成する。
/// @note Plan を持たない。申告がパス自身の引数 (読む・書く論理名) を読み、TAA・カスタム効果・FXAA の有無で、同じ位置・同じ名前のまま読む先と書く先が変わる。
/// @note       計画の省略の鍵 (型・名前・Plan の部品の中身) にパスの引数は入らないので、Plan を持つと古い申告を使い回しうる。計画は省かず毎フレーム Setup を呼ぶ。
/// @note 登録する側 (AddPostProcessPasses) が、輪郭を描くビュー (selectionOutlineEnabled) で、ホストが選択マスクを描くときだけ載せる。
class SelectionOutlinePass final : public RenderPassWith<SelectionOutlinePass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・申告済みの資源 (直前の結果が無いときの LDR・HDR の深度)。
        const RenderViewLayout& layout; ///< 内部解像度と出力の解像度 (輪郭の太さを出力の画素で揃える)。
        const SelectionSettings& selection; ///< 輪郭の色と太さ。
        const CommonRenderResources& common; ///< 全画面描画のパイプライン状態。
        const PostProcessResources& postProcessResources; ///< ポストプロセス定数バッファ。
        const OutlineMaskResources& outline; ///< 輪郭のシェーダーと定数バッファ。
    };

    /// @param[in] input チェーンで一つ前の描画結果の論理名 (LDR かカスタム効果の出力)。
    /// @param[in] output 輪郭を合成した色を書く論理名。FXAA が続くなら中継 (Outline)、続かなければチェーンの出力。
    SelectionOutlinePass(std::string_view input, std::string_view output) : m_input(input), m_output(output) {}

    std::string_view Name() const override { return "SelectionOutline"; }
    void Setup(PassBuilder& builder) const;
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);

private:
    std::string m_input; ///< 読む色の論理名。
    std::string m_output; ///< 書く色の論理名。
};
FBZZ_DECLARE_PASS_WITH(SelectionOutlinePass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
