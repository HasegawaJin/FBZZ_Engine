/// @file    UISystem.hpp
/// @brief   UI の描画資源と CPU 更新を接続する描画アダプター。
/// @author  Hasegawa Jin
/// @date    2026-05-23

/// @note CPU のレイアウト・入力更新と、Canvas ごとの描画を接続する。
/// @note WorldSpace UI には viewProjection を渡して座標変換する。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/Systems/UI/UIInteraction.hpp>
#include <Graphics/Renderer/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/Renderer/Text/FontAtlas.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Resources/ResourceOwnerBinding.hpp>
#include <Graphics/Renderer/Shaders/ShaderDescriptor.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz {
namespace renderer {
class IRenderer;
class ResourceManager;
}
namespace scene {
class Scene;
class GameObject;
}
}

namespace fbzz::scene {

class UIVideoSet;
struct UIVideoSetDeleter {
    FBZZ_ENGINE_API void operator()(UIVideoSet* set) const;
};


/// @note 画像とテキストの描画、およびコンテキストの頂点作業領域で共有する。

/// @note LAYOUT: Assets/Shaders/UI/UICommon.hlsli の UIVertexInput と
/// @note 宣言順・詰め方を一致させること (入力レイアウトは VS のリフレクションから
/// @note 宣言順に組み立てられるので、順番がずれると黙って別の値を読む)。
struct UIVertex2D {
    math::Vector2 pos;
    math::Vector2 uv;
    math::Vector4 color{ 1.0f, 1.0f, 1.0f, 1.0f }; ///< 頂点ごとの色。g_Color に掛かる。色を使わない描画では白を積む。
};

/// @note UI パスの b0。UI は b0 を CameraConstants ではなく UIConstants として使う。

/// @note レイアウトは Assets/Shaders/UI/UICommon.hlsli の cbuffer UIConstants と一致させること。
/// @note エディターの UI マテリアルプレビューもこの定数バッファのレイアウトを使う。
struct UIConstantsCB {
    math::Matrix4 ortho; ///< Canvas 空間 → clip 空間
    math::Vector4 color;  ///< @note 画像では UIImage.color、文字では UIText.color を使う。
    math::Vector4 uvRect; ///< @note xy は UV の最小値、zw は最大値。
    /// @note xy = この矩形の Canvas ピクセル寸法, zw = 予約。
    /// @note 角丸・枠線・影は「何ピクセルぶん」で決まる。UV だけだと縦横比で角の形が変わる。
    math::Vector4 rect;
};
static_assert(sizeof(UIConstantsCB) == 112, "UIConstantsCB layout mismatch with UICommon.hlsli");

/// @note クリップ領域を表す半平面 1 枚。dot(p - point, normal) >= 0 側を残す。

/// @note 半平面の並びで持つ理由: Mask は回転でき、Scroll View 内に Mask を置く入れ子も起きる。
/// @note 回転した矩形どうしの共通部分は矩形にならないため「矩形 1 つ」では表せないが、半平面の
/// @note 並びなら本数が増えるだけで手順は変わらない。
/// @note CPU で切る理由: シェーダー側で捨てる方式だと、クリップの呼び出しをマテリアル作者全員が
/// @note 書き写す必要があり、書き忘れた 1 本だけがマスクを無視する。頂点段階で切れば全マテリアル
/// @note に等しく効く。
struct UIClipPlane {
    math::Vector2 point{};
    math::Vector2 normal{};
};

/// @note UIImage.materialPath から解決した 1 件ぶんの描画設定。
/// @note PSO まで持つ理由: .mat の blend_mode で加算合成のゲージと通常合成のパネルが同じ
/// @note Canvas に並ぶ。UI 既定の ALPHA_BLEND 固定 PSO を使い回すと blend_mode が無視される。
/// @note 値で持つ理由 (shared_ptr にしない): materialCache (unordered_map) の要素としてしか
/// @note 存在せず、rehash しても要素アドレスは動かない (無効化はイテレータのみ)。所有権を
/// @note 共有する相手も居ないため shared_ptr は参照カウント分だけ無駄になる。
struct UIMaterialBinding {
    std::vector<std::string> texturePaths;
    renderer::Material                                   material;
    renderer::ShaderDescriptor                           descriptor; ///< 上書きを名前でバイトオフセットへ写像するのに要る。
    renderer::ResourceHandle<renderer::PipelineStateTag> screenPso;
    renderer::ResourceHandle<renderer::PipelineStateTag> worldPso;
    /// @note 上書きを持つ要素だけが通す一時 cbuffer。
    /// @note マテリアルごとに 1 本で足りる: 定数バッファの Update は Upload Arena のスライスを
    /// @note 切るため、同じハンドルへ Submit を繰り返しても記録済み Draw はそれぞれの書き込み
    /// @note 時点を読む (頂点バッファはこれが効かないため本数を別途持つ)。
    renderer::ResourceHandle<renderer::ConstantBufferTag> overrideConstants;
    /// @note 上書き合成の作業領域。cbuffer サイズはマテリアルごとに決まるため、解決時に 1 度確保すれば
    /// @note 以降のフレームで確保が起きない。
    /// @note FrameAllocator を使わない理由: 毎フレーム捨てる前提でバンプするが、ここは同じ長さを
    /// @note 使い回すだけなので、確保済み領域を持つほうが安い (定常状態で確保回数 0)。
    std::vector<std::uint8_t>                            overrideScratch;
    bool valid = false;
};

/// @note Viewport / Scene ごとに一つ生成してライフタイムを呼び出し元が管理する。
/// @note 複数 Viewport (Game/Scene/CanvasEditor) が同一フレームに UISystem を呼ぶとき、
/// @note static リソースを共有すると定数バッファが上書きし合うため、インスタンスで分離する。
/// @note Context 自身が ResourceManager の持ち主 (IGpuResourceOwner) になる。UISystem の入口で Bind し、
/// @note デバイスのリセットや ResourceManager の破棄では ReleaseResources が GPU 資源を返す。
/// @note Manager が登録先のアドレスを保持するので、Bind 後の Context は移動・コピーしない (できない)。
struct UISystemContext : UIInteractionContext, renderer::IGpuResourceOwner {
    FBZZ_ENGINE_API UISystemContext();
    /// @note 先頭で登録を外し、メンバーの破棄後にフックが走らないようにする。
    FBZZ_ENGINE_API ~UISystemContext() override;
    UISystemContext(const UISystemContext&) = delete;
    UISystemContext& operator=(const UISystemContext&) = delete;

