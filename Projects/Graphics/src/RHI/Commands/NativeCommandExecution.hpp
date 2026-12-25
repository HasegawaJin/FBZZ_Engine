/// @file    NativeCommandExecution.hpp
/// @brief   実デバイス (IRenderContext) に対して、ThreadedRenderer を介さず CullDraw・連続ディスパッチ・計算と合成の組を実行する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <cstdint>
#include <span>

namespace fbzz::renderer {
class IRenderContext;
class ResourceManager;
struct ComputeCompositeReceipt;

/// @brief 描画スレッド上、または描画スレッドを使わない構成で、実デバイスへ直接命令を出す関数。
/// @note スレッド親和性: 呼び出したスレッドがそのまま実デバイスを使う。ThreadedRenderer は描画スレッドのコマンドとして、
///       フックは窓口が無い IRenderer への代替として呼ぶ。
namespace native_command_execution {

/// @brief calls を順に TryDispatch し、記録できたかを receipts へ書く。
/// @param[in] renderer 実行先。
/// @param[in] resources ハンドルの解決元。
/// @param[in] calls 順に実行するディスパッチ。
/// @param[out] receipts calls と同じ長さ。記録できたら 1、できなければ 0。
/// @param[in] stopOnFailure true なら最初の失敗の後ろを 0 にして打ち切る。
void DispatchSequence(IRenderContext& renderer, ResourceManager& resources,
    std::span<const ComputeCall> calls, std::span<uint8_t> receipts, bool stopOnFailure);

/// @brief 描画を実行する時点のリソースでカリングを試み、成功なら間接描画、失敗なら代替描画を送信する。
/// @param[in] renderer 実行先。
/// @param[in] resources ハンドルの解決元。
/// @param[in] compute カリングの計算。
/// @param[in] indirect カリング結果を使う間接描画。
/// @param[in] fallback 代替描画。
/// @param[in] setup カリングの前に実行する初期化。nullptr なら無し。
void CullDraw(IRenderContext& renderer, ResourceManager& resources, const ComputeCall& compute,
    const DrawCall& indirect, const DrawCall& fallback, const ComputeCall* setup);

/// @brief 計算を記録し、記録できたときだけ、その結果を描画先へ重ねる。
/// @param[in] renderer 実行先。
/// @param[in] resources ハンドルの解決元。
/// @param[in] compute 先に行う計算。
/// @param[in] target 重ねる描画先。
/// @param[in] composite 計算の結果を重ねる描画。
/// @param[out] receipt 計算を記録できたかを書く受領証。nullptr なら書かない。
void ComputeComposite(IRenderContext& renderer, ResourceManager& resources, const ComputeCall& compute,
    ResourceHandle<RenderTargetTag> target, const DrawCall& composite, ComputeCompositeReceipt* receipt);

} // namespace native_command_execution
} // namespace fbzz::renderer
