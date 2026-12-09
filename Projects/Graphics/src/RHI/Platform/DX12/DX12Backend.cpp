/// @file    DX12Backend.cpp
/// @brief   DX12 バックエンドの生成と、ImGui バックエンドとのコンテキスト配線。
/// @author  Hasegawa Jin
/// @date    2026-09-03
#include <Graphics/RHI/Platform/BackendEntry.hpp>

#include <Core/Logger/Logger.hpp>

#include "DX12ImGuiRenderer.hpp"
#include "DX12Renderer.hpp"

namespace fbzz::renderer {

/// @note CommandList への UI 描画記録は通常描画と同じフレーム内で行うため、ImGui へは
/// @note Device 単体ではなく実行コンテキスト全体を渡す。
RendererBundle CreateDX12Backend(void* hwnd, uint32_t width, uint32_t height)
{
    FBZZ_LOG_INFO("RendererFactory: DX12 backend creation started (hwnd=%p %ux%u)", hwnd, width, height);
    // まず描画本体 (DX12Renderer) を作って初期化する。
    // 内部でデバイス・スワップチェーン・ディスクリプターヒープなど GPU を使うのに必要な土台が一通り作られる。
    // ウィンドウハンドル (hwnd) は、描き込み先のウィンドウをスワップチェーンに結び付けるために渡す。
    auto renderer = std::make_unique<DX12Renderer>();
    if (!renderer->Init(static_cast<HWND>(hwnd), width, height)) {
        FBZZ_LOG_ERROR("RendererFactory: DX12Renderer initialization failed");
        return {};
    }
    FBZZ_LOG_INFO("RendererFactory: DX12Renderer OK - initializing ImGui backend");

    // 次にエディターの UI (ImGui) の描画担当を作る。
    // UI は 3D 描画と同じコマンドリストに記録するので、初期化ではレンダラーの実行コンテキストを借りる。
    auto imgui = std::make_unique<DX12ImGuiRenderer>();
    if (!imgui->Init(&renderer->GetContext())) {
        FBZZ_LOG_ERROR("RendererFactory: DX12ImGuiRenderer initialization failed");
        return {};
    }
    FBZZ_LOG_INFO("RendererFactory: DX12 backend creation complete");

    // 2 つの初期化が成功したら、呼び出し側が一括で持てるよう 1 つの束 (RendererBundle) にまとめて返す。
    // 所有権は std::move で束へ移す。
    RendererBundle bundle;
    bundle.renderer      = std::move(renderer);
    bundle.imguiRenderer = std::move(imgui);
    return bundle;
}

} // namespace fbzz::renderer