    /// @note 資源は使う入口 (PrepareUIResources) が遅延して作るので、ここでは何もしない。
    FBZZ_ENGINE_API void CreateResources(renderer::ResourceManager& resources) override;
    /// @note UISystemReleaseGpuResources と同じ。デバイスのリセット・登録解除・Manager の破棄で呼ばれる。
    FBZZ_ENGINE_API void ReleaseResources(renderer::ResourceManager& resources) override;

    renderer::ResourceOwnerBinding gpuBinding; ///< 持ち主としての登録先 Manager との結び付き。
    bool initialized = false;
    /// @note 当たり判定に使っている矩形・アンカー・ピボットを重ねて描く。呼び出し側が
    /// @note DebugViewSettings::showUIRects から毎フレーム入れる。
    /// @note DebugViewSettings を直接見ない理由: UISystem は Editor/Standalone/各 Viewport から
    /// @note 呼ばれる自由関数で設定の所有者を知らない。知っている側が渡せば Viewport ごとの
    /// @note 出し分けもできる。
    std::unique_ptr<UIVideoSet, UIVideoSetDeleter> video; ///< 現在の Game View で使う動画と GPU テクスチャ。
    uint64_t videoSceneGeneration = 0; ///< Play 中のシーン世代。0 の間はポスターだけを描画する。
    bool showRects = false;
    bool reversedDepth = false;

