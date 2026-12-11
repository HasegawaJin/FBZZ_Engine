/// @file    ViewCore.hpp
/// @brief   全パスが共通で読む入力 (コマンド記録・問い合わせ・カメラ・解像度・資源) だけを見せる窓口。
/// @author  Hasegawa Jin
/// @date    2026-12-07

/// @note RenderPassWith の Plan / Inputs に `const ViewCore&` と書くと、パスはこの窓口を受け取る。
/// @note RenderViewInputs の settings (設定全体) は、ここから見えない。
/// @note パスが設定を読むときは設定の節を、資源を読むときは資源の持ち主を、Plan / Inputs に型で書く。
#pragma once
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>

namespace fbzz::renderer {

struct ViewVisibility;
class CaptureView;

/// @brief RenderViewInputs のうち、全パスが共通で使う部分だけを読む窓口。値は持たず、元の入力を指すだけ。
/// @note 持ち主は RenderPassWith の呼び出しの間だけ生きる呼び出し側。パスは ViewCore を保存しない。
/// @note 今は RenderPassBinding の settings が残っているため、そこだけ見せない形にしてある。
/// @note RenderPassBinding からその 2 つを外したら、この型は RenderPassBinding・RenderViewLayout・RenderPassInputs を
/// @note 直接継承する構造体へ置き換えられる (パス側は ViewCore の関数名を変えるだけで済む)。
/// @see Docs/design/graphics-library.md
class ViewCore {
public:
    /// @param[in] ctx このビューの入力。ViewCore より長く生きること。
    explicit ViewCore(const RenderViewInputs& ctx) : m_ctx(ctx) {}

    /// @return 描画・コンピュートの記録、描画先の束縛、PSO の要求の窓口。
    [[nodiscard]] IRenderContext& Commands() const { return m_ctx.commands; }
    /// @return 寸法と能力を読む窓口。
    [[nodiscard]] const IRendererInfo& Info() const { return m_ctx.info; }
    /// @return 記録と直列化が要る資源操作の窓口。
    [[nodiscard]] IRenderResourceOperations& ResourceOps() const { return m_ctx.resourceOps; }
    /// @return 加速構造を構築する窓口。レイトレーシングの拡張だけが使う。
    [[nodiscard]] IRayTracingDevice& RayTracing() const { return m_ctx.rayTracing; }
    /// @return GPU 資源を解決・更新する管理器。
    [[nodiscard]] ResourceManager& Resources() const { return m_ctx.resources; }
    /// @return このビューの姿勢・射影。
    [[nodiscard]] const Camera& GetCamera() const { return m_ctx.camera; }
    /// @return 最終出力先のレンダーターゲット。
    [[nodiscard]] ResourceHandle<RenderTargetTag> OutputRT() const { return m_ctx.outputRT; }
    /// @return このビューで描画を許すレイヤーのビット集合。
    [[nodiscard]] uint32_t CullingMask() const { return m_ctx.cullingMask; }
    /// @return パスの GPU 計測の区間を開始・終了するフック。
    [[nodiscard]] const RenderGpuScopes& GpuScopes() const { return m_ctx.gpuScopes; }
    /// @return ビューの内部解像度・出力先・TAA ジッターなどの配置。
    [[nodiscard]] const RenderViewLayout& Layout() const { return m_ctx; }
    /// @return 照明・シーン入力・スキニング要求・フレーム時刻。
    [[nodiscard]] const RenderPassInputs& PassInputs() const { return m_ctx; }
    /// @return 申告した名前から資源を引く窓口。パス実行中は申告済みの名前しか引けない。
    [[nodiscard]] PassResources Res() const { return m_ctx.Res(); }
    /// @brief 資源の持ち主 T (IGpuResourceOwner の派生) を読む。RenderPassWith を通らない補助関数が、Plan / Inputs に型を書く代わりに使う。
    /// @tparam T 読みたい持ち主の型。ResourceLifetime::AcquireOwnedSystem で取り出せる型。
    /// @return 持ち主への参照。ReadPart<T>(ctx) と同じ登録簿を引く (取り出しの経路は 1 つ)。
    template<class T>
    [[nodiscard]] const T& Owner() const { return m_ctx.resources.Lifetime().template AcquireOwnedSystem<T>(); }
    /// @return 可視性の判定 (遮蔽・視錐台・距離) と描画の束ねが読む部品への参照の束。定義は ViewVisibility.hpp (使うときはそれを include する)。
    [[nodiscard]] ViewVisibility Visibility() const;
    /// @brief このビューの入力から、別カメラで撮影する入れ子のビュー (撮影の入力) を作る。定義は CaptureView.hpp (使うときはそれを include する)。
    /// @param[in] camera 撮影のカメラ。
    /// @param[in] options 出力先・論理名の対応表・面撮影の b8 を引き継ぐか。
    /// @return 撮影の入力を閉じ込めた窓口。このビューの入力より短く生きること。
    /// @note 入れ子の描画 (撮影の中で配置物を描く ExecuteInstanceCapture など) だけが使う。撮影の入力も部品としてだけ読める。
    [[nodiscard]] CaptureView Capture(const Camera& camera, const CaptureInputsOptions& options) const;

private:
    const RenderViewInputs& m_ctx; ///< 読み取り元の入力。非所有。
};

}
