/// @file    VolumetricCloudResources.cpp
/// @brief   VolumetricCloudResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/PostProcess/VolumetricCloudResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include "CloudNoiseBake.hpp"
#include <vector>

namespace fbzz::renderer {
void VolumetricCloudResources::CreateResources(ResourceManager& resources)
{
    // ボリューメトリック雲 (空に浮かぶ 3D の雲) の描画に必要な GPU 資源を作る。
    // 作るもの: シェーダー 2 つ (雲の描画とアップスケール)、定数バッファ、合成用 PSO (描画設定のまとめ) 2 つ、3D ノイズテクスチャ 2 枚。
    // 呼ばれる時期: 初期化時と、デバイスリセット後の再作成時 (毎フレームは呼ばれない)。
    // シェーダーを読み込む。同じファイルは共有キャッシュから返るので、重複して読み込むことはない。
    volumetricCloudShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Cloud/VolumetricCloud.hlsl");
    cloudUpscaleShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Cloud/CloudUpscale.hlsl");
    // 定数バッファ (シェーダーへ渡す設定値の置き場) を 176 バイトで作る。雲の描画パスが毎フレーム中身を書き込む。
    volumetricCloudCB = resources.Buffers().CreateConstant(176);
    // PSO (パイプラインステート: ラスタライズ・ブレンド・深度の設定をまとめた物)。
    // 雲は全画面の三角形で描き、深度はシェーダー内で深度テクスチャを読んで処理するので、PSO の深度テストは使わない (DEPTH_OFF)。ブレンドは ALPHA_BLEND。
    volumetricCloudPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::ALPHA_BLEND,
        renderer::DepthMode::DEPTH_OFF
    });
    // こちらの PSO は雲の合成専用。PREMULTIPLIED は「色にすでに透明度を掛けてある」値を加算的に重ねるブレンド方式。
    // VolumetricCloud.hlsl は scatter.rgb に既に透過率を積分した premultiplied 値を返す。
    // Overdraw 可視化も volumetricCloudPSO を共有するため、雲の合成だけ専用 PSO に分離する。
    volumetricCloudPremultipliedPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::PREMULTIPLIED,
        renderer::DepthMode::DEPTH_OFF
    });

    // ボリューメトリック雲の 3D ノイズ (Shape 128³ + Detail 32³) を CPU 焼きする。
    // タイラブルなので WRAP サンプルで無限に並べられる。リセット後は SRV が無効になるため焼き直す。
    const std::vector<uint8_t> shape  = cloudnoise::BakeShape(128);
    const std::vector<uint8_t> detail = cloudnoise::BakeDetail(32);
    cloudShapeTex  = resources.Textures().Create3D(shape.data(),  128, 128, 128);
    cloudDetailTex = resources.Textures().Create3D(detail.data(),  32,  32,  32);
    FBZZ_LOG_DEBUG("VolumetricCloud: baked tileable 3D noise (shape 128^3, detail 32^3)");
}

void VolumetricCloudResources::ReleaseResources(ResourceManager& resources)
{
    // CreateResources で作った資源を解放する。シャットダウン時やデバイスリセット前に呼ばれる。
    // ReleaseHandle は、リソース管理側へ「このハンドルはもう使わない」と伝えて、ハンドルを空に戻す。
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    volumetricCloudShader = {};
    cloudUpscaleShader = {};
    ReleaseHandle(resources, cloudShapeTex);
    ReleaseHandle(resources, cloudDetailTex);
    ReleaseHandle(resources, volumetricCloudCB);
    ReleaseHandle(resources, volumetricCloudPSO);
    ReleaseHandle(resources, volumetricCloudPremultipliedPSO);
}

void VolumetricCloudResources::Bind(RenderPassHandles& handles) const
{
    // この資源のハンドルを、描画パス共通のハンドル置き場 (RenderPassHandles) へ写す。
    // 各パスはそこからハンドルを読むので、パスがこのクラスを直接知らなくて済む。RenderResources.cpp のハンドル準備から呼ばれる。
    handles.volumetricCloudShader = volumetricCloudShader;
    handles.cloudUpscaleShader = cloudUpscaleShader;
    handles.cloudShapeTex = cloudShapeTex;
    handles.cloudDetailTex = cloudDetailTex;
    handles.volumetricCloudCB = volumetricCloudCB;
    handles.volumetricCloudPSO = volumetricCloudPSO;
    handles.volumetricCloudPremultipliedPSO = volumetricCloudPremultipliedPSO;
}

} // namespace fbzz::renderer