    renderer::ResourceHandle<renderer::ShaderTag>         shader;
    renderer::ResourceHandle<renderer::ShaderTag>         textShader;
    renderer::ResourceHandle<renderer::ConstantBufferTag> constants;
    renderer::ResourceHandle<renderer::PipelineStateTag>  pso;
    renderer::ResourceHandle<renderer::PipelineStateTag>  worldPso;
    renderer::ResourceHandle<renderer::ShaderTag>         depthCopyShader;
    renderer::ResourceHandle<renderer::ConstantBufferTag> depthCopyConstants;
    renderer::ResourceHandle<renderer::PipelineStateTag>  depthCopyPso;
    /// @note 選択マスク用: 不透明・深度書き込みあり・カリング無し。
    /// @note 通常の UI PSO を使い回さない理由: UI は DEPTH_OFF のため選択マスク RT の深度が
    /// @note 初期値のままになり、SelectionOutline.hlsl の遮蔽判定が 3D の手前でだけ落ちて輪郭が消える。
    renderer::ResourceHandle<renderer::PipelineStateTag>  selectionMaskPso;
    renderer::ResourceHandle<renderer::TextureTag>        whiteTexture;
    /// @note キーは「フォントのパス + 焼いた解像度」。同じフォントでも表示サイズが違えば
    /// @note 別実体になる (理由は FontAtlas.hpp を参照)。
    std::unordered_map<std::string, renderer::FontAtlas>  fontAtlasCache;
    /// @note .mat のパスで引く。1 フレームに何度も同じマテリアルが出てくるうえ、
    /// @note 解決はシェーダーのロードとリフレクションを伴うので毎回やる値段ではない。
    std::unordered_map<std::string, UIMaterialBinding>    materialCache;

    /// @note 上の 2 つのキャッシュのうちマテリアルを «いつ捨てるか» の判定に使う版数。UISystem の入口で
    /// @note ResourceManager / AssetManager の現在値と突き合わせる。デバイスのリセットは持ち主のフックが扱う。
    /// @note 呼び出し側に任せない理由: デバイスロストとアセット再取り込みのどちらも UI の
    /// @note 呼び出し側 (Editor/Runtime) が知らされる仕組みが無く、«忘れずに呼ぶ» を期待した
    /// @note 結果 .mat を編集しても再起動まで反映されない状態が長く残った。
    /// @note 初期値が 0 / -1 の理由: «1 度も同期していない» を表せる。初回は空キャッシュを捨てるだけで無害。
    std::uint64_t cachedShaderVersion   = 0;
    int           cachedAssetGeneration = -1;

    std::vector<std::vector<UIVertex2D>>                  textPageScratch; ///< グリフ頂点をアトラスのページごとに溜める領域。ページ数はフォント依存。

    /// @note いま有効なクリップ半平面。Mask / Scroll View に入るたび 4 枚積み、抜けると外す。
    /// @note 深さごとに分けない理由: 積んだ面は子孫すべてに効き続けるため、1 本のスタックが
    /// @note 階層の状態をそのまま表す。
    std::vector<UIClipPlane>                              clipPlanes;

