/// @file    ThreadedRendererHooks.hpp
/// @brief   他モジュールのフック (gpu_cull_detail など) が IRenderer から ThreadedRenderer を引くための、生産側スレッドの転送分類の読み出し口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

namespace fbzz::renderer {
class IRenderer;

/// @brief CpuShadowTransferScope / BufferStatePreservingTransferScope が立てた、スレッドごとの転送分類を消費する。
/// @note スレッド親和性: 分類は呼び出したスレッドの thread_local。立てたスレッドと消費するスレッドが同じ生産側スレッドであること。
namespace threaded_renderer_hooks {

/// @brief CPU 影転送の分類が renderer に対して立っていれば、それを消費して true を返す。
/// @param[in] renderer 分類を立てた IRenderer。別の IRenderer の分類なら消費しない。
bool ConsumeCpuShadowTransfer(const IRenderer& renderer);

/// @brief 頂点バッファーを変更しない転送の分類が renderer に対して立っていれば、それを消費して true を返す。
/// @param[in] renderer 分類を立てた IRenderer。
bool ConsumeBufferStatePreservingTransfer(const IRenderer& renderer);

} // namespace threaded_renderer_hooks
} // namespace fbzz::renderer
