/// @file    Api.hpp
/// @brief   Fluid DLL の明示的な公開境界。
/// @author  Hasegawa Jin
/// @date    2026-10-30
#pragma once
/// @brief Fluid DLL の公開シンボルへ付ける修飾。Fluid 自身のビルドでは dllexport、利用側では dllimport になる。
#if defined(FBZZFluid_EXPORTS)
#define FBZZ_FLUID_API __declspec(dllexport)
#else
#define FBZZ_FLUID_API __declspec(dllimport)
#endif
