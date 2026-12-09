/// @file    CommonRenderResources.cpp
/// @brief   CommonRenderResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 全パスで共有する GPU リソース (定数バッファ・パイプライン状態・共通シェーダー) の作成と解放を担当する。
/// @note 「パイプライン状態 (PSO)」は、描画に必要な設定 (ラスタライザー・ブレンド・深度) とシェーダーを 1 つにまとめた GPU 用の設定一式で、
/// @note 描画のたびに組み立てると遅いため、使う組み合わせを先に作って使い回す。
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/View/Lighting/LightSystem.hpp>
#include <Graphics/RHI/State/RenderState.hpp>

namespace fbzz::renderer {

void CommonRenderResources::CreateResources(ResourceManager& resources)
{
    // 起動時とデバイスロスト (GPU のリセット) 後に呼ばれ、共有リソースを作る。

    // 画面コピー用と深度コピー用のシェーダー。共有キャッシュ経由で読み込むので、同じものを何度も読み込まない。
    copyColorShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    depthCopyShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DepthCopy.hlsl");
    // 定数バッファ: フレーム単位 (カメラなど)・物体単位 (ワールド行列など)・ライトの 3 種。
    // サイズは CPU 側の構造体と同じにして、そのままコピーできるようにする。
    frameCB = resources.Buffers().CreateConstant(sizeof(PerFrameCB));
    objectCB = resources.Buffers().CreateConstant(sizeof(PerObjectCB));
    lightCB = resources.Buffers().CreateConstant(sizeof(renderer::LightConstantsCB));
    // Manager の Reset で PSO ごと破棄し、CreateResources で作り直す。
    // これによりデバイスロスト復帰時も旧ネイティブリソースへ触らない。
    // 通常の不透明描画。面を塗りつぶし (SOLID)、ブレンドなし、深度テストあり。
    defaultPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_ON
    });
    // ワイヤーフレーム表示用。ラスタライザーだけ WIREFRAME にして線で描く。
    wireframePSO = resources.Pipelines().Create({
        renderer::RasterizerMode::WIREFRAME,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_ON
    });
    // ポストプロセスなど画面全体を塗る用途。奥行きの比較は要らないので深度テストなし。
    postprocPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_OFF
    });
    // コースティクス (水面で集まる光) 用。光を足し込むので加算ブレンド、深度テストなし。
    causticsPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::ADDITIVE,
        renderer::DepthMode::DEPTH_OFF
    });
    // 作り直したことを記録する。PrepareFrame が呼び出し側へ「ハンドルが変わった」と伝えるために使う。
    m_recreated = true;
}

void CommonRenderResources::ReleaseResources(ResourceManager& resources)
{
    // 終了時やデバイス再作成の前に呼ばれ、作ったリソースを GPU へ返す。

    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    // 定数バッファとパイプライン状態を解放する。
    ReleaseHandle(resources, frameCB);
    ReleaseHandle(resources, objectCB);
    ReleaseHandle(resources, lightCB);
    ReleaseHandle(resources, defaultPSO);
    ReleaseHandle(resources, wireframePSO);
    ReleaseHandle(resources, postprocPSO);
    ReleaseHandle(resources, causticsPSO);
    // ハンドルを空に戻して、解放済みのものを使わないようにする。
    copyColorShader = {};
    depthCopyShader = {};
    // 拡張の共有状態は、GPU 資源を返してから状態ごと捨てる。次に GetOrCreate した拡張から作り直す。
    extensionState.ReleaseAll(resources);
    extensionState = RenderExtensionState{};
}

bool CommonRenderResources::PrepareFrame(ResourceManager& resources)
{
    // 毎フレームの先頭で呼ばれる。リソースの作り直しがあったかを返す (true なら、ハンドルを保持している側は取り直す必要がある)。

    // GPU リソースが «増え続けていないか» をフレーム単位で見張る。
    resources.Diagnostics().TickLeakWatchdog();

    // 「作り直した」の記録を読み取り、次フレームに持ち越さないよう下ろす。
    const bool recreated = m_recreated;
    m_recreated = false;
    return recreated;
}

void CommonRenderResources::Bind(RenderPassHandles& handles) const
{
    // 各描画パスが使うハンドル表 (RenderPassHandles) に、共有リソースのハンドルを渡す。パスは共有リソースをこの表から取り出して使う。
    handles.frameCB = frameCB;
    handles.objectCB = objectCB;
    handles.lightCB = lightCB;
    handles.defaultPSO = defaultPSO;
    handles.wireframePSO = wireframePSO;
    handles.postprocPSO = postprocPSO;
    // クッキー (ライトに貼る模様テクスチャ) の転送は、画面全体を塗る設定と同じものを使い回す。
    handles.cookieBlitPSO = postprocPSO;
    handles.causticsPSO = causticsPSO;
    handles.copyColorShader = copyColorShader;
    handles.depthCopyShader = depthCopyShader;
}

} // namespace fbzz::renderer
