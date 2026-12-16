/// @file    RenderFeatureState.hpp
/// @brief   機能別のビュー単位の計画と状態 (画面空間・水・スキニング) と、粒子描画の記録の型。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace fbzz::renderer {

/// @brief SSR・ハイブリッド反射のビュー単位の計画。
/// @note RenderViewInputs が束ねる基底型の 1 つ。ビューを組む側だけが書き、Execute からは書かない。
/// @note SSR の記録結果・SSR の寄与・速度バッファの更新結果は Execute の結果なので、ブラックボード (ScreenSpaceBlackboardKeys.hpp) が持つ。
/// @brief 鏡面の間接光 (反射) を担う経路。ビューを組む側が 1 回だけ決め、パスは値を読むだけにする。
/// @note RT の新しい効果 (影・AO・GI) は、効果を実装する段で値と書き手を足す (今の挙動で取れる値だけを置く)。
enum class SpecularProvider : uint8_t {
    RASTER,     ///< 画面空間反射 (SSR、計画されたとき)・反射プローブ・IBL。
    RAY_TRACED, ///< レイ反射 (Hybrid)。記録に失敗したフレームは後段が RASTER と同じ経路へ戻す。
};

/// @brief 画面空間の遮蔽 (AO) を担う経路。ビューを組む側 (PrepareScreenSpaceViewEffects) が 1 回だけ決める。
enum class AoProvider : uint8_t {
    NONE, ///< AO を使わない。
    SSAO, ///< SSAO (設定・シェーダー・GBuffer の深度がそろったとき)。
    GTAO, ///< GTAO (GTAO が有効で SSAO が無効な設定。RenderSettings::IsGtaoActive と同じ)。
};

