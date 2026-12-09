/// @file    VfxPassHandles.hpp
/// @brief   パーティクル・トレイル・メッシュトレイル・デカールに使う資源のハンドルと、ビューが持つ作業 RT。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/SizedRenderTarget.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief パーティクル・トレイル・メッシュトレイル・デカールに使う資源のハンドルと、ビューが持つ作業 RT。
/// @note RenderPassHandles が 1 ビュー分に束ねる機能別資源の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct VfxPassHandles {
    /// @note 可視サーフェスのレイヤー番号 + 1 を持つ受信バッファ。レイヤーフィルタを持つ
    /// @note デカールが 1 つでもある フレームだけ描く。
    renderer::ResourceHandle<renderer::RenderTargetTag>   decalMaskRT; ///< デカールを受ける面のマスク生成に使う描画ターゲットのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         decalShader; ///< デカールの投影に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         decalMaskShader; ///< デカールを受ける面のマスク生成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         decalMaskSkinnedShader; ///< スキニングした面のデカール受け取りマスク生成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  decalPSO; ///< デカールの投影に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  decalMaskPSO; ///< デカールを受ける面のマスク生成に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> decalCB; ///< デカールの投影に使う定数バッファのハンドル。
    /// @note 組み込みシェーダー用の b2。.mat を持つデカールは Material 側の cbuffer を使う。
    renderer::ResourceHandle<renderer::ConstantBufferTag> decalMaterialCB; ///< デカール材質の色・法線の適用に使う定数バッファのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> decalReceiverCB; ///< デカールを受ける面の条件の指定に使う定数バッファのハンドル。

    /// @note パーティクル / コースティクスの作業 RT (ビュー単位)
    /// @note particleSceneColorRT は歪みパーティクルが屈折する «背景の退避»、
    /// @note particleOverdrawRT は重なり枚数の計数先、causticsDepthRT は深度のコピー。
    /// @note 3 つとも水面と同じ理由でビューが持つ。static のままだと SceneView と GameView が
    /// @note 1 枚を取り合い、寸法の違うフレームごとに作り直しが走る。
    renderer::SizedRenderTarget* particleSceneColorRT = nullptr; ///< 粒子の屈折で参照するシーン色の保持に使う描画ターゲットとその寸法への非所有参照。
    renderer::SizedRenderTarget* particleOverdrawRT   = nullptr; ///< 粒子の重なりの診断表示に使う描画ターゲットとその寸法への非所有参照。
    /// @note TAA の反応マスク。ParticleReactive パスが書き、TAA が t9 で読む。書いたフレームだけ valid。
    renderer::SizedRenderTarget* particleReactiveRT   = nullptr; ///< 粒子が時間方向の合成に与える影響の記録に使う描画ターゲットとその寸法への非所有参照。
    /// @note マスクを描けたかどうかはパス間の値なので、ブラックボード (ParticleBlackboardKeys.hpp の PARTICLE_REACTIVE_VALID) が持つ。
    renderer::ResourceHandle<renderer::ShaderTag>         particleShader; ///< 粒子の描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  particlePSO; ///< 粒子の描画に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  particleAlphaPSO; ///< アルファ合成による粒子描画に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  particlePremultipliedPSO; ///< 乗算済みアルファでの粒子描画に使うパイプライン状態のハンドル。
    /// @note 頂点バッファは共有しない。エミッターごとに DynamicVertexBufferPool から借りる
    /// @note (共有 1 本だと DX12 で 2 個目以降の Update が 1 個目の Draw を壊す)。
    /// @note インデックスは全エミッター共通のクワッド列で、生成後は書き換えないので共有してよい。
    renderer::ResourceHandle<renderer::BufferTag>         particleIB;
    /// @note GPU パーティクル
    renderer::ResourceHandle<renderer::ShaderTag>         particleGpuSimCS;   ///< CS: シミュレーション+スポーン
    /// @note GPU ソート 3 段。半透明を大量に出すとき、描画順をカメラ距離で並べ替えるために使う。
    /// @note .cs.hlsl はエントリ 1 本なので、キー生成 / グローバル段 / LDS 段で 3 本に分かれる。
    renderer::ResourceHandle<renderer::ShaderTag>         particleGpuSortKeysCS; ///< GPU 粒子の並べ替えキーの生成に使うコンピュートシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         particleGpuSortStepCS; ///< GPU 粒子の並べ替えの各段に使うコンピュートシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         particleGpuSortLocalCS; ///< グループ内での GPU 粒子の並べ替えに使うコンピュートシェーダーのハンドル。
    /// @note メッシュパーティクルのインスタンス描画 (VS が SV_InstanceID で粒子を引く)。
    renderer::ResourceHandle<renderer::ShaderTag>         particleGpuMeshShader; ///< GPU 粒子のメッシュ描画に使うシェーダーのハンドル。
    /// @note 自己影: 光源から見た密度を積む専用 RT / シェーダー / 光源行列を入れた frame CB。
    /// @note 頂点展開ロジックを Particle.hlsl と共有するため b0 の view/viewProjection だけを
    /// @note 光源のものへ差し替える。h.frameCB を書き換えると後続パスへ漏れるため別 CB を持つ。
    renderer::ResourceHandle<renderer::RenderTargetTag>   particleSelfShadowRT; ///< 粒子同士による自己影の生成に使う描画ターゲットのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         particleSelfShadowShader; ///< 粒子同士による自己影の生成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> particleSelfShadowFrameCB; ///< 粒子自己影の投影情報の転送に使う定数バッファのハンドル。
    /// @note 自己影の密度バッファ 1 辺の解像度 [px]。
    /// @note 拾うのは「煙の内部で光がどれだけ減るか」という低周波の情報で輪郭の鮮鋭さは
    /// @note 要らないため、シャドウマップより粗くしてフィルレートを抑える。
    static constexpr std::uint32_t kSelfShadowResolution = 512u;
    /// @note VS+PS: billboard 描画。合成モードは PSO 側だけで切り替えるためシェーダーは 1 本。
    renderer::ResourceHandle<renderer::ShaderTag>         particleGpuShader; ///< GPU 粒子の描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  particleGpuPSO; ///< GPU 粒子の描画に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  particleGpuAlphaPSO; ///< GPU 粒子のアルファ合成に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  particleGpuPremultipliedPSO; ///< 乗算済みアルファでの GPU 粒子描画に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         trailShader; ///< 連続する点列からなる軌跡の描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  trailPSO; ///< 連続する点列からなる軌跡の描画に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         meshTrailShader; ///< メッシュを用いた軌跡の描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         skinnedMeshTrailShader; ///< スキニングしたメッシュ軌跡の描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  meshTrailPSO; ///< メッシュを用いた軌跡の描画に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  meshTrailDoubleSidedPSO; ///< 両面を表示するメッシュ軌跡の描画に使うパイプライン状態のハンドル。
};

}
