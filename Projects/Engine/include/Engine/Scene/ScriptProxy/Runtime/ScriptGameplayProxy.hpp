/// @file    ScriptGameplayProxy.hpp
/// @brief   汎用 Component の native 操作をまとめ、検証済み managed dispatcher から再利用する。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#pragma once
#include <Engine/Api.hpp>

#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstddef>
#include <span>
#include <string_view>

namespace fbzz::scene {

class Script;

/// @brief 汎用 Component の native 操作をまとめ、検証済み managed dispatcher から再利用する。
struct ScriptGameplayProxy {
    /// @brief 実行スコープを照合する Script を指定して作る。
    /// @param[in] owner 呼び出し元の Script。
    explicit ScriptGameplayProxy(Script* owner) : script(owner) {}
    Script* script = nullptr; ///< ゲーム実行操作で実行スコープを照合する、非所有の Script 参照。

    /// @brief スプライトのアセットを設定する。
    /// @param[in] assetPath アセットのパス。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetSprite(std::string_view assetPath) const;

    /// @name ライン描画
    /// @note managed facade は実 row の寿命と scope を dispatcher で検証し、native 操作を呼ぶ。
    /// @note PresentationSystem が全入力 snapshot を比較するため、呼び出し側で cache を無効化しない。2 点未満では描画しない。
    /// @{
    /// @brief 2 点だけの線を張る。
    /// @param[in] worldSpace true なら引数と幅を world の m として扱う。false は local の m。
    FBZZ_ENGINE_API bool SetLine(const math::Vector3& start,
                 const math::Vector3& end,
                 bool worldSpace = true) const;
    /// @brief 数値点を更新する。0 点または 1 点なら非表示にし、2 点以上なら選択中の入力元を置き換える。
    /// @note 書き込み時は INLINE+LIVE を選び、非アクティブな参照先のバインドとベイクのメタデータを保持する。
    FBZZ_ENGINE_API bool SetLinePoints(std::span<const math::Vector3> points, bool worldSpace = true) const;
    /// @brief 始点側と終点側の色 (RGBA)。異極を結ぶ線を赤→青にする、といった用途。
    FBZZ_ENGINE_API bool SetLineColors(const math::Vector4& startColor, const math::Vector4& endColor) const;
    /// @brief 線の始点側と終点側の幅を設定する。
    /// @param[in] startWidth 始点側の幅 [m]。
    /// @param[in] endWidth 終点側の幅 [m]。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetLineWidth(float startWidth, float endWidth) const;
    /// @}

    /// @brief スプラインに沿った移動を再生する。
    /// @param[in] restart true なら先頭から再生し直す。
    /// @return 操作できたら true。
    FBZZ_ENGINE_API bool PlaySpline(bool restart = false) const;
    /// @brief スプラインに沿った移動を一時停止する。
    /// @return 操作できたら true。
    FBZZ_ENGINE_API bool PauseSpline() const;
    /// @brief スプライン上の位置を設定する。
    /// @param[in] normalizedPosition 0〜1 に正規化した位置。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetSplinePosition(float normalizedPosition) const;
    /// @brief カメラの揺れを開始する。
    /// @param[in] amplitude 揺れの大きさ。
    /// @param[in] duration 揺れる時間 [s]。
    /// @param[in] seed 揺れのシード。
    /// @return 開始できたら true。
    FBZZ_ENGINE_API bool StartCameraShake(float amplitude, float duration, int seed = 1) const;
    /// @brief 仮想カメラの優先度を設定する。
    /// @param[in] priority 優先度。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetVirtualCameraPriority(int priority) const;
    /// @brief オーディオミキサーのバスへの送り量を設定する。
    /// @param[in] busName バス名。
    /// @param[in] level 送り量。
    /// @return 設定できたら true。
    FBZZ_ENGINE_API bool SetAudioMixerSend(std::string_view busName, float level) const;
};

}
