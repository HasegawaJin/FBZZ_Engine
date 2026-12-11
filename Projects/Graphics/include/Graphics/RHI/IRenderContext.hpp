/// @file    IRenderContext.hpp
/// @brief   描画・コンピュートの記録、描画先の束縛、PSO の要求を表すインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer を 5 つに分けた 1 つ。描画パスが使う入口はここ (能力の問い合わせは IRendererInfo)。
#pragma once
#include "Graphics/RHI/Commands/ComputeCall.hpp"
#include "Graphics/RHI/Commands/DrawCall.hpp"
#include "Graphics/RHI/Resources/ResourceHandle.hpp"
#include "Graphics/RHI/Resources/Textures/IRenderTarget.hpp"
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <span>

namespace fbzz::renderer {

class ResourceManager;

/// @note 複数の描画先が所有するカラー面を、指定順で同じ MRT へ束縛する。
struct RenderTargetColorAttachment {
    ResourceHandle<RenderTargetTag> target; ///< MRT へ束縛するカラー面の所有元を指す非所有ハンドル。
    uint32_t colorIndex = 0; ///< target 内のカラー面の添字。MRT 上の位置は呼び出し元の配列順で決まる。
};

/// @brief 描画のときに束縛されている描画先。PrecompileDraw が PSO の鍵のうち描画先の部分を決めるのに使う。
struct DrawTargetBinding {
    /// @note SetRenderTarget / SetRenderTargetFace の描画先、または SetRenderTargetColors の先頭の面の持ち主。無効ならバックバッファ。
    ResourceHandle<RenderTargetTag> target;
    uint32_t explicitColorCount = 0; ///< SetRenderTargetColors で束縛した色面の数。0 なら通常の描画先かバックバッファ。

    /// @brief 全項目が等しいかを比較する。
    bool operator==(const DrawTargetBinding&) const = default;
};

class IRenderContext {
public:
    virtual ~IRenderContext() = default;

    /// @brief 現在の描画先を指定色でクリアする。
    /// @param[in] color クリア色 (リニア RGBA)。
    virtual void Clear(const math::Vector4& color) = 0;

    /// @brief 描画コールを記録する。
    /// @param[in] call 描画内容。
    /// @param[in] resources call のハンドルを解決する管理器。
    virtual void Submit(const DrawCall& call, ResourceManager& resources) = 0;
    /// @note 診断画像を描き、呼び出し前の描画先・ビューポート・シザーへ戻す。
    /// @note パス境界でのみ呼ぶ。後続の Submit は自身の描画状態を束縛すること。
    /// @note 未対応のバックエンドでは false を返す。
    virtual bool RenderDebugPreview(const DrawCall&,
                                    ResourceHandle<RenderTargetTag>,
                                    ResourceManager&) { return false; }
    /// @brief コンピュート Dispatch を記録する。
    /// @param[in] call Dispatch の内容。
    /// @param[in] resources call のハンドルを解決する管理器。
    virtual void Dispatch(const ComputeCall& call, ResourceManager& resources) = 0;
    /// @return true は Dispatch の記録済みを示し、GPU 完了やシェーダーの計算結果を保証しない。
    /// @note 未対応・無効な入力・記録不能では false。
    virtual bool TryDispatch(const ComputeCall&, ResourceManager&) { return false; }
    /// @note 相互依存しない Dispatch 群の UAV バリアをバッチ末尾へまとめる。
    /// @note スキニングのように各 Dispatch が別バッファへ書くパスでは、Dispatch ごとの
    /// @note       ResourceBarrier 呼び出しは不要。未対応バックエンドは既定の no-op でよい。
    virtual void BeginComputeBatch() {}
    /// @brief BeginComputeBatch で始めたバッチを閉じ、まとめた UAV バリアを発行する。
    virtual void EndComputeBatch() {}

    /// @brief ここから EndAsyncCompute までの Dispatch を非同期コンピュートキューへ記録する。
    /// @return 非同期キューへ載せたなら true。false のときは何も変わらず描画キューのまま続く。
    /// @pre 区間の中で Submit (描画) を呼ばないこと。描画先は区間の外で束縛し直される。
    /// @note 呼ぶ側は true / false のどちらでも同じ結果になるように書くこと。使えるかどうかは
    /// @note       機械と設定で変わり、絵が変わってはいけない。
    /// @note 区間へ入る時点で描画の列を割るため、直前までの描画がそこで GPU へ投入される。
    /// @see Docs/design/async-compute.md
    virtual bool BeginAsyncCompute(ResourceManager&) { return false; }
    /// @brief 非同期区間を閉じ、以降の描画がその完了を待つようにする。
    /// @note BeginAsyncCompute が false を返した場合も呼んでよい (no-op)。
    virtual void EndAsyncCompute() {}

