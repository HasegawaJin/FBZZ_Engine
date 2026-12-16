/// @file    RenderPassCapture.cpp
/// @brief   パス終了時の添付画像とフレーム末尾のリソース一覧を診断用 RT へ保存する。
/// @author  Hasegawa Jin
/// @date    2026-09-15
/// @note エディターの Render Pass Viewer (パスを選ぶと、そのパス終了直後の中間画像を見られる診断機能) の裏側。
/// @note 1 フレームの流れでは、レンダーグラフの各パスの記録が終わるたびに Capture が呼ばれ、選択中のパスなら、
/// @note そのパスが書いた画像を診断用の RT (描画先テクスチャ) へ縮小コピーして残す。最後のパスの後には、全リソースの一覧 (ギャラリー) も作る。
/// @note 通常の描画結果には影響しない診断専用の処理で、診断用の定数バッファ (b5) とシェーダーだけを使う。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Capture/RenderPassCapture.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace fbzz::renderer {

namespace {

/// @note b5 は診断専用。通常パスの定数を更新すると後続の描画まで変わってしまう。
/// プレビュー用シェーダー (RenderPassPreview.hlsl) へ渡す表示の設定。float 8 個 = 32 バイトで、GPU の定数バッファの 16 バイト境界に収まる。
struct PreviewConstants {
    float mode;  ///< 表示モード。
    float exposure;  ///< 露出。
    float rangeMin;  ///< 値域の下限。
    float rangeMax;  ///< 値域の上限。
    float nearPlane;  ///< 近平面の距離。
    float farPlane;  ///< 遠平面の距離。
    float orthographic;  ///< 正射影なら 1。
    float gamma;  ///< ガンマ。
};
static_assert(sizeof(PreviewConstants) == 32);

/// @note カメラ深度として «遠クリップで正規化した線形深度» を出してよい RT。
/// @note それ以外 (シャドウアトラス等) は別の投影で焼かれているので生の深度で見せる。
bool IsCameraDepthTarget(const std::string& name)
{
    // 名前の RT の深度が「カメラの深度」か (遠クリップで正規化した線形深度として見せてよいか) を返す。
    // 撮影は名前で資源を扱う (パスビューアが選んだ名前) ので、ID から名前を取り出して比べる。
    for (const GraphTargetId cameraDepth : {resname::HDR, resname::GBUFFER, resname::DECAL_DEPTH, resname::OPAQUE_DEPTH, resname::VELOCITY,
             resname::SELECTION_MASK, resname::OBJECT_MASK}) {
        if (name == cameraDepth.Name()) {
            return true;
        }
    }
    return false;
}

} // namespace

void RenderPassCapture::Invalidate()
{
    // 保持している診断情報を空にして、「選択中のビューを待っている」状態へ戻す。ビューやシーンが切り替わったときなどに呼ぶ。
    m_hasPreview = false;
    m_passes.clear();
    m_outputs.clear();
    m_depthTargets.clear();
    m_declared.clear();
    m_selectedIndex = static_cast<size_t>(-1);
    m_lastExecutedIndex = static_cast<size_t>(-1);
    m_status = "Waiting for the selected view.";
    // m_gallery は消さない。タイルは GPU リソースを持つため、毎フレーム捨てて作り直すと一覧を開いている間ずっと RT を確保し直すことになる。中身の更新は CaptureGallery。
}

