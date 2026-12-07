/// @file    ShadowResources.cpp
/// @brief   ShadowResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/Constants/ShadowConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Renderer/View/RenderSettings.hpp>
#include <Graphics/Passes/Geometry/Lighting/LightCookiePass.hpp>
#include <algorithm>

namespace fbzz::renderer {
void ShadowResources::CreateResources(ResourceManager& resources)
{
    cookieBlitShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Lighting/CookieBlit.hlsl");
    shadowShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Shadow/ShadowMap.hlsl");
    // 束ねた caster 用の変種。@see Docs/design/gpu-instancing.md
    shadowInstancedShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Shadow/ShadowMapInstanced.hlsl");
    skinnedShadowShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Shadow/SkinnedShadowMap.hlsl");
    shadowCB = resources.Buffers().CreateConstant(sizeof(ShadowConstantsCB));
    punctualShadowCB = resources.Buffers().CreateConstant(sizeof(PunctualShadowConstantsCB));
    cookieBlitCB = resources.Buffers().CreateConstant(sizeof(CookieBlitCB));
}

void ShadowResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    shadowMapRT.Release(resources);
    punctualShadowRT.Release(resources);
    lightCookieRT.Release(resources);
    cookieBlitShader = {};
    ReleaseHandle(resources, cookieBlitCB);
    shadowShader = {};
    shadowInstancedShader = {};
    skinnedShadowShader = {};
    ReleaseHandle(resources, shadowCB);
    ReleaseHandle(resources, punctualShadowCB);
    stencilVolumeShader = {};
    ReleaseHandle(resources, stencilCountPso);
    ReleaseHandle(resources, stencilShadePso);
}

void ShadowResources::Prepare(ResourceManager& resources, const RenderSettings& settings)
{
    // 解像度は CSM と punctual で別設定なので、それぞれ独立に作り直す。
    const uint32_t punctualShadowRes = (std::max)(settings.shadow.punctualMapResolution, 64u);
    (void)punctualShadowRT.Ensure(resources, punctualShadowRes, punctualShadowRes, 0);

    // ライト Cookie を敷き詰めるアトラス。寸法は固定なので、作り直しはリセット後の最初だけ起きる。
    if (lightCookieRT.Ensure(resources, kLightCookieAtlasWidth, kLightCookieAtlasHeight, 1)) {
        cookieBlitShader =
            resources.Shaders().Load("Assets/Shaders/Pipeline/Lighting/CookieBlit.hlsl");
        // アトラスの中身は作り直しで失われる。焼き直し済みの記録も捨てる。
        ReleaseLightCookieCache();
    }

    // シェーダーとは別に確保する。同居させると影解像度が 1 段変わるだけでシェーダー・定数バッファ・PSO まで作り直し、旧ハンドルが漏れる。
    (void)shadowMapRT.Ensure(resources, settings.shadow.mapResolution, settings.shadow.mapResolution, 0);
}

void ShadowResources::Bind(RenderPassHandles& handles) const
{
    handles.cookieBlitShader = cookieBlitShader;
    handles.cookieBlitCB = cookieBlitCB;
    handles.shadowShader = shadowShader;
    handles.shadowInstancedShader = shadowInstancedShader;
    handles.shadowSkinnedShader = skinnedShadowShader;
    handles.shadowCB = shadowCB;
    handles.punctualShadowCB = punctualShadowCB;
}

} // namespace fbzz::renderer
