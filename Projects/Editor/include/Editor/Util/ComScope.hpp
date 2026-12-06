/// @file    ComScope.hpp
/// @brief   呼び出しスレッドの COM 初期化を、成功した分だけ解除する範囲ガード。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

namespace fbzz::editor {

/// @brief 生成時に CoInitializeEx を呼び、破棄時に成功した分だけ CoUninitialize を呼ぶ。
/// @note WIC やシェルの API は、呼び出しスレッドで COM が初期化されている必要がある。
/// @note 既存の apartment は保持する。S_FALSE を含む成功呼び出しの分だけ解除し、RPC_E_CHANGED_MODE では何も解除しない。
/// @note ヘッダーに Windows.h を持ち込まないため、HRESULT は long、COINIT の組み合わせは unsigned long で受ける。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-coinitializeex CoInitializeEx の初期化と解除。
class ComScope {
public:
    /// @brief マルチスレッド apartment (COINIT_MULTITHREADED) で初期化する。
    ComScope();
    /// @brief 指定した COINIT の組み合わせで初期化する。
    /// @param[in] coinit CoInitializeEx に渡す COINIT の組み合わせ。
    explicit ComScope(unsigned long coinit);
    ~ComScope();
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

    /// @return CoInitializeEx の結果 (HRESULT)。失敗や RPC_E_CHANGED_MODE の判定に使う。
    long Result() const { return m_result; }

private:
    long m_result; ///< CoInitializeEx の戻り値。成功のときだけ破棄時に解除する。
};

} ///< namespace fbzz::editor
