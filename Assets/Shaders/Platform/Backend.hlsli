/// @file    Backend.hlsli
/// @brief   バックエンド機能フラグの唯一の入口。シェーダーはこれだけを include する
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note バックエンドの選択をここへ集約し、各シェーダーが個別のバックエンド用ヘッダーを include しないようにする。
/// @note 現在のターゲットは DX12 / SM 6.x のみ (Docs/design/dx11-removal.md)。次のバックエンドを足すときにここだけで済むよう、この間接層を残している。
#ifndef FBZZ_PLATFORM_BACKEND_HLSLI
#define FBZZ_PLATFORM_BACKEND_HLSLI

#include "Platform/DX12.hlsli"

#endif // FBZZ_PLATFORM_BACKEND_HLSLI
