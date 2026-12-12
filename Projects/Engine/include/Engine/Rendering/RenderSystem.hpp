/// @file    RenderSystem.hpp
/// @brief   Scene から DrawCall を生成する描画 System。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note MeshRenderer / Light / Camera / Transform を集約し、IRenderer へ送信する。
/// @note Renderer の具体実装には依存せず、ResourceManager とインターフェースだけを使う。
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/Frame/Capture/RenderPassCapture.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>
#include <memory>
#include <span>
#include <string>
#include <Graphics/RHI/Geometry/RenderInstanceInput.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Engine/Scene/Rendering/CameraCullingSettings.hpp>
#include <Engine/Rendering/UI/UISystem.hpp>

namespace fbzz::scene {
class Scene;
struct RenderFrameGeometryCache;
struct ScriptDebugDrawCommand;
struct DebugViewSettings;
}
namespace fbzz::physics  { class World; }
namespace fbzz::renderer {
    class IRenderer;
    class Camera;
    class ResourceManager;
    class SurfacePatchSelectionCacheOwner;
    struct RenderSettings;
}

namespace fbzz::scene {

/// @note 編集プレビュー専用。Scene・シリアライズ・物理・共有ジオメトリキャッシュの対象外。
struct RenderInstancePreview {
    std::string definition; ///< プレビューに使うインスタンス定義へのアセット参照。
    std::shared_ptr<const renderer::InstanceSetData> data; ///< 編集中のインスタンス配置の不変データ。
    math::Matrix4 world = math::Matrix4::Identity(); ///< インスタンス配置をワールド空間に写す変換。
    uint64_t identity = 0; ///< 同じプレビューを描画側で照合する識別子。
    bool erase = false; ///< 削除プレビューを表示するか。
    bool highlight = false; ///< 強調表示するか。
};

/// @note RenderGraph 内へ UI 合成パスを登録するための設定。
/// @note UI を外で描くと PostProcess 後の RT バインド状態に依存し、複数 Viewport で別 RT へ
/// @note 描いてしまう。Output ReadWrite pass として扱い、3D/PostProcess/UI の順序をグラフ
/// @note 依存で固定する。
struct RenderSystemUIOptions {
    bool enabled = false; ///< このビューへ UI 合成パスを登録するか。
    float viewportWidth = 0.0f; ///< UI を合成するビューポートの幅 [px]。
    float viewportHeight = 0.0f; ///< UI を合成するビューポートの高さ [px]。
    math::Vector2 mouseInCanvasSpace = {}; ///< Canvas の左上を原点としたポインター座標。
    bool mousePressed = false; ///< 入力の評価時点でポインターが押下中か。
    UIRenderTargetView targetView = UIRenderTargetView::GameViewport; ///< 表示先を指定して対象の Canvas を選ぶビュー種別。
    /// @note 呼び出し元 Viewport が所有する GPU リソースコンテキスト。null なら UI は描画されない。
    /// @note 複数 Viewport が同フレームに UISystem を呼ぶときインスタンスを分離し、定数バッファの
    /// @note 上書き競合を防ぐ。
    UISystemContext* context = nullptr; ///< ビューポートが所有する UI 資源コンテキストの非所有参照。null なら UI を描画しない。
    bool gameplayInput = false; ///< Game View と Standalone の実行時入力に true、編集プレビューの入力をそのまま使う場合は false。
    /// @note コマンドの借用は RenderSystem の実行中だけ。DebugDraw は線と三角形の値を複製して所有する。
    /// @note ビューの診断用にはスクリプトのフラグとキューを経由せず、最大 8192 件を取り込む。
    std::span<const ScriptDebugDrawCommand> spatialDebugCommands; ///< このビューの診断へ追加する空間描画コマンド列。
    std::span<const RenderInstancePreview> instancePreviews; ///< このビューの描画中だけ借用する編集プレビュー列。
};

/// @note ビューごとの任意入力。既定のままなら UI・物理表示・診断表示・取得を足さない描画になる。
/// @note 呼び出し側は必要な物だけを `{ .ui = &ui, .debugView = &view }` のように名前付きで渡す。
/// @note 並びは designated initializer の書き順と一致させる (宣言順で書く)。
/// @note ポインターはすべて呼び出しの間だけ借用する。
struct RenderSystemOptions {
    const RenderSystemUIOptions* ui = nullptr; ///< UI 合成と入力。null なら UI を描かない。
    const physics::World* physicsWorld = nullptr; ///< 物理の診断描画へ渡す。物理表示が不要なビューでは null。
    const CameraCullingSettings* culling = nullptr; ///< 明示指定がなければシーンのメインカメラから解決する。編集ビューは自分の設定を渡す。
    renderer::RenderPassCapture* capture = nullptr; ///< パスビューアが各パスの出力を取り込む先。null なら取り込まない。
    RenderFrameGeometryCache* frameGeometry = nullptr; ///< 同一フレームの複数ビューで共有する形状キャッシュ。null ならこのビュー内で作る。
    /// @note 呼び出し側が所有する水面 LOD キャッシュ。記録スレッドで呼び出しの間だけ使用する。
    std::shared_ptr<renderer::SurfacePatchSelectionCacheOwner> surfacePatchPlans;
    /// @note このビューへ重ねる診断表示 (コライダー・NavMesh・ギズモ等)。値を複製して使う。
    /// @note null なら DebugViewSettings の既定値。Graphics が読む診断設定は settings 側にある。
    const DebugViewSettings* debugView = nullptr;
    /// @note 検証用。視錐台カリングと遮蔽カリング (CPU の深度と GPU の Hi-Z) を、このカメラから見て行う。null ならこのビューのカメラ。
    /// @note Scene View を上から見ながら、ゲームカメラの視界の外や物陰で何が描画から外れるかを確かめるために使う。描く視点は変えない。
    const renderer::Camera* cullingCamera = nullptr;
    /// @note 比較用。遮蔽の GPU 判定に回す通常メッシュの視錐台判定を、CPU でなく GPU のコンピュートで行う。
    /// @note GPU の遮蔽判定が動かないビュー (カメラの遮蔽カリングが無効など) では、有効でも CPU で判定する。
    bool gpuFrustumCulling = false;
    /// @note このビューの描画統計を読む (Stats の表示など) フレームで true。GPU で判定した配置物も CPU で同じ規則で数え、棄却数と三角形数を見積もる。
    /// @note false の間は数え直さず、CPU の追加の費用は 0。棄却数の代わりに未確定の候補数を出す。
    bool cullingStatsRequested = false;
};

/// @brief 1 つのビューの出力指定。描画先・描画設定・描画を許すレイヤーをまとめる。
struct RenderViewTarget {
    renderer::ResourceHandle<renderer::RenderTargetTag> outputRT = {}; ///< 最終出力先のレンダーターゲット。既定値 (無効なハンドル) はレンダーターゲットを指定しない呼び出しを表す。
    const renderer::RenderSettings* settings = nullptr; ///< このビューの描画設定。null なら呼び出し側の既定を使う。
    fbzz::LayerMask cullingMask = fbzz::Layer::Everything; ///< 描画を許すレイヤーのビット集合。
};

/// @brief 1 つのビュー分の描画を実行する。Scene から描画入力を抽出し、パイプラインを組んで IRenderer へ送る。
/// @param[in,out] scene 描画入力の抽出元。材質・粒子・スキニングなどの描画用状態もここで更新する。
/// @param[in,out] renderer 描画コマンドの送信先。
/// @param[in,out] resources GPU 資源の管理器。
/// @param[in] camera 描画するビューの姿勢と射影。設定による上書きはこの関数の中で解決する。
/// @param[in] view 出力先・描画設定・描画を許すレイヤー。既定値は出力先なし・設定なし・全レイヤー。
/// @param[in] options UI・物理表示・診断・キャッシュなどビューごとの任意入力。
FBZZ_ENGINE_API void RenderSystem(Scene& scene,
                  renderer::IRenderer& renderer,
                  renderer::ResourceManager& resources,
                  const renderer::Camera& camera,
                  const RenderViewTarget& view = {},
                  const RenderSystemOptions& options = {});

} // namespace fbzz::scene