void RenderPassCapture::Begin(const std::vector<renderer::RenderGraphPass>& passes,
                              const renderer::RenderGraphExecutionReport& report)
{
    // フレームの先頭 (Plan の後・実行の前) に呼ばれ、このフレームのパス一覧と、リソース (どれが深度を持つか) を記録する。
    // 実行されたパスと、使われずに取り除かれた (カリングされた) パスの両方を一覧に載せ、選択中のパスがどちらかを判定する。

    // 前フレームの情報を消してから、今フレームのリソースを記録する。
    Invalidate();
    for (const auto& lifetime : report.lifetimes) {
        if (lifetime.desc.withDepth) {
            m_depthTargets.push_back(lifetime.name);
        }
        m_declared.push_back(lifetime.name);
    }
    // 最後に実行されるパスの番号 (ギャラリーをその直後に作るため)。
    if (!report.executionOrder.empty()) {
        m_lastExecutedIndex = report.executionOrder.back();
    }

    // 同じ名前のパスは複数ありうる (例: 同じパスを複数回呼ぶ)。何番目の出現かを数えて、名前と出現番号の組で一意に区別する。
    std::unordered_map<std::string, size_t> counts;
    std::vector<size_t> occurrences;
    occurrences.reserve(passes.size());
    for (const auto& pass : passes) {
        occurrences.push_back(counts[pass.name]++);
    }

    // パスを一覧に追加する。選択中のパス (名前と出現番号が一致) なら、実行されるか取り除かれたかで状態の文言を決める。
    const auto append = [&](size_t index, bool culled) {
        const auto& pass = passes[index];
        m_passes.push_back({ pass.name, occurrences[index], index, culled, -1.0, -1.0, pass.accesses });
        if (pass.name == request.passName && occurrences[index] == request.occurrence) {
            if (culled) {
                m_status = "The selected pass was culled; no image was produced.";
            }
            else {
                m_selectedIndex = index;
                m_status = "Waiting for the selected pass.";
            }
        }
    };
    // 選択中のパスがどこにも見つからないときの、既定の文言。
    m_status = "The selected pass is not active in this view. Select a pass from the list.";
    // 実行順に実行されたパスを、続けて取り除かれたパスを追加する。
    for (size_t index : report.executionOrder) {
        append(index, false);
    }
    for (size_t index : report.culledPasses) {
        append(index, true);
    }
}

void RenderPassCapture::CollectImages(const RenderViewInputs& ctx, const std::string& name,
                                      std::vector<OutputInfo>& out) const
{
    // リソース名 name が指す画像を集めて out に追加する。RT なら、カラー面 (複数ありうる) と、深度を持つなら深度面。ただのテクスチャならその 1 枚。
    // 3D テクスチャなど 2D でないものは対象外。

    // 1 枚のテクスチャを、表示名と大きさ付きで一覧へ追加する小さな関数。
    const auto addTexture = [&](std::string label, renderer::ResourceHandle<renderer::TextureTag> texture,
                                bool depth, bool cameraDepth) {
        auto* image = ctx.resources.Get(texture);
        if (!image || image->GetDepth() != 1) {
            return;
        }
        out.push_back({ std::move(label), texture, depth, cameraDepth,
                        image->GetWidth(), image->GetHeight() });
    };

    // 名前が RT として登録されていれば、その各面を集める。RT でなければ、テクスチャとして探す。
    // パスビューアが選んだ名前から、その場だけ使う ID を作って登録簿を引く (ID は名前を借りるだけなので保存しない)。
    const auto target = ctx.resourceRegistry.Target(GraphTargetId(name));
    if (auto* rt = ctx.resources.Get(target)) {
        for (uint32_t slot = 0; slot < rt->GetColorCount(); ++slot) {
            std::string label = name + " / Color " + std::to_string(slot);
            if (name == resname::GBUFFER.Name()) {
                label += slot == 0 ? " (Albedo / Roughness)" : " (Normal / Metallic)";
            }
            addTexture(std::move(label), ctx.resources.RenderTargets().GetColorTexture(target, slot), false, false);
        }
        if (std::find(m_depthTargets.begin(), m_depthTargets.end(), name) != m_depthTargets.end()) {
            addTexture(name + " / Depth", ctx.resources.RenderTargets().GetDepthTexture(target), true,
                       IsCameraDepthTarget(name));
        }
    } else {
        addTexture(name, ctx.resourceRegistry.Texture(GraphTextureId(name)), false, false);
    }
}

