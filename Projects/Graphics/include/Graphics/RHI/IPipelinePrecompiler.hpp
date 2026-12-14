/// @file    IPipelinePrecompiler.hpp
/// @brief   描画が引く PSO を、記録より先に作り始めるインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-14
/// @note IRenderer の束ねの 1 つ。呼ぶのは描画スレッドの代行 (ThreadedRenderer) だけで、描画パスは使わない。
/// @note 流れと検出の規則は Docs/design/graphics-library.md の 6.1.2 (PSO の流れ)。
#pragma once
#include "Graphics/RHI/Commands/DrawCall.hpp"
#include "Graphics/RHI/Resources/ResourceHandle.hpp"
#include <cstdint>

namespace fbzz::renderer {

class ResourceManager;

/// @brief 描画のときに束縛されている描画先。PrecompileDraw が PSO の鍵のうち描画先の部分を決めるのに使う。
struct DrawTargetBinding {
    /// @note SetRenderTarget / SetRenderTargetFace の描画先、または SetRenderTargetColors の先頭の面の持ち主。無効ならバックバッファ。
    ResourceHandle<RenderTargetTag> target;
    uint32_t explicitColorCount = 0; ///< SetRenderTargetColors で束縛した色面の数。0 なら通常の描画先かバックバッファ。

    /// @brief 全項目が等しいかを比較する。
    bool operator==(const DrawTargetBinding&) const = default;
};

class IPipelinePrecompiler {
public:
    virtual ~IPipelinePrecompiler() = default;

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
};

} // namespace fbzz::renderer
