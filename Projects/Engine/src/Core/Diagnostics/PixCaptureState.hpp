/// @file    PixCaptureState.hpp
/// @brief   PIX 起動ローダーの検証結果と初期化済みフラグを 1 つのオブジェクトにまとめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note InitializePixCapture / GetPixCaptureStatus は「現在の PixCaptureState」へ転送する薄い入口で、状態そのものはここに置く。
/// @note 既定ではプロセスに 1 つの既定インスタンスが現在になる。テストは ScopedPixCaptureState で独立した状態に切り替えられる。
/// @note 実際にロードした PIX モジュールの参照はプロセスの寿命まで保持するため、状態を差し替えても解放されない。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Core/Diagnostics/PixCapture.hpp>

namespace fbzz::core::pix_capture_detail {

/// @brief PIX 起動ローダーが保持する全ての可変状態。
struct PixCaptureState final {
    PixCaptureStatus status;                  ///< 起動時の検証結果
    PixCaptureOptions options;                ///< 初回呼び出しで受け取った起動オプション
    bool initialized = false;                 ///< InitializePixCapture が一度呼ばれたか
    bool initializationSucceeded = false;     ///< 初期化が成功したか
};

/// @brief 現在の PixCaptureState を返す。
/// @return SetCurrentPixCaptureState で差し替えていなければプロセス既定のインスタンス。
FBZZ_ENGINE_API PixCaptureState& CurrentPixCaptureState();

/// @brief 現在の PixCaptureState を差し替える。
/// @param[in] state 新しく現在にする状態。nullptr ならプロセス既定のインスタンスへ戻す。
/// @return 差し替え前の状態。
FBZZ_ENGINE_API PixCaptureState* SetCurrentPixCaptureState(PixCaptureState* state);

/// @brief スコープの間だけ現在の PixCaptureState を差し替える。テストで状態を独立させる用途。
class ScopedPixCaptureState final {
public:
    explicit ScopedPixCaptureState(PixCaptureState& state) : m_previous(SetCurrentPixCaptureState(&state)) {}
    ~ScopedPixCaptureState() { SetCurrentPixCaptureState(m_previous); }
    ScopedPixCaptureState(const ScopedPixCaptureState&) = delete;
    ScopedPixCaptureState& operator=(const ScopedPixCaptureState&) = delete;

private:
    PixCaptureState* m_previous = nullptr; ///< 差し替え前の現在状態
};

} // namespace fbzz::core::pix_capture_detail