bool RenderPassCapture::EnsurePreviewPipeline(const RenderViewInputs& ctx)
{
    // プレビュー描画に必要なシェーダーとパイプライン状態 (PSO) を、無ければ作る。両方そろっていれば true。
    // 使うときに初めて作るので、診断機能を使わない間はコストがかからない。

    // 寿命は持ち主のフックが持つ。Reset では ReleaseResources が先に呼ばれ、ここへは空の状態で来る。
    m_binding.Bind(ctx.resources, *this);
    if (!ctx.resources.Get(m_shader)) {
        m_shader = ctx.resources.Shaders().Load("Assets/Shaders/Debug/RenderPassPreview.hlsl");
    }
    // 背面カリングなし (どちら向きでも描く) で、深度テストなし。画面全体を覆う三角形に画像を貼るだけなので奥行きの判定は不要。
    if (!ctx.resources.Get(m_pipelineState)) {
        renderer::PipelineStateDesc desc;
        desc.rasterizer = renderer::RasterizerMode::SOLID_NOCULL;
        desc.depth = renderer::DepthMode::DEPTH_OFF;
        m_pipelineState = ctx.resources.Pipelines().Create(desc);
    }
    return ctx.resources.Get(m_shader) && ctx.resources.Get(m_pipelineState);
}

bool RenderPassCapture::BlitPreview(const RenderViewInputs& ctx, const OutputInfo& output,
                                    const ViewSettings& view,
                                    renderer::ResourceHandle<renderer::ConstantBufferTag>& constants,
                                    renderer::SizedRenderTarget& dst)
{
    // 画像 output を、表示設定 view (モード・露出・値の範囲・ガンマ) に従って dst へ描き写す (ブリット)。
    // 深度やヒートマップのように通常の色でない画像も、見やすい色へ変換して表示するためのシェーダー描画。成功すれば true。

    // 定数バッファは画像ごとに持つ。1 本を使い回すと、描画がまとめて走るバックエンドでは全タイルが最後の設定で出る。枚数ぶん持たせても 32 bytes × 数十なので正しさを取る。
    if (!ctx.resources.Get(constants)) {
        constants = ctx.resources.Buffers().CreateConstant(sizeof(PreviewConstants));
    }
    if (!ctx.resources.Get(constants) || !ctx.resources.Get(dst.Handle())) {
        return false;
    }

    // AUTO のときは画像の種類から表示モードを決める: カメラ深度なら線形深度、それ以外の深度なら赤 1 チャンネル、色なら RGB。
    auto mode = view.mode;
    if (mode == DisplayMode::AUTO) {
        mode = output.depth ? (output.cameraDepth ? DisplayMode::LINEAR_DEPTH : DisplayMode::RED)
                            : DisplayMode::RGB;
    }
    // シェーダーへ渡す設定。露出は 2 の累乗で掛ける (EV 値のため)。範囲の上限は下限より必ず大きくして 0 除算を避ける。
    // 近・遠クリップ面とカメラの投影の種類は、深度を線形な距離へ戻すために使う。
    const PreviewConstants data{
        static_cast<float>(mode), std::exp2(view.exposure), view.rangeMin,
        std::max(view.rangeMax, view.rangeMin + 0.000001f),
        ctx.camera.m_near, ctx.camera.m_far,
        GetProjectionModeTraits(ctx.camera.m_projection).shaderFlag,
        view.gamma ? 1.0f : 0.0f
    };
    ctx.resources.Update(constants, &data, sizeof(data));

    // 描画命令: 頂点 3 つ (頂点バッファなし。シェーダーが画面全体を覆う三角形を作る) で、画像をテクスチャとして読む。
    renderer::DrawCall call;
    call.shader = m_shader;
    call.pipelineState = m_pipelineState;
    call.constantBuffers[cb::PREVIEW] = constants;
    call.textures[srv::POST_COLOR] = output.texture;
    call.vertexCount = 3;
    return ctx.graphCommands.RenderDebugPreview(call, dst.Handle(), ctx.resources);
}

void RenderPassCapture::Capture(size_t graphIndex, const RenderViewInputs& ctx)
{
    // 各パスの記録が終わるたびに呼ばれる (レンダーグラフの「パス完了」フック)。graphIndex は宣言順のパス番号。
    // 選択中のパスならその出力を保存し、最後に実行したパスなら、フレーム末尾のリソース一覧 (ギャラリー) を作る。
    if (WantsPass(graphIndex)) {
        CapturePreview(graphIndex, ctx);
    }

    // 一覧が見たいのは «フレーム末尾の状態» なので、実行順の最後のパスの直後に焼く。
    if (galleryEnabled && graphIndex == m_lastExecutedIndex) {
        CaptureGallery(ctx);
    }
}

