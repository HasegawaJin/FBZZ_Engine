/// @file    EnvironmentResources.hpp
/// @brief   空連動 IBL のためにフレームをまたいで生存する GPU リソースと状態の入れ物。
/// @author  Hasegawa Jin
/// @date    2026-07-01

/// @note 「空 → 動的 IBL」の要石となる状態オブジェクト。空をキューブマップへ焼いた "SkyEnvCube" と、
/// @note それを畳み込んだ "SkyIrradiance"/"SkyPrefilter"、SkyLight として消費する方向光/色を保持する。
/// @note System にしない理由: XxxSystem はスケジューラが毎フレーム呼ぶステートレス関数で
/// @note フレームをまたぐ GPU リソースを持てないが、空連動 IBL はキャッシュと dirty 制御を
/// @note 要する永続状態のため、OcclusionCuller と同じく非 System ヘルパーとして持つ。
/// @see Docs/design/water-waves.md 空反射と雲の捕捉キャッシュ
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/Frame/View/Lighting/ProbeCaptureBudget.hpp>
#include <Graphics/Frame/View/Lighting/RenderEnvironment.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <atomic>
#include <cstdint>
#include <memory>

namespace fbzz::renderer {
class ResourceManager;

/// @brief 空の畳み込みの結果が記録済みかを、中断で未提出の命令が消えた場合と区別するための目印。
/// @note SkyLightingBakeResult::lifetime が弱参照で指す。畳み込みを記録する側が shared_ptr を命令の寿命に結び付ける。
struct SkyLightingBakeLifetime {};

/// @brief 描画スレッドが記録する空の畳み込みの結果 (拡散光と鏡面反射の組)。
/// @note 記録を依頼する側と公開する側が、完了フラグ越しに受け渡す。EnvironmentResources が shared_ptr で保持する。
struct SkyLightingBakeResult {
    ResourceHandle<TextureTag> irradiance; ///< 畳み込みで作った拡散光のキューブ。失敗時は無効。
    ResourceHandle<TextureTag> prefilter; ///< 畳み込みで作った鏡面反射のキューブ。失敗時は無効。
    std::atomic<bool> recorded{false}; ///< 両ハンドルを書き終えた描画スレッドが公開する完了フラグ。
    std::weak_ptr<const SkyLightingBakeLifetime> lifetime; ///< 中断で未提出の命令が消えたことを検出する。
};

class EnvironmentResources {
public:
    ProbeCaptureBudget probeCaptureBudget;  ///< プローブキャプチャの 1 フレームあたりの予算管理。
    /// @note SkySignature — 空の見た目を決めるパラメータの要約。
    /// @note 密度・照明設定は変更時、雲の時刻・位置は間引いて比較し、毎ビューの畳み込みを防ぐ。
    struct SkySignature {
        /// @note 太陽の進行方向 (正規化, 真下=正午相当)
        math::Vector3 sunDirection     = {0.0f, -1.0f, 0.0f};
        /// @note Rayleigh 散乱係数
        math::Vector3 rayleigh         = math::Vector3::ZERO;
        float         mieScattering    = 0.0f; ///< 大気中の粒子によるミー散乱の係数。
        float         skyScatterIntensity = 0.0f;  ///< 空の散乱光の強度。
        float         mieG             = 0.0f; ///< ミー散乱の方向性を指定する位相関数の g。
        float         planetRadius     = 0.0f; ///< 大気の計算で地表とする球の半径。
        float         atmosphereRadius = 0.0f; ///< 大気の外縁までを表す球の半径。
        math::Vector3 lightColor = math::Vector3::ONE;  ///< ライト色 (リニア RGB)。
        math::Vector3 ambientColor = math::Vector3::ZERO;  ///< 環境光の色 (リニア RGB)。
        float skyDimmer = 0.0f; ///< 環境マップに映る空の明るさに掛ける倍率。
        uint64_t shaderVersion = 0;  ///< シェーダーの版番号。変わるとキャプチャをやり直す。
        bool cloudEnabled = false;  ///< 雲を描くか。
        RenderCloudConstants cloud{};  ///< 雲の描画パラメーター。
        math::Vector3 capturePosition = math::Vector3::ZERO;  ///< キャプチャ位置 (ワールド空間 [m])。

        /// @note 大気・照明の設定を比較する。太陽方向は ConsumeDirty の角度閾値で間引く。
        FBZZ_GRAPHICS_API bool AtmosphereApproxEquals(const SkySignature& o, float eps = 1.0e-4f) const;
        /// @note 雲時刻だけを除き、主ビューと同じ密度・照明設定を比較する。
        FBZZ_GRAPHICS_API bool CloudApproxEquals(const SkySignature& o, float eps = 1.0e-4f) const;
    };

