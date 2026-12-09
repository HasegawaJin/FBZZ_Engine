/// @file    RendererFactory.cpp
/// @brief   RendererBackend → 具象バックエンドの生成を振り分ける合成ポイント。
/// @author  Hasegawa Jin
/// @date    2026-07-02
#include "Graphics/RHI/RendererFactory.hpp"

#include "Core/Logger/Logger.hpp"
#include "Graphics/RHI/Platform/BackendEntry.hpp"

namespace fbzz::renderer {

// 指定されたバックエンド (描画 API の実装。今は DX12 のみ) に対応する描画器一式を作って返す。
// エンジン起動時に 1 回呼ばれ、ウィンドウハンドルと初期の画面サイズを渡して GPU を使う準備を始めさせる。
// 作れなかったときは空の RendererBundle を返し、呼び出し側が起動を続けるか判断する。
RendererBundle CreateRenderer(RendererBackend backend, void* hwnd, uint32_t width, uint32_t height)
{
    // どのバックエンドが要求されたかをログに残す。起動不具合の調査で最初に見る手がかりになる。
    FBZZ_LOG_INFO("RendererFactory: CreateRenderer requested, backend=%s", ToString(backend));
    // バックエンドの種類ごとに、対応する生成関数へ振り分ける。
    switch (backend) {
    case RendererBackend::DX12:
#if FBZZ_ENABLE_DX12
        // DX12 バックエンドがビルドに含まれている構成なら、ここで実際に生成して返す。
        return CreateDX12Backend(hwnd, width, height);
#else
        // 設定ファイルの指定でプロセスごと落とさない。倒す先は呼び出し側の判断。
        // DX11 撤去後、この構成に生成できるバックエンドは 1 つも無いため引数は捨てる。
        // DX12 を含まない構成。使わない引数の警告を消すため捨てる。
        (void)hwnd;
        (void)width;
        (void)height;
        FBZZ_LOG_ERROR("RendererFactory: this configuration was built without a rendering backend "
                       "(FBZZ_ENABLE_DX12=OFF)");
        return {};
#endif
    }

    // switch のどれにも当てはまらなかった (未知の値が渡された) 場合。空の結果を返して呼び出し側に失敗を知らせる。
    FBZZ_LOG_ERROR("RendererFactory: unsupported backend specified (%d)",
                   static_cast<int>(backend));
    return {};
}

} // namespace fbzz::renderer