void RenderPassCapture::CapturePreview(size_t graphIndex, const RenderViewInputs& ctx)
{
    // 選択中のパスの出力画像を 1 枚選び、診断用の RT へ描き写す。
    // 流れ: パスの情報を探す → パスが触るリソースから画像を集める (書き込み先を先に) → 出力を決める → パイプラインを用意 → ブリット。
    const auto pass = std::find_if(m_passes.begin(), m_passes.end(),
        [graphIndex](const PassInfo& info) { return info.graphIndex == graphIndex; });
    if (pass == m_passes.end()) {
        return;
    }
    // 今回取り込んだ要求を覚えておく。
    m_capturedRequest = request;

    // パスのアクセス一覧から、触っているリソースの画像を集める。書き込むものを先にするのは、そのパスの「出力」が先頭に来るようにするため。
    // 同じリソースを 2 度集めないよう、訪れた名前を覚える。
    std::vector<std::string> visited;
    const auto addResource = [&](const std::string& name) {
        if (std::find(visited.begin(), visited.end(), name) != visited.end()) {
            return;
        }
        visited.push_back(name);
        CollectImages(ctx, name, m_outputs);
    };
    for (const auto& access : pass->accesses) {
        if (access.usage != renderer::RenderResourceUsage::Read) {
            addResource(access.name);
        }
    }
    for (const auto& access : pass->accesses) {
        addResource(access.name);
    }

    // 画像が 1 枚も無ければ、見せるものが無い。
    if (m_outputs.empty()) {
        m_status = "This pass has no available 2D image. See its resource declarations below.";
        return;
    }
    // 要求された名前の出力を探す。
    auto output = std::find_if(m_outputs.begin(), m_outputs.end(),
        [this](const OutputInfo& info) { return info.name == request.outputName; });
    // m_outputs は «書き込み先が先、読み取りが後» の順なので、先頭がそのパスの主出力になる。
    if (request.outputName.empty()) {
        output = m_outputs.begin();
        request.outputName = output->name;
    }
    if (output == m_outputs.end() && request.outputIsPreference) {
        // 希望が通らないだけなので送りは止めない。名前は書き戻さず «希望» のまま残し、
        // 次に同じ名前を持つパスへ移ったときに復帰できるようにする。
        output = m_outputs.begin();
    }
    if (output == m_outputs.end()) {
        m_status = "The selected attachment is unavailable. Select an available output.";
        return;
    }
    // 実際に映す出力の名前を覚える (希望と違っても UI がこちらを表示できるように)。大きさが 0 の画像は映せない。
    m_resolvedOutputName = output->name;
    if (output->width == 0 || output->height == 0) {
        return;
    }

    // パイプラインを用意し、描き写し先の RT を画像と同じ大きさで確保して、ブリットする。
    if (!EnsurePreviewPipeline(ctx)) {
        m_status = "Preview resources are unavailable. Check shader compilation in Console.";
        return;
    }
    m_preview.Ensure(ctx.resources, output->width, output->height);

    m_hasPreview = BlitPreview(ctx, *output, request.view, m_constants, m_preview);
    m_capturedRequest = request;
    m_status = m_hasPreview ? "Captured immediately after the selected pass."
                           : "The renderer could not capture this output.";
    if (!m_hasPreview) {
        FBZZ_LOG_ERROR("Render Pass Viewer: failed to capture %s / %s.",
                       request.passName.c_str(), request.outputName.c_str());
    }
}

