/// @file    RenderFacadeRegistry.hpp
/// @brief   IRenderer の参照から、それを包む ThreadedRenderer を引く登録簿。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <mutex>

namespace fbzz::renderer {
class IRenderContext;
class IRenderer;
class ThreadedRenderer;

/// @brief ThreadedRenderer が自分自身を IRenderer の窓口として登録し、他モジュールのフックが窓口から持ち主を引く登録簿。
/// @note 目的: パス側は IRenderContext& (記録の窓口) しか持たない。登録簿があれば、その窓口が描画スレッド付きかを判定し、
///       窓口なら記録・同期の入口 (ThreadedRenderer と RenderCommandTransport) へ辿れる。
/// @note 鍵は IRenderContext の部分オブジェクトの番地。IRenderer から IRenderContext への変換は同じ実体を指すので、
///       IRenderer& で引いても IRenderContext& で引いても同じ登録を見つける。
/// @note スレッド親和性: 全関数がどのスレッドからも呼べる。1 つのミューテックスが全エントリーを守る。
///       登録は最大 16 件で、超えた登録は無視する (ThreadedRenderer は同時に少数しか存在しない)。
/// @note 登録簿のミューテックスを保持したまま ThreadedRenderer の関数を呼ぶ場合は、その関数が待たない (try-lock) ものに限る。
class RenderFacadeRegistry final {
public:
    /// @brief try-lock で登録簿を引いた結果。lock が取れたときだけ owner が意味を持つ。
    struct TryLookup {
        std::unique_lock<std::mutex> lock; ///< 登録簿のミューテックス。取得できなければ未取得。呼び出し側が解放を早めてよい。
        ThreadedRenderer* owner = nullptr; ///< facade を包む ThreadedRenderer。未登録または未取得なら nullptr。
    };

    /// @brief facade を owner の窓口として登録する。
    /// @param[in] facade 呼び出し側が持つ IRenderer。IRenderContext の窓口として登録する。
    /// @param[in] owner facade を実装する ThreadedRenderer。
    static void Register(IRenderer& facade, ThreadedRenderer& owner);

    /// @brief facade の登録を外す。未登録なら何もしない。
    static void Unregister(const IRenderer& facade);

    /// @brief ブロックして登録簿を引く。
    /// @return facade を包む ThreadedRenderer。未登録なら nullptr。ミューテックスは戻る前に解放する。
    static ThreadedRenderer* Find(const IRenderContext& facade);

    /// @brief 待たずに登録簿を引く。ミューテックスを取得できた場合は戻り値が保持する。
    /// @return 取得できなければ lock が未取得。取得できても未登録なら owner は nullptr。
    static TryLookup TryFind(const IRenderContext& facade);
};

} // namespace fbzz::renderer