/// @see Docs/design/graphics-library.md
struct RenderScreenSpaceState {
    /// @note 当該ビューで入力パスと消費先を登録できる。出力を参照する際は記録結果を確認する。
    bool ssrPassPlanned = false; ///< SSR の入出力を当該ビューで登録できるかどうか。
    /// @note 反射の解決を画面空間以外の経路 (拡張が足すパス) が担う Lit Deferred。拡張側の縮退・記録失敗でも全 HDR 補間へ戻さない。
    /// @note IRenderExtension::PlanView が書く。拡張を登録しなければ常に false。
    bool externalReflectionResolvePlanned = false; ///< 当該ビューで、反射の解決を画面空間以外の経路が担う計画かどうか。
    /// @note SSR の計算と HDR への合成を、描画キューとは別の「キュー内の記録」へまとめて入れてよいか。SSRPass の Setup (申告の形)・SSRResolvePass の IsEnabled・SSRPass の Run が読む。
    /// @note 判定 (bindless の有無・外部反射・TAA・パスの上書き・起動時の切り替え) は ResolveSsrQueueComposite (ViewBuildPlanning.cpp) に 1 つだけ置き、ビューを組む側 (BuildViewPipeline → PlanWaterAndScreenSpace) が ssrPassPlanned と同じ時に書く。
    bool ssrQueueComposite = false; ///< SSR の計算と合成を 1 つの記録にまとめる構成かどうか。false なら SSRResolvePass が別に合成する。
    /// @note RAY_TRACED はレイ反射を記録できる、実行可能なフレームだけ。材質・形状の被覆不足では RASTER。
    /// @note IRenderExtension::PlanView (と、反射・パストレースの準備が取り下げるとき) だけが書く。拡張を登録しなければ常に RASTER。
    SpecularProvider specularProvider = SpecularProvider::RASTER; ///< 当該ビューで鏡面の間接光を担う経路。
    /// @note Graph は filtered/RAW の両方を申告し、再構成の記録失敗時も同フレーム RAW だけを読む。
    bool externalReflectionReconstructionPrepared = false; ///< 外部の反射の再構成と、失敗時に読む同フレームの生出力を申告済みかどうか。
    /// @note SSAO・GTAO パスの IsEnabled とディファード照明・前方描画の AO の読みが読む。ビューを組む側 (PrepareScreenSpaceViewEffects) だけが書く。
    /// @note 設定の判定は PostProcessSettings を読むため、Plan に置ける値へここで落とす。値だけの部品なので計画の省略 (RenderPassWith の Plan) に置ける。
    AoProvider aoProvider = AoProvider::NONE; ///< このビューの描画で画面空間 AO を担う経路。
    /// @note ParticleReactive パスの IsEnabled が読む。ビューを組む側 (PrepareScreenSpaceViewEffects) だけが書く。
    /// @note 判定 (RenderSettings::IsTaaActive) は taa・postProcess・graph の 3 つの節を読むため、Plan に置ける値へここで落とす。
    bool taaActive = false; ///< 設定上 TAA を使うかどうか (RenderSettings::IsTaaActive と同じ。判定式はそちらに 1 つだけ置く)。
    /// @note GBuffer の深度が「この時点で書き終わっている」か。ビューを組む側 (PrepareScreenSpaceViewEffects) だけが書く。
    /// @note Deferred では常に true、Forward では GBuffer プリパスを走らせたときだけ true。
    /// @note isDeferred (RenderViewLayout) は「不透明を GBuffer でライティングするか」でこちらとは別。同一視すると
    /// @note 接触影が hdrRT のまだ書かれていない深度を読む。
    bool gbufferDepthReady = false; ///< この時点で GBuffer の深度書き込みが完了しているかどうか。
    /// @note GBuffer に入らない不透明物 (クリアコート・独自シェーダー) を照明より先に描き、GBuffer と合わせた深度を resname::OPAQUE_DEPTH へ写す構成か。
    /// @note 接触影・照明・屈折はこの深度を読む。GBuffer の深度だけでは、手前の Forward の物を通り抜けて奥の物が写る。
    /// @note ビューを組む側 (BuildViewPipeline → PlanWaterAndScreenSpace) だけが書く。パスの並び (BuildGeometryPipeline) と同じ条件で決める。
    /// @note SSR を反射の解決より先に走らせる構成 (IsScreenFirstReflectionPlanned) では、従来どおり照明の後に描くので false。
    bool forwardOpaqueFirst = false; ///< Forward の不透明物を照明より先に描き、OPAQUE_DEPTH を用意する構成かどうか。
    /// @note 前方描画のマテリアルへ渡す画面空間の遮蔽。無効ハンドルなら束縛しない。
    /// @note AO は GTAO / SSAO のうち実際に走った方が入る (シェーダーからは区別しない)。
    renderer::ResourceHandle<renderer::TextureTag> screenAoTexture; ///< 前方描画に渡す SSAO または GTAO の出力。無効なら束縛しない。
    renderer::ResourceHandle<renderer::TextureTag> screenContactShadowTexture; ///< 前方描画に渡す画面空間接触影。無効なら束縛しない。
    /// @note AO・接触影の実体はレンダーグラフの一時資源で、計画のあとで決まる。計画の前は「どの論理名を渡すか」だけを持ち、計画のあとに上の 2 つへ引き当てる。
    std::optional<GraphTextureId> screenAoResource; ///< 前方描画へ渡す AO の資源 (resname::GTAO_RESULT か SSAO)。無ければ渡さない。
    std::optional<GraphTextureId> screenContactShadowResource; ///< 前方描画へ渡す接触影の資源 (resname::CONTACT_SHADOW_RESULT)。無ければ渡さない。
    /// @note 生きた SSR 資源と pass override を確認した当該ビューの graph 宣言条件。
    [[nodiscard]] bool IsScreenFirstReflectionPlanned() const { return externalReflectionResolvePlanned && ssrPassPlanned; }
};

/// @brief 選択の輪郭・オブジェクトマスクを描くかどうかの、ビュー単位の状態。
/// @note RenderViewInputs が束ねる基底型の 1 つ。ビューを組む側 (PrepareScreenSpaceViewEffects) だけが書く。
/// @note 値だけの部品なので、選択やオブジェクトマスクのパスの Plan (計画の省略) に置ける。
/// @see Docs/design/graphics-library.md
struct RenderSelectionState {
    bool selectionOutlineEnabled = false; ///< エディター等の選択輪郭を描くビューかどうか。
    /// @note 今フレームに 1 件でも生きた輪郭要求があるか (RenderSettings::selection.objectMaskRequests)。
    bool objectMaskEnabled = false; ///< アクティブなオブジェクト輪郭要求があるかどうか。
};