void RenderPassCapture::CaptureGallery(const RenderViewInputs& ctx)
{
    // フレーム末尾の状態で、すべてのリソースの画像を小さなタイル (サムネイル) にして一覧 (ギャラリー) を作る。
    // ついでに、パスが「宣言」していないのに実体があるリソース、宣言があるのに実体が無いリソースなど、宣言の食い違いも見つけてタイルに印を付ける
    // (宣言が漏れるとレンダーグラフが依存を知らず、実行順が偶然に頼ってしまうため)。
    if (!EnsurePreviewPipeline(ctx)) {
        m_galleryStatus = "Preview resources are unavailable. Check shader compilation in Console.";
        return;
    }

    // 宣言側 (このフレームに生きたパスが触れた名前) と実体側 (登録簿に差さっている名前) の
    // 和集合を並べる。片側にしか無い名前が、そのまま二重帳簿の食い違いになる。
    // 名前の一覧を作る: 宣言された名前に、登録簿 (実体) にある名前を重複なく足して、並べ替える。
    std::vector<std::string> names = m_declared;
    const auto addBound = [&names](const std::string& name, auto) {
        if (std::find(names.begin(), names.end(), name) == names.end()) {
            names.push_back(name);
        }
    };
    ctx.resourceRegistry.ForEachTarget(addBound);
    ctx.resourceRegistry.ForEachTexture(addBound);
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());

    // 今回のタイル一覧。毎フレーム作り直すが、GPU リソースを持つタイルは前フレームのものを使い回す。
    std::vector<GalleryTile> next;
    next.reserve(names.size() + 8);

    // 前フレームのタイルを表示名で引き当てて使い回す。引き当たらなかった分は末尾で返す。
    const auto takeTile = [this](const std::string& label) {
        const auto existing = std::find_if(m_gallery.begin(), m_gallery.end(),
            [&label](const GalleryTile& tile) { return tile.label == label; });
        if (existing == m_gallery.end()) {
            GalleryTile fresh;
            fresh.label = label;
            return fresh;
        }
        GalleryTile reused = std::move(*existing);
        m_gallery.erase(existing);
        reused.issue = GalleryTile::Issue::None;
        reused.hasImage = false;
        return reused;
    };

    // 名前ごとに、画像を集めてタイルを作る。
    for (const std::string& name : names) {
        const bool declared = std::find(m_declared.begin(), m_declared.end(), name) != m_declared.end();

        std::vector<OutputInfo> images;
        CollectImages(ctx, name, images);

        // 画像が無い場合: 画像の無いタイルとして、問題の種類 (実体が無い / 画像として扱えない) を記録する。
        if (images.empty()) {
            GalleryTile tile = takeTile(name);
            tile.resource = name;
            // 申告はあるのに実体が無い ＝ パスが名前を使っているのに宣言されていない。
            tile.issue = declared ? GalleryTile::Issue::NotBound : GalleryTile::Issue::NoImage;
            next.push_back(std::move(tile));
            continue;
        }

        // 画像がある場合: 1 枚ずつタイルを作り、幅は設定のタイル幅 (最小 16)、高さは元の縦横比を保って決め、縮小して描き写す。
        for (const auto& image : images) {
            GalleryTile tile = takeTile(image.name);
            tile.resource = name;
            tile.sourceWidth = image.width;
            tile.sourceHeight = image.height;
            tile.depth = image.depth;
            // 実体はあるのに誰も申告していない ＝ 依存辺が張られておらず、順序は偶然。
            tile.issue = declared ? GalleryTile::Issue::None : GalleryTile::Issue::NotDeclared;

            const uint32_t width  = std::max(16u, galleryTileWidth);
            const uint32_t height = std::max(1u, (width * image.height) / std::max(1u, image.width));
            tile.image.Ensure(ctx.resources, width, height);
            tile.hasImage = BlitPreview(ctx, image, galleryView, tile.constants, tile.image);
            next.push_back(std::move(tile));
        }
    }

    // 今回使われなかった前フレームのタイルは、GPU リソースを返す。
    for (auto& leftover : m_gallery) {
        leftover.image.Release(ctx.resources);
        ctx.resources.Release(leftover.constants);
    }
    m_gallery = std::move(next);
    m_capturedGalleryView = galleryView;

    // 1 枚も焼けていないなら、リソースではなくバックエンドの問題。区別が付かないと
    // 「全部真っ白」を «そういう絵» だと誤解する。
    const bool anyImage = std::any_of(m_gallery.begin(), m_gallery.end(),
        [](const GalleryTile& tile) { return tile.hasImage; });
    m_galleryStatus = anyImage ? std::string()
        : std::string("This renderer backend cannot capture diagnostic images.");
}

