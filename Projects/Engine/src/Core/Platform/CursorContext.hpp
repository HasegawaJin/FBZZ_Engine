/// @file    CursorContext.hpp
/// @brief   カーソルの要求スタック・拘束・見た目の可変状態を 1 つのオブジェクトにまとめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note Cursor の static 関数は「現在の CursorContext」へ転送する薄い入口で、状態そのものはここに置く。
/// @note 既定ではプロセスに 1 つの既定インスタンスが現在になる。テストは ScopedCursorContext で独立した状態に切り替えられる。
/// @note 利用者と DLL でアロケーターが違っても安全なように、std::vector / std::string を持つこの型は公開ヘッダーに出さない。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Core/Platform/Cursor.hpp>
#include "CursorControlPolicy.hpp"
#include "LockedMouseMotion.hpp"

#include <cstdint>
#include <string>
#include <vector>

/// @note <Windows.h> をヘッダーへ引かないため、Win32 のハンドル型は同じ構造体名の前方宣言で受ける。
struct HICON__;
struct HWND__;

namespace fbzz::core::cursor_detail {

/// @brief スクリーン座標の矩形。Win32 の RECT と同じ並びで、変換は Cursor.cpp が行う。
struct ScreenRect {
    long left = 0;   ///< 左
    long top = 0;    ///< 上
    long right = 0;  ///< 右
    long bottom = 0; ///< 下
};

/// @brief 積まれている要求 1 件。
struct CursorRequest {
    CursorRequestId id = kInvalidCursorRequest; ///< 要求の識別子
    int             priority = 0;               ///< 要求の強さ
    CursorPolicy    policy{};                   ///< 要求された拘束と表示
    std::uint32_t   owner = 0;                  ///< 要求元の EntityID の生値
    std::string     label;                      ///< 要求元の名前
};

/// @brief Cursor が保持する全ての可変状態。
/// @note shapeCursors は Cursor::ClearShapeImages が破棄する。コンテキストを破棄する前に呼ぶこと。
struct CursorContext final {
    CursorPolicy base{};                          ///< 誰も Push していないときの要求
    bool osVisible = true;                        ///< OS に反映済みの表示状態
    bool windowActive = true;                     ///< アプリがアクティブか
    bool suppressed = false;                      ///< ゲームの要求を OS へ効かせないか
    bool clipActive = false;                      ///< ClipCursor を張っているか
    bool hasClipRegion = false;                   ///< 拘束矩形が明示されているか
    float clipX = 0.0f;                           ///< 拘束矩形の左 (スクリーン座標)
    float clipY = 0.0f;                           ///< 拘束矩形の上 (スクリーン座標)
    float clipWidth = 0.0f;                       ///< 拘束矩形の幅
    float clipHeight = 0.0f;                      ///< 拘束矩形の高さ
    CursorShape shape = CursorShape::Default;     ///< 選択中の絵の種類
    CursorControlPolicy control;                  ///< 入力所有権と実効状態の解決
    LockedMouseMotion lockedMouseMotion;          ///< Locked 中の相対移動の蓄積
    CursorLockMode appliedLock = CursorLockMode::None; ///< OS へ適用済みの拘束モード
    bool targetAvailable = true;                  ///< 拘束対象のウィンドウが解決できているか
    bool recenterPending = true;                  ///< Locked の中心復帰が必要か
    ScreenRect appliedClip{};                         ///< OS へ適用済みの拘束矩形
    std::vector<CursorRequest> requests;          ///< 積まれている要求
    CursorRequestId nextRequestId = 1;            ///< 次に払い出す要求識別子
    HICON__* shapeCursors[kCursorShapeCount]{};    ///< 種類ごとのカーソル画像。未設定なら OS の既定矢印
    HWND__* cursorWindow = nullptr;                ///< WM_SETCURSOR が参照するウィンドウ
    HICON__* appliedCursor = nullptr;             ///< 適用中のカーソルハンドル
};

/// @brief 現在の CursorContext を返す。
/// @return SetCurrentCursorContext で差し替えていなければプロセス既定のインスタンス。
FBZZ_ENGINE_API CursorContext& CurrentCursorContext();

/// @brief 現在の CursorContext を差し替える。
/// @param[in] context 新しく現在にする状態。nullptr ならプロセス既定のインスタンスへ戻す。
/// @return 差し替え前の状態。
FBZZ_ENGINE_API CursorContext* SetCurrentCursorContext(CursorContext* context);

/// @brief スコープの間だけ現在の CursorContext を差し替える。テストで状態を独立させる用途。
class ScopedCursorContext final {
public:
    explicit ScopedCursorContext(CursorContext& context) : m_previous(SetCurrentCursorContext(&context)) {}
    ~ScopedCursorContext() { SetCurrentCursorContext(m_previous); }
    ScopedCursorContext(const ScopedCursorContext&) = delete;
    ScopedCursorContext& operator=(const ScopedCursorContext&) = delete;

private:
    CursorContext* m_previous = nullptr; ///< 差し替え前の現在状態
};

} // namespace fbzz::core::cursor_detail
