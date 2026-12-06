/// @file    SceneRenderState.hpp
/// @brief   Scene が保持する描画側へ渡す実行時状態 (後処理の上書き・追加パス・診断描画・静的な影の変更番号)。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note Scene のエンティティ保存領域から分け、Scene.hpp が Graphics の RenderSettings を読み込まずに済むようにする。
/// @note ここにある状態はすべて実行時専用で、保存・Prefab・個体複製の対象外。SceneSerializer は読み書きしない。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/Rendering/ScriptDebugDraw.hpp>
#include <Engine/Scene/Rendering/UserRenderPass.hpp>
#include <Graphics/Renderer/View/RenderSettings.hpp>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace fbzz::scene {

/// @brief Scene 1 つぶんの描画向け実行時状態。Scene が std::unique_ptr で所有し、Scene::RenderState() から借用する。
/// @note 生成時はすべて空で、静的な影の変更番号は 0 から始まる。個体の複製・コピーはこの状態へ触れない。
/// @note Clear() は上書き・パス・コマンドと最終 Tick フレームを捨て、静的な影の変更番号は単調に保つ。
/// @note Scene の移動代入は TransferRuntimeStateFrom() で後処理の上書き・パス・コマンド・最終 Tick フレームだけを引き継ぐ。
///   カスタム後処理の上書きと静的な影の変更番号は従来どおり引き継がず、実体の unique_ptr も交換しないので移動後に null にならない。
class SceneRenderState {
public:
    SceneRenderState() = default;
    SceneRenderState(const SceneRenderState&) = delete;
    SceneRenderState& operator=(const SceneRenderState&) = delete;
    SceneRenderState(SceneRenderState&&) = delete;
    SceneRenderState& operator=(SceneRenderState&&) = delete;

    /// @brief 実行時の描画状態を空へ戻す。静的な影の変更番号は戻さない。
    FBZZ_ENGINE_API void Clear();

    /// @brief 別の SceneRenderState から、Scene の移動で引き継ぐ状態だけを移す。
    /// @pre this と other が別の実体であること。呼出し側 (Scene の移動代入) が this を Clear した後に呼ぶ。
    /// @note カスタム後処理の上書きと静的な影の変更番号は移さない。移動元の後始末は呼出し側が Clear() で行う。
    FBZZ_ENGINE_API void TransferRuntimeStateFrom(SceneRenderState& other) noexcept;

    /// @brief Script が一時的に適用する後処理の上書き。未適用なら TryGet は null を返す。
    FBZZ_ENGINE_API renderer::PostProcessSettings& GetRuntimePostProcessSettings();
    FBZZ_ENGINE_API const renderer::PostProcessSettings* TryGetRuntimePostProcessSettings() const;
    FBZZ_ENGINE_API void SetRuntimePostProcessSettings(const renderer::PostProcessSettings& settings);
    FBZZ_ENGINE_API void ClearRuntimePostProcessSettings();

    /// @brief シーン内の同名カスタムポストプロセスに適用する、スロット単位の上書きを更新する。
    /// @param[in] effectName プロファイルなどに設定した効果名。大文字・小文字を区別する。
    /// @param[in] parameterIndex シェーダーに渡すパラメーター配列の添字 (0〜7)。
    /// @param[in] value 上書きする有限値。未指定なら対象スロットの上書きを解除する。
    /// @return 空の名前、範囲外の添字、非有限値の場合は false を返し、状態を保持する。
    [[nodiscard]] FBZZ_ENGINE_API bool SetRuntimeCustomPostProcessParameter(
        const std::string& effectName, size_t parameterIndex, std::optional<float> value);

    /// @brief ビューのボリュームを合成した後で、同名効果の指定スロットに上書きを適用する。
    /// @param[in,out] settings 描画するビューが所有する設定。該当するスロットだけを更新する。
    FBZZ_ENGINE_API void ApplyRuntimeCustomPostProcessParameters(renderer::PostProcessSettings& settings) const;

    /// @brief Script から RenderGraph へ追加するパスを 1 フレーム分キューに積む。
    /// @note Script が RenderSystem 内部の登録順に直接依存せず、意図した挿入点だけを宣言できるようにする。
    FBZZ_ENGINE_API void QueueUserRenderPass(UserRenderPassDesc desc);
    FBZZ_ENGINE_API void ClearUserRenderPasses();
    FBZZ_ENGINE_API const std::vector<UserRenderPassDesc>& GetUserRenderPasses() const;

    /// @brief ScriptDebugProxy から来た描画要求を RenderSystem まで保持する。
    /// @note DebugDraw は BeginFrame/Flush の間でしか使えないため、OnUpdate から即時描画せずキューに積む。
    FBZZ_ENGINE_API void QueueScriptDebugDraw(ScriptDebugDrawCommand command);
    FBZZ_ENGINE_API void TickScriptDebugDrawCommands(float dt);
    FBZZ_ENGINE_API const std::vector<ScriptDebugDrawCommand>& GetScriptDebugDrawCommands() const;

    /// @note 個体の姿勢、表示状態、レイヤーなど、静的な影の境界の入力が変わると進む。Clear・移動では変えない。
    [[nodiscard]] uint64_t GetStaticShadowRevision() const { return m_staticShadowRevision.load(std::memory_order_relaxed); }
    void NotifyStaticShadowInputsChanged() { m_staticShadowRevision.fetch_add(1, std::memory_order_relaxed); }

private:
    using CustomPostProcessSlots =
        std::array<std::optional<float>, std::extent_v<decltype(renderer::CustomPostProcessSettings::parameters)>>;

    /// @brief runtime PostProcess は Script から一時的に上書きされる optional な状態。
    /// @note 値メンバにすると Clear 時の全体代入で std::vector を破棄/再構築し、レイアウト変更時のクラッシュ地点になりやすい。
    std::unique_ptr<renderer::PostProcessSettings> m_runtimePostProcessSettings; ///< Script が一時適用した描画後処理の設定。未適用なら null。
    std::map<std::string, CustomPostProcessSlots> m_runtimeCustomPostProcessParameters; ///< 効果名ごとの上書き値。空のスロットはプロファイルの値を使う。
    std::vector<UserRenderPassDesc> m_userRenderPasses; ///< このシーンに追加された描画パス。描画側が取り出せるようシーン単位で保持する。
    std::vector<ScriptDebugDrawCommand> m_scriptDebugDrawCommands; ///< スクリプトが要求した診断用の描画と、その表示が続く時間を保持する。
    uint64_t m_lastScriptDebugDrawTickFrame = 0; ///< 同じフレームで複数回描画しても診断表示の残り時間を二重に減らさないための記録。
    std::atomic<uint64_t> m_staticShadowRevision{0}; ///< 静的な影の境界に影響する個体の状態の変更番号。
};

} // namespace fbzz::scene
