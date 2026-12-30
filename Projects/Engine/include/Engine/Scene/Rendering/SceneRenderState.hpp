/// @file    SceneRenderState.hpp
/// @brief   Scene が保持する描画側へ渡す実行時状態 (後処理の上書き・診断描画・静的な影の変更番号)。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note Scene のエンティティ保存領域から分け、Scene.hpp が Graphics の RenderSettings を読み込まずに済むようにする。
/// @note ここにある状態はすべて実行時専用で、保存・Prefab・個体複製の対象外。SceneSerializer は読み書きしない。
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Physics/Debug/ColliderDebugGeometryCache.hpp>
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
/// @note Clear() はカスタム後処理の上書きを捨て、静的な影の変更番号は単調に保つ。
/// @note Scene の移動代入はこの状態を引き継がない。
class SceneRenderState {
public:
    /// @brief 材質の同期段が全件を確かめたときの、入力の変更番号。
    struct MaterialSyncRecord {
        uint64_t references = 0; ///< 読み込みを待つスロットが生まれた番号 (MaterialSlot::WaitingReferenceRevision)。
        uint64_t components = 0; ///< MaterialComponent の所属集合の変更番号。
        uint64_t activity = 0; ///< 個体の表示状態の変更番号 (GetStaticShadowRevision)。
        uint64_t hierarchy = 0; ///< 親子関係の変更番号。
        bool leftInactive = false; ///< 非アクティブな個体に、読み込みを待つスロットが残ったか。
    };

    /// @brief 既定の状態で作る。
    SceneRenderState() = default;
    /// @brief コピーは禁止する。所有物が一意でなくなるため。
    SceneRenderState(const SceneRenderState&) = delete;
    /// @brief コピー代入は禁止する。所有物が一意でなくなるため。
    SceneRenderState& operator=(const SceneRenderState&) = delete;
    /// @brief ムーブは禁止する。
    SceneRenderState(SceneRenderState&&) = delete;
    /// @brief ムーブ代入は禁止する。
    SceneRenderState& operator=(SceneRenderState&&) = delete;

    /// @brief 実行時の描画状態を空へ戻す。静的な影の変更番号は戻さない。
    FBZZ_ENGINE_API void Clear();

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

    /// @note 個体の表示状態とレイヤーなど、静的な影の候補の採用に関わる入力が変わると進む。Clear・移動では変えない。
    [[nodiscard]] uint64_t GetStaticShadowRevision() const { return m_staticShadowRevision.load(std::memory_order_relaxed); }
    /// @brief 静的な影の入力が変わったことを知らせて版を進める。
    void NotifyStaticShadowInputsChanged() { m_staticShadowRevision.fetch_add(1, std::memory_order_relaxed); }

    /// @note 静的な影の境界に使った個体の、ワールド姿勢が変わると進む。候補の採用は変わらないので、動いた個体だけ計算し直せばよい。
    [[nodiscard]] uint64_t GetShadowPoseRevision() const { return m_shadowPoseRevision.load(std::memory_order_relaxed); }
    /// @brief 静的な影の境界に使った個体の姿勢が変わったことを知らせて版を進める。
    void NotifyShadowPoseChanged() { m_shadowPoseRevision.fetch_add(1, std::memory_order_relaxed); }

    /// @brief 材質の同期段が、最後に全件を確かめ終えたときの記録。アクティブな個体に待つスロットが残っていれば空。
    [[nodiscard]] std::optional<MaterialSyncRecord>& CompletedMaterialSync() { return m_completedMaterialSync; }

    /// @brief 当たり判定の表示が、前のフレームから使い回す線。
    /// @note 描画パスは作り直されることがあるので、Scene の側に置く。
    [[nodiscard]] physics::ColliderDebugGeometryCache& ColliderLines() { return m_colliderLines; }

private:
    using CustomPostProcessSlots =
        std::array<std::optional<float>, std::extent_v<decltype(renderer::CustomPostProcessSettings::parameters)>>;

    std::map<std::string, CustomPostProcessSlots> m_runtimeCustomPostProcessParameters; ///< 効果名ごとの上書き値。空のスロットはプロファイルの値を使う。
    physics::ColliderDebugGeometryCache m_colliderLines; ///< 三角形メッシュと地形の、当たり判定の線。最後に表示したときの分だけを持つ。
    std::optional<MaterialSyncRecord> m_completedMaterialSync; ///< 材質の同期段が、最後に全件を確かめ終えたときの記録。
    std::atomic<uint64_t> m_staticShadowRevision{0}; ///< 静的な影の候補の採用に影響する個体の状態の変更番号。
    std::atomic<uint64_t> m_shadowPoseRevision{0}; ///< 静的な影の境界に使った個体の、ワールド姿勢の変更番号。
};

} // namespace fbzz::scene