/// @brief 水面受光・水面界面マスクのビュー単位の計画。
/// @note RenderViewInputs が束ねる基底型の 1 つ。ビューを組む側 (PrepareWaterMediumResources) だけが書く。
/// @note Execute 中の失敗と水中散乱の記録結果は、ブラックボード (WaterBlackboardKeys.hpp) が持つ。
/// @see Docs/design/graphics-library.md
struct RenderWaterState {
    /// @note このフレームの水面受光処理は、ビュー固有の媒質テーブルとワールド XZ アトラスを参照できる。
    bool waterMediumPlanned = false; ///< 当該ビューで水域の媒質テーブルと世界 XZ アトラスを参照できる見込みかどうか。
    /// @note 水面界面マスクが有効になるのは、グラフパスが現在のビューの出力を書いた後。
    bool waterInterfacePlanned = false; ///< 当該ビューの水面界面マスクを生成する見込みかどうか。
    /// @note 0 の場合はすべての画素を厳密な経路で処理する。
    std::array<uint32_t, 8> waterOpticalDryTiles{}; ///< 光学処理を省略できる水域外タイルのビット集合。すべて 0 なら省略しない。
    /// @note 可視の水域が固定のアトラス画素予算を共有する場合、品質を下げる。
    bool waterMediumQualityLimited = false; ///< 水域に割り当てたアトラス画素予算で品質を抑えたかどうか。
};

/// @brief 繊維 (毛・草) を描く見込みのビュー単位の計画。
/// @note RenderViewInputs が束ねる基底型の 1 つ。ビューを組む側 (BuildViewPipeline) だけが書く。
/// @note FiberRenderPass の IsEnabled が読む。シーンの入力 (shared_ptr) を計画から読まずに済むよう、組み立て時に 1 回だけ数える。
struct RenderFiberState {
    bool fibersPresent = false; ///< 当該ビューのシーン入力に、描く繊維が 1 つ以上あるかどうか。
};

/// @note 色パスで実際に描いた粒子のバインディングを、同じビューの後続パスに渡す。
struct ParticleViewDraws {
    struct Bindings {
        ResourceHandle<ConstantBufferTag> renderCB; ///< 色パスの描画定数を後続パスで再利用する非所有ハンドル。
        ResourceHandle<TextureTag> texture;  ///< 公開したテクスチャ。
        ResourceHandle<TextureTag> motionVectorTexture; ///< 後続パスで同じフリップブック補間を評価する速度テクスチャ。
    };
    struct Billboard {
        Bindings bindings; ///< 色パスで粒子に使った定数とテクスチャの組。
        ResourceHandle<BufferTag> vertexBuffer; ///< 既存頂点入力が必要な経路で生成した四隅のデータ。
        ResourceHandle<StructuredBufferTag> instances; ///< GPU で展開する場合の 1 枚 1 レコードの非所有ハンドル。
        int quadCount = 0; ///< 有効なバッファから実際に描画した四角形の数。
    };
    struct Gpu {
        Bindings bindings; ///< 色パスで粒子に使った定数とテクスチャの組。
        ResourceHandle<StructuredBufferTag> particleBuffer; ///< 色パスが参照した GPU 粒子状態のバッファ。
        ResourceHandle<StructuredBufferTag> sortBuffer; ///< 色パスでの GPU 粒子の並べ替え結果。
        int drawCount = 0; ///< 色パスで描画した GPU 粒子の数。
    };
    std::vector<Billboard> billboards; ///< 色パスで描画した CPU ビルボードの記録列。
    std::vector<Gpu> gpu; ///< 色パスで描画した GPU 粒子エミッターの記録列。
    std::weak_ptr<const RenderInputs> snapshot; ///< 色パスで用いたシーンの同一性を確認する弱参照。
    uint64_t frame = 0; ///< 描画の記録元の資源フレーム番号。
    ResourceEpoch resourceEpoch; ///< 記録元の資源管理器の世代。
};

}
