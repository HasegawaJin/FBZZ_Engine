/// @file    VolumeFlipbookComparePreview.hpp
/// @brief   焼いた Flipbook を «MV なし | MV あり» の横並びで再生するプレビュー。
/// @author  Hasegawa Jin
/// @date    2026-09-11
///
/// «MV でコマ間の補間が滑らかになる» という価値はマテリアルへ適用してシーンで再生するまで
/// 確かめられなかったため、焼いた直後の Atlas をそのまま GPU に載せゲームと同じ warp で左右に並べる。
#pragma once

#include <Engine/Fluid/Flipbook/VolumeFlipbookBaker.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Resources/ResourceOwnerBinding.hpp>

#include <cstdint>
#include <string>

namespace fbzz::renderer { class IRenderer; class ResourceManager; }

namespace fbzz::editor {

/// @brief 焼いた Flipbook の比較プレビュー。インスタンス自身が GPU 資源の持ち主になる。
/// @note Upload / Render で ResourceManager へ登録し、デバイスのリセットでは ReleaseResources が全ハンドルを返す。
/// @note 登録中にアドレスが変わらないよう、コピー・移動は禁止する。
class VolumeFlipbookComparePreview : private renderer::IGpuResourceOwner {
public:
    VolumeFlipbookComparePreview() = default;
    ~VolumeFlipbookComparePreview();
    VolumeFlipbookComparePreview(const VolumeFlipbookComparePreview&) = delete;
    VolumeFlipbookComparePreview& operator=(const VolumeFlipbookComparePreview&) = delete;

    /// 焼き上がった Atlas を GPU へ載せる。前の Atlas は手放す。
    [[nodiscard]] bool Upload(renderer::ResourceManager& resources, asset::BakedVolumeFlipbook baked,
                              std::string& outError);
    /// time [秒] を playbackFps で再生した位置を描く。strengthScale は MV の強さの倍率 (1 = 規約どおり)。
    void Render(renderer::IRenderer& renderer, renderer::ResourceManager& resources, float time,
                float playbackFps, float strengthScale, asset::VolumePreviewBackground background);
    /// @brief Atlas と描画先を手放す。シェーダー・パイプライン・定数バッファーは持ち主の解放まで残す。
    void Release(renderer::ResourceManager& resources);

    [[nodiscard]] bool HasFlipbook() const { return m_colorAtlas.IsValid(); }
    /// 2·tile × tile。左半分が MV なし、右半分が MV あり。
    [[nodiscard]] renderer::ResourceHandle<renderer::RenderTargetTag> Target() const { return m_target; }
    [[nodiscard]] int FrameCount() const { return m_grid.frameCount; }
    [[nodiscard]] float FrameDt() const { return m_frameDt; }
    [[nodiscard]] bool Loops() const { return m_loop; }
    [[nodiscard]] float MotionStrength() const { return m_motionStrength; }
    [[nodiscard]] int CurrentFrame() const { return m_currentFrame; }
    [[nodiscard]] float CurrentBlend() const { return m_currentBlend; }

private:
    void CreateResources(renderer::ResourceManager& resources) override;
    void ReleaseResources(renderer::ResourceManager& resources) override;
    [[nodiscard]] bool EnsureGpu(renderer::ResourceManager& resources, std::string& outError);

    renderer::ResourceOwnerBinding m_binding; ///< 登録先の Manager との結び付き。ハンドルより先に宣言する。
    renderer::ResourceHandle<renderer::ShaderTag> m_shader;
    renderer::ResourceHandle<renderer::PipelineStateTag> m_pipeline;
    renderer::ResourceHandle<renderer::ConstantBufferTag> m_constants;
    renderer::ResourceHandle<renderer::TextureTag> m_colorAtlas;
    renderer::ResourceHandle<renderer::TextureTag> m_motionAtlas;
    renderer::ResourceHandle<renderer::RenderTargetTag> m_target;

    asset::FlipbookGrid m_grid;
    std::uint32_t m_displayTile = 0;
    float m_motionStrength = 0.0f;
    float m_frameDt = 1.0f / 24.0f;
    bool  m_loop = false;
    int   m_currentFrame = 0;
    float m_currentBlend = 0.0f;
};

} // namespace fbzz::editor