void RenderPassCapture::Finish(const renderer::RenderGraphExecutionReport& report,
                               const GpuProfilerSnapshot& gpuSnapshot,
                               const GpuProfilerViewMetadata& capturedView)
{
    // フレームの最後に呼ばれ、パスごとの処理時間 (CPU と GPU) を一覧へ書き込む。
    // GPU 時間は、別のフレームや別のビューの計測と取り違えないよう、パス名・ビュー・フレーム・デバイスがすべて一致し、
    // さらに同じ名前のパスが 1 つだけのときだけ採用する。

    // report.profiles は実行されたパスだけを実行順に並べているので、取り除かれたパスは飛ばしながら対応させる。
    const auto& gpuTimings = gpuSnapshot.passes;
    size_t profileIndex = 0;
    for (auto& pass : m_passes) {
        pass.gpuMs = -1.0;
        if (pass.culled) {
            continue;
        }
        if (profileIndex < report.profiles.size()) {
            pass.cpuMs = report.profiles[profileIndex++].cpuMilliseconds;
        }
        if (!gpuSnapshot.available || !gpuSnapshot.complete || capturedView.planGeneration == 0) {
            continue;
        }
        // 名前の一致だけでは過去の画像や別ビューに結び付く。完全一致の出自だけを受け入れる。
        const auto matchesPass = [&](const auto& timing) {
            return timing.name == pass.name && IsGpuProfilerViewCompatible(timing.metadata, capturedView)
                && timing.physicalFrameSerial == gpuSnapshot.physicalFrameSerial
                && timing.deviceEpoch == gpuSnapshot.deviceEpoch;
        };
        const auto matches = std::count_if(gpuTimings.begin(), gpuTimings.end(),
            matchesPass);
        const auto sameNamePasses = std::count_if(m_passes.begin(), m_passes.end(),
            [&pass](const auto& item) { return !item.culled && item.name == pass.name; });
        if (matches == 1 && sameNamePasses == 1) {
            const auto timing = std::find_if(gpuTimings.begin(), gpuTimings.end(),
                matchesPass);
            if (timing->available && std::isfinite(timing->gpuMs) && timing->gpuMs >= 0.0) {
                pass.gpuMs = timing->gpuMs;
            }
        }
    }
}

void RenderPassCapture::ReleaseGallery(renderer::ResourceManager& resources)
{
    // ギャラリーのタイルが持つ GPU リソースをすべて返し、一覧を空にする。
    for (auto& tile : m_gallery) {
        tile.image.Release(resources);
        resources.Release(tile.constants);
        tile.constants = {};
    }
    m_gallery.clear();
}

/// 既定の構築。GPU リソースは使うときに作る。
RenderPassCapture::RenderPassCapture() = default;

RenderPassCapture::~RenderPassCapture()
{
    // メンバーの破棄前に登録を外し、ReleaseResources が破棄済みのメンバーに触れないようにする。
    m_binding.Unbind();
}

void RenderPassCapture::CreateResources(renderer::ResourceManager&)
{
    // シェーダーと PSO は使う時に作る。作り直しは ReleaseResources 後の最初の EnsurePreviewPipeline が行う。
}

void RenderPassCapture::ReleaseResources(renderer::ResourceManager& resources)
{
    // ResourceManager のリセットや終了の通知で呼ばれ、持っている GPU リソース (ギャラリー・プレビュー RT・PSO・定数バッファ) をすべて返す。
    ReleaseGallery(resources);
    m_preview.Release(resources);
    resources.Release(m_pipelineState);
    resources.Release(m_constants);
    // Shaders().Load のキャッシュは ResourceManager が所有する。
    m_shader = {};
    m_pipelineState = {};
    m_constants = {};
    Invalidate();
}

void RenderPassCapture::Release(renderer::ResourceManager& resources)
{
    // 呼び出し側が明示的に返すための入口。登録先と同じ ResourceManager のときだけ GPU リソースを返し、そうでなければ診断情報だけを空にする。
    if (m_binding.IsBoundTo(resources.GetInstanceId())) {
        ReleaseResources(resources);
        return;
    }
    Invalidate();
}

} // namespace fbzz::renderer
