/// @file    HResult.hpp
/// @brief   DirectX 系 HRESULT の検査マクロ。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note DX 呼び出しは一度だけ評価する。失敗時は元の HRESULT を記録してデバッガーで停止する。
/// @note エンジン方針どおり例外には変換しない。
#pragma once
#include "Core/Logger/Logger.hpp"

#define FBZZ_HR_CHECK(expression)                                                           \
    do {                                                                                    \
        const HRESULT fbzzCheckedHResult = (expression);                                    \
        if (FAILED(fbzzCheckedHResult)) {                                                   \
            FBZZ_LOG_ERROR("HRESULT failed: 0x%08X",                                        \
                           static_cast<unsigned int>(fbzzCheckedHResult));                  \
            __debugbreak();                                                                 \
            return false;                                                                   \
        }                                                                                   \
    } while (0)