    /// @note DrawCall ごとに別の頂点バッファを配る (プールは使い回し、確保はウォームアップ中だけ)。
    /// @note DX12 は DrawCall をコマンドリストへ記録するだけで実行はフレーム末尾のため、1 本を
    /// @note Draw のたびに上書きすると全 Draw が最後の頂点を読み、UI 要素が同じ矩形になる。
    /// @note 記録型を前提に DX11 も同じ経路へ揃える。前フレーム GPU が読んでいる実体も貸さない
    /// @note (規則は DynamicBufferPool.hpp)。プールはフレームが変わったときだけ巻き戻すため、
    /// @note 1 フレームに同じ Context が複数回描いても記録済み Draw と実体の 1 対 1 は保たれる。
    /// @note 下限を 1 にする理由: 矩形 1 枚ごとに 1 本借りるため、既定 1024 頂点を下限にすると
    /// @note 本数×1024 頂点が常駐する。要求そのもの (2 の冪へ切り上げ) で足りる。
    renderer::DynamicVertexBufferPool vertexPool{ 1 };
};

/// @note Context の定数バッファ・PSO・フォント・描画キャッシュを各作成元へ返す。
/// @note 頂点プールは自動解放するが、ホストの終了時は全 GPU キャッシュを明示的に畳む。
FBZZ_ENGINE_API void UISystemReleaseGpuResources(UISystemContext& context, renderer::ResourceManager& resources);
/// @note 各ハンドルの作成元へ返す。作成元が終了済みでも安全に Context を空にする。
FBZZ_ENGINE_API void UISystemReleaseGpuResources(UISystemContext& context);

/// @note 呼び手が束縛した最終出力の深度へ、Reversed-Z のシーン深度を正規化 UV で転写する。
/// @note カラーは保持する。描画スケールと出力の深度規約が違っても WorldSpace UI の遮蔽を保つ。
FBZZ_ENGINE_API bool UICopySceneDepth(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                      UISystemContext& context, renderer::ResourceHandle<renderer::TextureTag> sceneDepth,
                      bool reversedOutput);


/// @note フォントアトラスとマテリアル解決のキャッシュを捨てる。

/// @note 通常は UISystem が入口で版数を見て自分で呼ぶ (UISystemContext の版数フィールドを参照)。
/// @note 明示的に呼ぶのは «版数では表せない» 捨て方をしたいときだけ。

/// @param[in] resources 呼び出し互換用。GPU 資源はキャッシュに記録した作成元へ返す。
/// @note (実体はもう無く、ハンドルだけが残っている)。
FBZZ_ENGINE_API void UISystemFlushCache(UISystemContext& context, renderer::ResourceManager* resources);

/// @note カメラのワールド位置 cameraWorldPos とワールド回転 cameraWorldRot。
/// @note WorldSpace ヒット判定と ScreenSpaceCamera モードのためのカメラ姿勢。
/// @note WorldSpace / ScreenSpaceCamera を使わない場合はデフォルト値でよい。
/// @note viewProjection: WorldSpace / ScreenSpaceCamera canvas 用のカメラ VP 行列。
/// @note targetView: Game / UI Editor など、呼び出し元 Viewport の役割に応じて描画対象 Canvas を絞る。
/// @note frameCount: 現在のフレーム番号。入力処理を 1 フレーム 1 回に絞る判定に使う。呼び出し側が毎フレーム渡す。
/// @note unscaledDeltaTime: TimeScale 未適用のフレーム秒。方向入力の繰り返しに使う。
FBZZ_ENGINE_API void UISystem(Scene& scene,
              renderer::IRenderer& renderer,
              renderer::ResourceManager& resources,
              UISystemContext& context,
              float viewportWidth,
              float viewportHeight,
              math::Vector2 mouseInViewport,
              bool mousePressed,
              math::Vector3    cameraWorldPos = math::Vector3::ZERO,
              math::Quaternion cameraWorldRot = math::Quaternion::Identity(),
              const math::Matrix4& viewProjection = math::Matrix4::Identity(),
              UIRenderTargetView targetView = UIRenderTargetView::GameViewport,
              std::uint64_t frameCount = 0,
              float unscaledDeltaTime = 0.0f);

/// @note isSelected が true を返した UI 要素の矩形を、いま束ねられている選択マスク RT へ白で塗る。
/// @note 呼び出し側が選択マスク RT をバインドしてから呼ぶこと。
/// @note 輪郭自体を UI パスで描かない理由: 3D オブジェクトの選択輪郭は SelectionOutline パスが
/// @note マスクの縁を検出して描く。UI だけ別に描くと太さも色も RenderSettings の
/// @note outlineColor/outlineWidth から外れ、同じ「選択中」が 2 種類の見た目になる。
FBZZ_ENGINE_API void UISelectionMaskSystem(Scene& scene,
                           renderer::IRenderer& renderer,
                           renderer::ResourceManager& resources,
                           UISystemContext& context,
                           float viewportWidth,
                           float viewportHeight,
                           const std::function<bool(GameObject&)>& isSelected,
                           math::Vector3    cameraWorldPos = math::Vector3::ZERO,
                           math::Quaternion cameraWorldRot = math::Quaternion::Identity(),
                           const math::Matrix4& viewProjection = math::Matrix4::Identity(),
                           UIRenderTargetView targetView = UIRenderTargetView::GameViewport);

} // namespace fbzz::scene
