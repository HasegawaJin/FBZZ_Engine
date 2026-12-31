/// @file    Api.hpp
/// @brief   Graphics DLL の明示的な公開境界。
/// @author  Hasegawa Jin
/// @date    2026-10-30
#pragma once
#if defined(FBZZGraphics_EXPORTS)
#define FBZZ_GRAPHICS_API __declspec(dllexport)
/// @brief extern template の宣言に付ける公開指定。DLL の中では何も付けず、本体を作る側 (FBZZ_GRAPHICS_API) だけが公開する。
/// @note extern と dllexport を一緒に付けると、宣言を読んだ翻訳単位がそれぞれ本体を作ってしまう。
/// @see https://learn.microsoft.com/en-us/cpp/error-messages/compiler-warnings/compiler-warning-level-1-c4910 Compiler Warning (level 1) C4910
#define FBZZ_GRAPHICS_TEMPLATE_API
#else
#define FBZZ_GRAPHICS_API __declspec(dllimport)
#define FBZZ_GRAPHICS_TEMPLATE_API __declspec(dllimport)
#endif
