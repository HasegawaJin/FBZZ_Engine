/// @file    RenderFeatureState.hpp
/// @brief   機能別のビュー単位の計画と状態 (画面空間・レイトレ・水・スキニング) と、粒子描画の記録の型。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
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
#include <vector>

namespace fbzz::renderer {

/// @brief SSR・ハイブリッド反射のビュー単位の計画。
/// @note RenderViewInputs が束ねる基底型の 1 つ。ビューを組む側だけが書き、Execute からは書かない。
/// @note SSR の記録結果・SSR の寄与・速度バッファの更新結果は Execute の結果なので、ブラックボード (ScreenSpaceBlackboardKeys.hpp) が持つ。
/// @see Docs/design/graphics-library.md
struct RenderScreenSpaceState {
    /// @note 当該ビューで入力パスと消費先を登録できる。出力を参照する際は記録結果を確認する。
    bool ssrPassPlanned = false; ///< SSR の入出力を当該ビューで登録できるかどうか。
    /// @note 反射の解決を画面空間以外の経路 (拡張が足すパス) が担う Lit Deferred。拡張側の縮退・記録失敗でも全 HDR 補間へ戻さない。
    /// @note IRenderExtension::PlanView が書く。拡張を登録しなければ常に false。
    bool externalReflectionResolvePlanned = false; ///< 当該ビューで、反射の解決を画面空間以外の経路が担う計画かどうか。
    /// @note 反射を外部の経路 (拡張が足すパス。現状はレイトレーシング) が記録できる、実行可能なフレームだけ有効。材質・形状の被覆不足では false。
    /// @note IRenderExtension::PlanView が書く。拡張を登録しなければ常に false。
    bool externalReflectionPlanned = false; ///< 当該ビューで外部の経路が反射を記録できる見込みかどうか。
    /// @note Graph は filtered/RAW の両方を申告し、再構成の記録失敗時も同フレーム RAW だけを読む。
    bool externalReflectionReconstructionPrepared = false; ///< 外部の反射の再構成と、失敗時に読む同フレームの生出力を申告済みかどうか。
    /// @note SSAO パスの IsEnabled が読む。ビューを組む側 (PrepareScreenSpaceViewEffects) だけが書く。
    /// @note 値だけの部品 (RenderViewLayout のようにジッターやポインターを含まない) なので、計画の省略 (RenderPassWith の Plan) に置ける。
    bool ssaoEnabled = false; ///< このビューの描画で画面空間 AO が有効かどうか (設定・シェーダー・作業 RT がそろった場合だけ true)。
    /// @note GTAO パスの IsEnabled が読む。ビューを組む側 (PrepareScreenSpaceViewEffects) だけが書く。
    /// @note 設定の判定 (GTAO が有効で、SSAO が無効) は PostProcessSettings を読むため、Plan に置ける値へここで落とす。
    bool gtaoActive = false; ///< 設定上 GTAO を使うかどうか (RenderSettings::IsGtaoActive と同じ)。
    /// @note 生きた SSR 資源と pass override を確認した当該ビューの graph 宣言条件。
    [[nodiscard]] bool IsScreenFirstReflectionPlanned() const { return externalReflectionResolvePlanned && ssrPassPlanned; }
};

/// @brief レイ反射・参照パストレーシングのビュー単位の計画。
/// @note RenderViewInputs が束ねる基底型の 1 つ。ビューを組む側だけが書き、Execute からは書かない。
/// @note ディスパッチの成否は Execute の結果なので、ブラックボード (RayTracingBlackboardKeys.hpp) が持つ。
/// @note 通常経路 (合成・ライティング) が読む計画値は RT の名前を持たない中立名で、RenderScreenSpaceState (externalReflectionPlanned など) と RenderViewLayout (dedicatedViewActive) にある。
/// @see Docs/design/graphics-library.md
struct RenderRayTracingState {
    /// @note Reference Path の照明・深度がこのビューで有効な場合のみ true。
    bool rayPathPlanned = false; ///< 参照パストレーシングに必要な照明と深度が当該ビューで有効な見込みかどうか。
    /// @note hit の照明へ未対応の天候・空間プローブが有効な場合は false。
    bool rayHitLightingSupported = true; ///< ビューの天候・プローブをレイ交差点の照明で扱えるかどうか。
    /// @note Reference は経路を自ら積分するため、Raster 用プローブの準備状態では縮退しない。
    bool rayPathLightingSupported = true; ///< ラスター用プローブとは独立した参照パスの照明条件を満たすかどうか。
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
