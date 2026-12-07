/// @file    RenderFeatureState.hpp
/// @brief   機能別のビュー単位の実行状態 (画面空間・レイトレ・水・スキニング・粒子)。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Renderer/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/Renderer/Geometry/SurfacePatchLod.hpp>
#include <Graphics/Renderer/Resources/ResourceEpoch.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <Graphics/Effects/Animation/RenderSkinningInput.hpp>
#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace fbzz::renderer {

/// @brief SSR・速度バッファ・ハイブリッド反射のビュー単位の実行状態。
/// @note RenderPassContext が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderScreenSpaceState {
    /// @note 当該ビューで入力パスと消費先を登録できる。出力を参照する際は記録結果を確認する。
    bool ssrPassPlanned = false; ///< SSR の入出力を当該ビューで登録できるかどうか。
    /// @note 同期 TryDispatch が当該ビューの SSRResult への記録を受理した場合だけ true。
    bool ssrDispatchRecorded = false; ///< 当該ビューの SSR 出力への GPU 記録が受理されたかどうか。
    /// @note 当該ビューの SSR を参照して HDR への描画を Submit した。TAA はこの状態で照明履歴を照合する。
    bool ssrContributionSubmitted = false; ///< SSR を読んで HDR へ反映する描画を提出したかどうか。
    /// @note 当該ビューの Velocity がクリア・更新済みの場合だけ消費側へ公開する。
    bool velocityWritten = false; ///< 今回のビューで速度バッファを消去・更新し、後続パスから読めるかどうか。
    /// @note HYBRID を要求した Lit Deferred の反射 resolver。RT 縮退・記録失敗でも全 HDR 補間へ戻さない。
    bool hybridReflectionResolveActive = false; ///< 当該ビューでハイブリッド反射の合成パスを有効にしたかどうか。
    /// @note SSR の照明入力を作る間だけ true。RT と SSR の差し替え前の baseline を描く。
    bool hybridReflectionSourcePass = false; ///< SSR に渡す反射合成前の照明入力を描画中かどうか。
    /// @note 生きた SSR 資源と pass override を確認した当該ビューの graph 宣言条件。
    [[nodiscard]] bool IsHybridSsrPlanned() const { return hybridReflectionResolveActive && ssrPassPlanned; }
};

/// @brief レイ反射・参照パストレーシングのビュー単位の実行状態。
/// @note RenderPassContext が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderRayTracingState {
    /// @note 当該ビューで RayReflection が実行可能なフレームだけ有効。材質・形状の被覆不足では false。
    bool rayReflectionPassActive = false; ///< 当該ビューで材質・形状がそろい、レイ反射を記録できるかどうか。
    /// @note Graph は filtered/RAW の両方を申告し、再構成の記録失敗時も同フレーム RAW だけを読む。
    bool rayReflectionReconstructionPrepared = false; ///< レイ反射の再構成と、失敗時に読む同フレームの生出力を申告済みかどうか。
    /// @note Reference Path の照明・深度がこのビューで有効な場合のみ true。
    bool rayPathPassActive = false; ///< 参照パストレーシングに必要な照明と深度が当該ビューで有効かどうか。
    /// @note dispatch 失敗でも専用 Path 表示では Raster の履歴・画面空間効果を束縛しない。
    bool rayPathViewActive = false; ///< ラスター履歴と画面空間効果を束縛しない専用パス表示かどうか。
    /// @note hit の照明へ未対応の天候・空間プローブが有効な場合は false。
    bool rayHitLightingSupported = true; ///< ビューの天候・プローブをレイ交差点の照明で扱えるかどうか。
    /// @note Reference は経路を自ら積分するため、Raster 用プローブの準備状態では縮退しない。
    bool rayPathLightingSupported = true; ///< ラスター用プローブとは独立した参照パスの照明条件を満たすかどうか。
};

/// @brief 水面受光・水中散乱・水面界面マスクのビュー単位の実行状態。
/// @note RenderPassContext が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderWaterState {
    /// @note 水中の散乱だけCompositeへ遅延合成する。今フレームの記録成功をビュー単位で保持する。
    bool underwaterLightPassActive = false; ///< 水中散乱の Composite への遅延合成を有効化できたかどうか。
    /// @note このフレームの水面受光処理は、ビュー固有の媒質テーブルとワールド XZ アトラスを参照できる。
    bool waterMediumPassActive = false; ///< 当該ビューで水域の媒質テーブルと世界 XZ アトラスを参照できるかどうか。
    /// @note 水面界面マスクが有効になるのは、グラフパスが現在のビューの出力を書いた後。
    bool waterInterfacePassActive = false; ///< 当該ビューの水面界面マスクが生成済みかどうか。
    /// @note 0 の場合はすべての画素を厳密な経路で処理する。
    std::array<uint32_t, 8> waterOpticalDryTiles{}; ///< 光学処理を省略できる水域外タイルのビット集合。すべて 0 なら省略しない。
    /// @note 可視の水域が固定のアトラス画素予算を共有する場合、品質を下げる。
    bool waterMediumQualityLimited = false; ///< 水域に割り当てたアトラス画素予算で品質を抑えたかどうか。
};

/// @brief このコンテキストでのスキニングの処理済み状態とバッチの記録結果。
/// @note RenderPassContext が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderSkinningState {
    bool skinningExecuted = false; ///< このコンテキストでスキニングパスを処理済みかどうか。
    /// @note 明示的に有効化したワーカーは値だけを返す。実行記録はネイティブポインターや生成側の入力を借用しない。
    RenderSkinningBatchReceipt skinningBatchReceipt; ///< 借用ネイティブ資源を持たない、スキニングバッチの記録結果。
};

/// @note 色パスで実際に描いた粒子のバインディングを、同じビューの後続パスに渡す。
struct ParticleViewDraws {
    struct Bindings {
        ResourceHandle<ConstantBufferTag> renderCB; ///< 色パスの描画定数を後続パスで再利用する非所有ハンドル。
        ResourceHandle<TextureTag> texture;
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

/// @brief 色パスの粒子描画を後続パスへ引き継ぐ記録。
/// @note RenderPassContext が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderParticleState {
    ParticleViewDraws particleDraws; ///< 色パスの粒子描画を後続パスへ引き継ぐ記録。
};

}
