/// @file    UIInteraction.hpp
/// @brief   描画資源を必要としない UI の計測・レイアウト・入力更新。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/RHI/Text/FontAtlas.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>
namespace fbzz::scene {
class Scene;
class GameObject;
struct UICanvas;
struct UINavigation;
/// @note 描画と同じ規則で求める Canvas 全体の寸法。safeArea を差し引く前の Canvas 単位。
[[nodiscard]] FBZZ_ENGINE_API math::Vector2 GetCanvasRectSize(const UICanvas& canvas,
    float viewportWidth, float viewportHeight);

enum class UIRenderTargetView {
    GameViewport,  ///< @note 実ゲーム出力。ScreenSpace / WorldSpace の両方を最終合成として描く。
    SceneViewport, ///< @note 3D 編集ビュー。シーン内オブジェクトである WorldSpace Canvas だけ描く。
    CanvasEditor   ///< @note UI 専用編集ビュー。3D 空間に属する WorldSpace Canvas は描かない。
};

/// @note テキスト 1 行ぶんの分割結果。折り返しを入れると「どこで切れたか」を
/// @note 測るときと描くときで共有しないと、行数と行幅が食い違う。
struct UITextLine {
    std::size_t begin = 0; ///< text.text へのバイトオフセット (この行の先頭)
    std::size_t end   = 0; ///< 同 (この行の終端。改行文字は含まない)
    float       width = 0.0f; ///< 行の幅 [Canvas 単位]。
    float       height = 0.0f; ///< この行の送り高さ。リッチテキストで `<size>` を使うと行ごとに変わる。
    bool        ellipsis = false; ///< この行の末尾を "…" に置き換えて描く (TextOverflow::Ellipsis)。
};
/// @brief UI の入力判定に使う、その瞬間のビューとポインターの状態。
struct UIInputView {
    float width = 0.0f; ///< ビューの幅 [pixel]。
    float height = 0.0f; ///< ビューの高さ [pixel]。
    math::Vector2 pointer; ///< ポインターの位置 (ビュー座標 [pixel])。
    math::Matrix4 viewProjection = math::Matrix4::Identity();
    math::Vector3 cameraPosition; ///< カメラの位置 (ワールド空間 [m])。WorldSpace Canvas への射影に使う。
    math::Quaternion cameraRotation; ///< カメラの回転 (ワールド空間)。
    bool gameplayInput = true; ///< ゲームプレイの入力を受け付ける状態か。
    bool sceneDepthAvailable = true; ///< 3D 空間の深度で WorldSpace Canvas を隠せるか。
    std::uint64_t frameCount = 0; ///< 現在のフレーム番号。UpdateUIInteraction を 1 フレーム 1 回に絞る判定に使う。
    float unscaledDeltaTime = 0.0f; ///< TimeScale 未適用のフレーム秒。ポーズ中も進めたい方向入力の繰り返しに使う。
};

/// @note 描画・GPU・イベント更新を待たず、現在のポインターと表示用の UI 矩形から判定する。
/// @note マスク・ScrollView・CanvasGroup を反映し、クリック通知やフォーカスを変更しない。
[[nodiscard]] FBZZ_ENGINE_API bool UIPointerOverUI(Scene& scene, const UIInputView& view);

/// @note リッチテキストのタグを除いた文字数。visibleCharacters の上限を知るのに使う。
/// @note richText が false なら単純な UTF-8 の文字数。
[[nodiscard]] FBZZ_ENGINE_API std::size_t UITextVisibleLength(const std::string& text, bool richText);

/// @brief UI の更新が Scene をまたいで使い回す作業領域と入力の状態。
/// @note GPU 資源を保持しない。GameViewport のホストが Scene ごとに所有する。
struct UIInteractionContext {
    bool sceneDepthAvailable = true; ///< 3D 空間の深度で WorldSpace Canvas を隠せるか。
    bool gameplayInput = false; ///< ゲームプレイの入力を受け付ける状態か。
    std::string defaultFontPath = "Assets/Fonts/Default/Roboto/Roboto-VariableFont_wdth,wght"; ///< フォントを指定しないテキストが使うフォントのパス。
    float textPixelScale = 1.0f; ///< テキストの 1 pixel あたりの Canvas 単位の倍率。
    std::deque<std::vector<GameObject*>> childScratch; ///< 子の一覧を作る作業領域。再確保を避けて使い回す。
    std::vector<int> layoutIndexScratch; ///< レイアウトの添字の作業領域。
    std::vector<math::Vector2> layoutSizeScratch; ///< レイアウトの寸法の作業領域。
    std::vector<UITextLine> textLineScratch; ///< テキストの行分割の作業領域。
    /// @brief 方向入力によるフォーカス移動の候補 1 件。
    struct NavigationCandidate {
        GameObject* go = nullptr; ///< 候補の個体。
        UINavigation* nav = nullptr; ///< 候補の UINavigation。
        math::Vector2 rectPosition; ///< 候補の矩形の位置 [Canvas 単位]。
        math::Vector2 rectSize; ///< 候補の矩形の寸法 [Canvas 単位]。
    };
    std::vector<NavigationCandidate> navigationScratch; ///< フォーカス候補は Context の作業領域を使い回し、Scene 間で大域共有しない。
    std::unordered_map<std::string, renderer::FontAtlas> fontMetricsCache; ///< LoadMetrics 専用。テクスチャのない静的フォントと動的フォントを同じ計測規則で読む。
    int cachedMetricsGeneration = -1; ///< フォント計測キャッシュを作ったときの世代。変わったら作り直す。
    std::uint64_t inputInteractionRevision = ~std::uint64_t{0}; ///< 最後に処理した入力・操作の版番号。初期値は未処理を表す最大値。
    std::uint64_t sceneGeneration = 0; ///< 前回の更新で対象にした Scene の世代。Scene が作り直されたら状態を捨てる。
    std::uint64_t lastInputFrame = ~std::uint64_t{0}; ///< 最後に入力を処理したフレーム番号。同じフレームでの再処理を防ぐ。
    math::Vector2 navHeldDirection{}; ///< 方向入力を押し続けている向き。
    float navRepeatTimer = 0.0f; ///< 方向入力の繰り返しまでの残り時間 [s]。
    /// @brief ドラッグ操作の 1 フレーム分の状態。
    struct DragFrame {
        GameObject* hoveredTarget = nullptr; ///< ポインターが乗っているドロップ先。
        GameObject* releasedSource = nullptr; ///< このフレームで離された、ドラッグ元。
        GameObject* activeSource = nullptr; ///< 現在ドラッグ中の、ドラッグ元。
    } dragFrame;
};
/// @note フォント計測とレイアウトだけを更新し、クリックとフォーカスは変更しない。
FBZZ_ENGINE_API void UpdateUILayout(Scene& scene, UIInteractionContext& context, float width, float height);
/// @note Script 更新後に呼ぶ。通知はフレーム N の結果を Update N+1 で読む。入力は Scene・フレームにつき1回。
FBZZ_ENGINE_API void UpdateUIInteraction(Scene& scene, UIInteractionContext& context, const UIInputView& view, bool pressed);
}
