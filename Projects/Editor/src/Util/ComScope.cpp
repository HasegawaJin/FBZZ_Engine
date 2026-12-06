/// @file    ComScope.cpp
/// @brief   呼び出しスレッドの COM 初期化を、成功した分だけ解除する範囲ガードの実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Util/ComScope.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <objbase.h>

namespace fbzz::editor {

ComScope::ComScope() : ComScope(static_cast<unsigned long>(COINIT_MULTITHREADED))
{
}

ComScope::ComScope(unsigned long coinit) : m_result(CoInitializeEx(nullptr, coinit))
{
}

ComScope::~ComScope()
{
    if (SUCCEEDED(m_result)) {
        CoUninitialize();
    }
}

} // namespace fbzz::editor
