/// @file    IRenderTarget.hpp
/// @brief   RenderTarget の抽象インターフェース。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note バックバッファ以外の描画先をバックエンド非依存に扱う。
/// @note 複数カラーバッファや ImGui 表示用 SRV は実装側が管理する。
#pragma once
#include <cstdint>
#include <string_view>

namespace fbzz::renderer {

    class IRenderTarget {
    public:
        virtual ~IRenderTarget() = default;

        /// @brief 幅 [px] を返す。
        virtual uint32_t GetWidth()      const = 0;
        /// @brief 高さ [px] を返す。
        virtual uint32_t GetHeight()     const = 0;
        /// @brief カラー面の数を返す。
        virtual uint32_t GetColorCount() const = 0;
        /// @return 深度面と同じ解像度でステンシルテストを実行できるか。
        virtual bool HasStencil() const { return false; }
        /// @note 深度を持たない描画先と従来のバックバッファは通常 Z として扱う。
        virtual bool IsReversedZ() const { return false; }

        /// @note ImGui Viewport 表示用ネイティブテクスチャハンドル
        /// @note DX12 は GPU descriptor handle を uint64_t として扱う
        virtual void* GetNativeSRV(int slot = 0) const = 0;

        /// @brief 調査道具 (PIX・検証レイヤー・GPU クラッシュの報告) に出る名前を付ける。
        /// @param[in] name UTF-8 の名前。前の名前は上書きする。
        /// @note 色と深度には、この名前の後ろに面の役割を足した名前が付く。
        virtual void SetDebugName(std::string_view /*name*/) {}
    };

} // namespace fbzz::renderer
