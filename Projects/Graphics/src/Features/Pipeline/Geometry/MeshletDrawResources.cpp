/// @file    MeshletDrawResources.cpp
/// @brief   MeshletDrawResources の解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::renderer {

void MeshletDrawResources::CreateResources(ResourceManager& /*resources*/)
{
    // メッシュレット描画 (メッシュを小さな塊に分けて GPU で描く方式) の資源を作る入口。
    // 必要になるまで作らない (遅延作成) 方針なので、初期化時にはやることが無い。
    // 呼ばれる時期: レンダラーの初期化時に 1 回。
    // シェーダーとバッファは、メッシュレット描画が使う直前に作る。ここでは何もしない。
}

void MeshletDrawResources::ReleaseResources(ResourceManager& resources)
{
    // メッシュレット描画が持っているバッファとシェーダーの参照をすべて手放し、状態を初期値に戻す。
    // 呼ばれる時期: レンダラーの終了時、またはデバイスを作り直すとき。
    // 戻しておかないと、作り直し後に古い GPU 資源を指したまま描いてしまう。
    // ストリームが持つページと対応表を返す。
    // ストリーム (メッシュごとのデータ置き場) が持つページ (GPU に置いた分割バッファ) と対応表を、1 つずつ返却する。
    for (auto& entry : streams) {
        for (auto& page : entry.second.pages) {
            ReleaseHandle(resources, page);
        }
        ReleaseHandle(resources, entry.second.table);
    }
    // 管理表も空にして、サイズや転送量などの統計値、最後に処理したフレーム番号を初期値へ戻す。UINT64_MAX は「まだ一度も処理していない」の印。
    streams.clear();
    streamBytes = 0;
    uploadedBytes = 0;
    streamFrame = UINT64_MAX;

    // ジオメトリ用の定数バッファ、風の揺れ用のフレーム別バッファ、描画対象を絞り込んだ後の ID 列・引数列を返却する。
    ReleaseHandle(resources, geometryConstants);
    ReleaseHandle(resources, windFrame);
    windFrameStamp = UINT64_MAX;
    compactIds.ReleaseAll(resources);
    compactArguments.ReleaseAll(resources);

    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てて読み直しを許す。
    // シェーダーを「読み込み試行済み」の印ごと初期化する。次に使うとき読み直しを試みられる。
    shaderVersion = 0;
    gbufferShader = {};
    shadowShader = {};
    maskedShadowShader = {};
    compactShader = {};
    resetShader = {};
    gbufferShaderAttempted = false;
    shadowShaderAttempted = false;
    maskedShadowShaderAttempted = false;
}

} // namespace fbzz::renderer