    /// @brief 描画が引く PSO の作成を先回りして始める。待たない。生産側スレッドから呼べる。
    /// @param[in] call これから記録する描画。シェーダー・PSO 記述・トポロジー・メッシュシェーダー経路を使う。
    /// @param[in] target 描画のときに束縛されている描画先。
    /// @param[in] resources call と target のハンドルを解決する管理器。
    /// @note ThreadedRenderer が Submit のたびに、初めて見る組み合わせで呼ぶ。パスが呼ぶ必要は無い。
    /// @note 呼ばなくても描画は正しく動く (描画スレッドがその場で作る)。未対応のバックエンドは既定の no-op でよい。
    virtual void PrecompileDraw(const DrawCall&, const DrawTargetBinding&, ResourceManager&) {}
    /// @return 先回りの作成が間に合わず、描画の記録中に描画スレッドで作った PSO の累計数。
    /// @note 描画スレッドと同期するため診断・テスト専用。フレームの記録中には呼ばない。
    [[nodiscard]] virtual uint64_t GetLatePipelineBuildCount() const { return 0; }

    /// @brief 描画先を束縛する。
    /// @param[in] rt 束縛するレンダーターゲット。
    /// @param[in] resources rt を解決する管理器。
    virtual void SetRenderTarget(ResourceHandle<RenderTargetTag> rt, ResourceManager& resources) = 0;
    /// @brief 同寸法・同形式の深度なしカラー面を 1〜8 面、MRT へ束縛する。
    /// @return 未対応・無効・重複する面では false。失敗時は既存の描画先を変更しない。
    /// @note カラー面の所有権は ResourceManager に残す。通常の SetRenderTarget で解除できる。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-omsetrendertargets OMSetRenderTargets independent descriptor array.
    virtual bool SetRenderTargetColors(std::span<const RenderTargetColorAttachment>, ResourceManager&) { return false; }
    /// @brief 束縛中の RT の深度を最遠値へ戻す (RenderTargetDesc::reversedZ なら 0、それ以外は 1)。
    /// @note 値を引数で受けないのは、RT の深度の向きと食い違ったクリアで深度テストが全滅するため。
    virtual void ClearDepth() = 0;
    /// @pre GraphicsCapabilities::depthRegionClear が有効で、矩形が現在の深度ターゲット内に収まること。
    virtual void ClearDepthRegion(uint32_t, uint32_t, uint32_t, uint32_t) {}

    /// @brief ヒープへ置いた描画先を «使える状態» にする。同じ領域を使っていた別の資源から切り替わる (aliasing barrier)。
    /// @note 配置リソースは作った直後と、同じ領域の別の資源に使われたあとは中身が未定義。この呼び出しのあと、中身は未定義のまま (捨てた扱い) で描画先として使える。
    /// @note 前の中身を読んではならない。最初のパスは全面を書くか、クリアすること。
    /// @note 通常の (ヒープに置かない) 描画先に呼んでも何もしない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/memory-aliasing-and-data-inheritance Memory Aliasing and Data Inheritance
    virtual void ActivatePlacedRenderTarget(ResourceHandle<RenderTargetTag>, ResourceManager&) {}
    /// @brief ヒープへ置いたテクスチャ (GPU が書く) を «使える状態» にする。ActivatePlacedRenderTarget のテクスチャ版。
    virtual void ActivatePlacedTexture(ResourceHandle<TextureTag>, ResourceManager&) {}

    /// @note SetViewport — 現在の描画先の一部矩形だけへ描くようビューポートを絞る。
    /// @note カスケードシャドウはシャドウマップを 2x2 タイルに分け、カスケードごとに描き込む
    /// @note       (アトラス)。深度テクスチャは 1 本のまま SRV 1 本で全カスケードを引ける。
    /// @note SetRenderTarget は呼ぶたびにビューポートを RT 全体へ戻す。
    /// @note       「SetRenderTarget → SetViewport」の順で呼び、絞った範囲は次の SetRenderTarget まで有効。
    virtual void SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height) = 0;

    /// @note SetRenderTargetFace — キューブマップ RT の 1 面 (+mip) を描画先にバインドする。
    /// @note 空連動 IBL の SkyCapture が空ドームを 6 面それぞれの向きで描くために使う。
    /// @note       未対応バックエンドは no-op でよい。RenderTargets().CreateCubemap 以外の RT を渡した
    /// @note       場合の挙動は実装依存。
    virtual void SetRenderTargetFace(ResourceHandle<RenderTargetTag>, uint32_t,
                                     uint32_t, ResourceManager&) {}

    /// @note サンプラーはレジスタごとに意味を 1 つ固定する規約で、このインターフェースにサンプラー指定は無い。
    /// @note       正本は Assets/Shaders/Common/Binding.hlsli の SAMPLER_* とバックエンド側の固定テーブルの対。
    /// @note       (DX12 は Root Signature の静的サンプラー)。
    /// @note DX12 は静的サンプラーを Root Signature へ焼き込むため 1 レジスタに 1 つの意味しか持てず、
    /// @note       動的に差し替える API は no-op になり全画面パスの s0 が WRAP で画面端が回り込む事故を招く。正本を 1 つにして防ぐ。
};

} // namespace fbzz::renderer