    /// @name ベイク結果ハンドル (空連動)
    /// @{
    /// @note 空なら未生成。SkyCapture / SkyLightBake パスが dirty 時に書き込む。
    renderer::ResourceHandle<renderer::TextureTag> skyEnvCube;    ///< "SkyEnvCube"   : 空を焼いた環境キューブマップ
    renderer::ResourceHandle<renderer::TextureTag> skyIrradiance; ///< "SkyIrradiance": 拡散 irradiance キューブマップ
    renderer::ResourceHandle<renderer::TextureTag> skyPrefilter;  ///< "SkyPrefilter" : 鏡面 prefiltered キューブマップ
    uint32_t prefilteredMipCount = 0;                             ///< prefilter の mip 数 (maxMipLevel = この値 - 1)
    /// @note 畳み込みに成功した時点で新しいテクスチャを公開する。公開済みテクスチャへの上書きは行わない。
    const renderer::ResourceManager* immutableIblOwner = nullptr; ///< 公開テクスチャの所有元。参照先の管理器を特定する。
    renderer::ResourceHandle<renderer::TextureTag> immutableIrradiance; ///< 最後に公開した拡散照明のキューブマップ。
    renderer::ResourceHandle<renderer::TextureTag> immutablePrefilter; ///< 最後に公開した鏡面照明用のフィルター済みキューブマップ。
    ResourceEpoch immutableIblEpoch; ///< 公開時の資源世代。管理器のリセットを検出する。
    std::shared_ptr<SkyLightingBakeResult> pendingSkyLighting; ///< 描画スレッドの記録完了を待つ拡散光と反射の組。
    ResourceHandle<TextureTag> retiredSkyIrradiance; ///< 次の空の畳み込みより前に退役させる拡散光。
    ResourceHandle<TextureTag> retiredSkyPrefilter; ///< 次の空の畳み込みより前に退役させる鏡面反射。

    /// @note SkyCapture が空を焼き直したフレームに true を立て、SkyLightBake が畳み込み後に false に戻す。
    /// @note SkyCapture と SkyLightBake は別パスのため、「今フレーム焼いたから畳み込みも要る」を橋渡しする。
    bool needsConvolution = false;
    /// @}

    /// @name SkyLight として消費する方向光 (昼夜で変化)
    /// @{
    math::Vector3 skyLightDirection = {0.0f, -1.0f, 0.0f}; ///< 太陽光の進行方向
    math::Vector3 skyLightColor     = math::Vector3::ONE;  ///< 太陽光の色 × 強度

    /// @note ConsumeDirty — 空が意味のある変化をし、かつ最低ベイク間隔を満たしたら true を返す。
    /// @note 「dirty を消費する」セマンティクス: true を返したフレームで呼び出し側がベイクを実行する。
    /// @note 太陽方向は角度閾値 (約1.5°) で、時間全体は最低間隔 (約33ms) で間引き、時間帯アニメ中も
    /// @note 雲だけの変化は 0.5 秒で間引き、捕捉位置は前回から 50 m 以上離れた場合だけ変える。
    /// @param[in] currentTimeSeconds 単調な実時間の経過秒。停止中の編集とカメラ移動も更新できること。
    /// @param[in] frameStamp ResourceManager の描画フレーム。0 はフレーム単位の抑制を行わない。
    /// @param[in] animateCloudSettings 再生中の雲設定の連続変化を太陽・大気と同じ間隔でまとめる。
    /// @note 全ビューで環境 1 個を共有し、雲の時間・捕捉位置だけの更新は最大 2 Hz、同一フレームは一度まで。
    FBZZ_GRAPHICS_API bool ConsumeDirty(const SkySignature& current, float currentTimeSeconds,
        uint64_t frameStamp = 0, bool animateCloudSettings = false);

    /// @note 解像度変更・テクスチャ破棄後に次の描画フレームで必ず再捕捉する。
    void MarkDirty() { m_forceDirty = true; }

    /// @note HasBakedTextures — IBL 消費側が空連動テクスチャを束縛できる状態か。
    bool HasBakedTextures() const { return skyIrradiance.IsValid() && skyPrefilter.IsValid(); }
    /// @}

private:
    SkySignature m_lastSignature;  ///< 前回キャプチャ時の空の署名。変化の検出に使う。
    float        m_lastBakeTime = 0.0f;  ///< 最後に true を返した (= ベイクした) 時刻(秒)。最低間隔スロットル用
    bool         m_hasSignature = false; ///< 初回ベイク前は signature 未確定
    bool         m_forceDirty   = true;  ///< 初回は必ずベイクする
    uint64_t     m_lastCaptureFrame = 0;  ///< 最後にキャプチャしたフレーム番号。
};

} // namespace fbzz::renderer
