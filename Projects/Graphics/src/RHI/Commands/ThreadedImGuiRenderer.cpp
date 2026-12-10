/// @file    ThreadedImGuiRenderer.cpp
/// @brief   ImGui の描画データを生産側で複製し、描画スレッドの記録・同期へ渡す IImGuiRenderer の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ThreadedImGuiRenderer.hpp"
#include "OwnedImGuiDrawData.hpp"
#include "RenderCommandTransport.hpp"
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <cassert>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace fbzz::renderer {
namespace {

/// @brief data に、描画スレッドへ渡せない任意のコールバック (描画状態のリセット以外) が含まれるか。
bool HasUserCallbacks(const ImDrawData& data)
{
    // 描画データに、ユーザーが仕込んだ任意のコールバック (描画状態のリセット以外) が含まれるかを調べる。
    // コールバックは何を触るか分からないので、含まれていれば描画スレッドへ渡せない。
    // 描画コマンドリスト (ウィンドウなどの単位の描画命令の束) を順に見て、各命令のコールバック指定を確かめる。
    // ImDrawCallback_ResetRenderState は描画状態を初期に戻すだけの定番のコールバックなので許す。
    for (const auto* list : data.CmdLists) {
        for (const auto& command : list->CmdBuffer) {
            if (command.UserCallback && command.UserCallback != ImDrawCallback_ResetRenderState) {
                return true;
            }
        }
    }
    return false;
}

/// @brief ImGui コンテキストから持ち主の描画器を引く表。mutex が owners を守る。
struct PlatformOwnerRegistry {
    std::mutex mutex; ///< owners を守る。
    std::unordered_map<ImGuiContext*, ThreadedImGuiRenderer*> owners; ///< 生産側 (UI) のコンテキストと持ち主の組。
};

/// 表の唯一のインスタンスを返す。初めて呼ばれたときに作られる (関数内 static。初期化はスレッド安全)。
PlatformOwnerRegistry& PlatformOwnerTable()
{
    static PlatformOwnerRegistry table;
    return table;
}

} // namespace

/// ImGui (デバッグ UI ライブラリ) の描画を、別スレッドで動く描画器へ橋渡しする部品を作る。
/// UI を組み立てるスレッドと、GPU へ描画するスレッドを分けるための中継役。
ThreadedImGuiRenderer::ThreadedImGuiRenderer(RenderCommandTransport& transport, std::unique_ptr<IImGuiRenderer> native)
    : m_transport(transport), m_native(std::move(native)) {}

ThreadedImGuiRenderer::~ThreadedImGuiRenderer()
{
    // 壊れる前に、ImGui の後片付けを確実に済ませる。
    ImGuiShutdown();
}

void ThreadedImGuiRenderer::ImGuiInit(void* window)
{
    // ImGui の描画側を初期化する。UI を作る側のコンテキスト (状態の入れ物) とは別に、描画スレッド専用のコンテキストを作る。
    // 描画スレッドが UI を作る側の状態を同時に触ると壊れるため、描画側には複製した別コンテキストを持たせる。
    if (m_initialized) {
        return;
    }
    // UI を作る側 (フロントエンド) のコンテキストを覚え、描画器の初期化で ImGui に設定される値 (描画器の内部データ・機能フラグ・コールバック) を控える。
    m_frontendContext = ImGui::GetCurrentContext();
    m_native->ImGuiInit(window);
    void* backend = ImGui::GetIO().BackendRendererUserData;
    const auto flags = ImGui::GetIO().BackendFlags;
    const auto config = ImGui::GetIO().ConfigFlags;
    const auto reset = ImGui::GetPlatformIO().DrawCallback_ResetRenderState;
    auto& platform = ImGui::GetPlatformIO();
    // マルチビューポート (UI を別の OS ウィンドウへ引き出す機能) 用の、ウィンドウの作成・破棄・サイズ変更・描画・表示の元の関数を控える。
    m_createWindow = platform.Renderer_CreateWindow;
    m_destroyWindow = platform.Renderer_DestroyWindow;
    m_resizeWindow = platform.Renderer_SetWindowSize;
    m_renderWindow = platform.Renderer_RenderWindow;
    m_swapBuffers = platform.Renderer_SwapBuffers;
    // 描画スレッド上で、控えた設定を引き継いだ描画専用のコンテキストを作る。Sync は処理が終わるまで待つ。
    m_transport.Sync([&] {
        const ImGuiContextScope scope(nullptr);
        m_renderContext.reset(ImGui::CreateContext());
        ImGui::SetCurrentContext(m_renderContext.get());
        ImGui::GetIO().BackendRendererUserData = backend;
        ImGui::GetIO().BackendFlags = flags;
        ImGui::GetIO().ConfigFlags = config;
        ImGui::GetPlatformIO().DrawCallback_ResetRenderState = reset;
    });
    // ウィンドウ関連の関数を、描画スレッドへ処理を転送する版に差し替える。どの描画器の持ち物かを、コンテキストから引けるよう登録する。
    RegisterPlatformOwner(m_frontendContext, this);
    if (m_createWindow) {
        platform.Renderer_CreateWindow = &CreatePlatformWindow;
    }
    if (m_destroyWindow) {
        platform.Renderer_DestroyWindow = &DestroyPlatformWindow;
    }
    if (m_resizeWindow) {
        platform.Renderer_SetWindowSize = &ResizePlatformWindow;
    }
    m_initialized = true;
}

void ThreadedImGuiRenderer::ImGuiShutdown()
{
    // ImGui の描画側を終了する。GPU の処理が終わるのを待ち、差し替えた関数を元に戻して、描画専用のコンテキストと保持中のデータを捨てる。
    if (!m_initialized) {
        return;
    }
    m_transport.WaitForCpuFrame();
    auto& platform = ImGui::GetPlatformIO();
    platform.Renderer_CreateWindow = m_createWindow;
    platform.Renderer_DestroyWindow = m_destroyWindow;
    platform.Renderer_SetWindowSize = m_resizeWindow;
    UnregisterPlatformOwner(m_frontendContext);
    m_native->ImGuiShutdown();
    m_transport.Sync([this] {
        if (!m_renderContext) {
            return;
        }
        ImGui::SetCurrentContext(m_renderContext.get());
        ImGui::GetIO().BackendRendererUserData = nullptr;
        m_renderContext.reset();
        ImGui::SetCurrentContext(nullptr);
    });
    {
        const ImGuiContextScope scope(nullptr);
        m_drawDataPool.clear();
        m_platformDataPool.clear();
    }
    m_textureIds.clear();
    m_initialized = false;
}

void ThreadedImGuiRenderer::ImGuiNewFrame()
{
    // 新しいフレームの開始。GPU 側のフレーム準備を描画スレッドへ依頼し、OS ウィンドウ側の準備はその場で行う。
    if (!m_initialized) {
        return;
    }
    m_transport.Record([this] {
        const ImGuiContextScope scope(m_renderContext.get());
        m_native->ImGuiPrepareGpuFrame();
    }, false, OpaqueQueueOrigin::IMGUI_GPU_PREPARE);
    m_native->ImGuiPreparePlatformFrame();
}

void ThreadedImGuiRenderer::ImGuiRenderDrawData()
{
    // 組み立て終わった UI の描画データを GPU へ描かせる。
    // データのコピーを作って描画スレッドへ渡す。コピーするのは、UI を作る側が次のフレームで元のデータを書き換えるため。
    ImDrawData* source = ImGui::GetDrawData();
    if (!m_initialized || !source) {
        return;
    }
    // フォントなどのテクスチャに更新がある (状態が OK でない) 場合、先に描画スレッドで GPU へ反映して完了を待つ。
    if (source->Textures) {
        bool dirty = false;
        for (const auto* texture : *source->Textures) {
            dirty |= texture && texture->Status != ImTextureStatus_OK;
        }
        if (dirty) {
            m_transport.Sync([this, source] {
                const ImGuiContextScope scope(m_renderContext.get());
                m_native->ImGuiPrepareTextures(*source);
            });
        }
    }
    // 任意のコールバックが参照するシーンや引数の寿命は一般的には保証できない。
    // そのため、コールバックを含む描画データは描画スレッドへ渡さず、記録する側のスレッドで同期して実行する。
    if (HasUserCallbacks(*source)) {
        m_transport.WaitForCpuFrame();
        m_native->ImGuiRenderDrawData();
        return;
    }
    // 再利用できるコピー先を取り、描画データを複製して、描画スレッドの命令列に積む。実際の描画は後で描画スレッドが行う。
    auto data = AcquireGuiSnapshot(m_drawDataPool);
    data->Copy(*source);
    m_transport.Record([this, data = std::move(data)] {
        const ImGuiContextScope scope(m_renderContext.get());
        m_native->ImGuiRenderDrawData(data->data);
        data->completed.store(true, std::memory_order_release);
    });
}

void ThreadedImGuiRenderer::ImGuiRenderPlatformWindows()
{
    // OS ウィンドウへ引き出された UI (マルチビューポート) を描く。メインウィンドウ以外のビューポートが対象。
    // コールバックを含む場合は同期実行し、そうでなければ各ビューポートの描画データを複製して描画スレッドへ渡す。
    if (!m_initialized || (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) == 0) {
        return;
    }
    // 最後の追加 Window が消えたフレームも UpdatePlatformWindows を呼び、native 資源の破棄を確定する。
    m_native->ImGuiPreparePlatformWindows();
    const auto& platform = ImGui::GetPlatformIO();
    if (platform.Viewports.Size <= 1) {
        return;
    }
    // ウィンドウ側のコールバックや、描画データ内のユーザーコールバックがあるかを調べる。ひとつでもあれば同期実行にする。
    bool producerCallbacks = platform.Platform_RenderWindow || platform.Platform_SwapBuffers;
    for (int index = 1; index < platform.Viewports.Size; ++index) {
        const auto* viewport = platform.Viewports[index];
        if (viewport->DrawData) {
            producerCallbacks |= HasUserCallbacks(*viewport->DrawData);
        }
    }
    if (producerCallbacks) {
        m_transport.WaitForCpuFrame();
        m_native->ImGuiRenderPreparedPlatformWindows();
        return;
    }
    // 最小化されたウィンドウを除き、ビューポートごとに描画データを複製する。1 番目 (メイン) は別の経路で描くので飛ばす。
    auto frame = AcquireGuiSnapshot(m_platformDataPool);
    frame->count = 0;
    for (int index = 1; index < platform.Viewports.Size; ++index) {
        const auto* viewport = platform.Viewports[index];
        if (!viewport->DrawData || (viewport->Flags & ImGuiViewportFlags_IsMinimized) != 0) {
            continue;
        }
        if (frame->count == frame->viewports.size()) {
            frame->viewports.push_back(std::make_unique<OwnedImGuiDrawData>());
        }
        frame->viewports[frame->count++]->Copy(*viewport->DrawData);
    }
    // 描画スレッドで、全ウィンドウの描画 → 画面への表示 (SwapBuffers: 描き終えた画像を見せる操作) の順に実行する。
    m_transport.Record([this, frame = std::move(frame)] {
        const ImGuiContextScope scope(m_renderContext.get());
        for (size_t index = 0; index < frame->count; ++index) {
            if (m_renderWindow) {
                m_renderWindow(&frame->viewports[index]->viewport, nullptr);
            }
        }
        for (size_t index = 0; index < frame->count; ++index) {
            if (m_swapBuffers) {
                m_swapBuffers(&frame->viewports[index]->viewport, nullptr);
            }
        }
        frame->completed.store(true, std::memory_order_release);
    });
}

void* ThreadedImGuiRenderer::GetImTextureID(ResourceHandle<RenderTargetTag> handle, ResourceManager& resources, int slot)
{
    // レンダーターゲットを ImGui の画像として表示するための ID を返す。
    // 初回は描画スレッドに作らせて待ち、2 回目以降は覚えた ID を返す (描画スレッドへは更新の依頼だけ積む)。無効なハンドルなら nullptr。
    const TextureKey key{&resources, handle.id, handle.gen, slot, true};
    if (!resources.Get(handle)) {
        m_textureIds.erase(key);
        return nullptr;
    }
    if (const auto found = m_textureIds.find(key); found != m_textureIds.end()) {
        m_transport.Record([this, handle, &resources, slot] { (void)m_native->GetImTextureID(handle, resources, slot); });
        return found->second;
    }
    void* id = m_transport.Sync([&] { return m_native->GetImTextureID(handle, resources, slot); });
    if (id) {
        m_textureIds.emplace(key, id);
    }
    return id;
}

void* ThreadedImGuiRenderer::GetImTextureID(ResourceHandle<TextureTag> handle, ResourceManager& resources)
{
    // テクスチャを ImGui の画像として表示するための ID を返す。動作はレンダーターゲット版と同じ。
    const TextureKey key{&resources, handle.id, handle.gen, 0, false};
    if (!resources.Get(handle)) {
        m_textureIds.erase(key);
        return nullptr;
    }
    if (const auto found = m_textureIds.find(key); found != m_textureIds.end()) {
        m_transport.Record([this, handle, &resources] { (void)m_native->GetImTextureID(handle, resources); });
        return found->second;
    }
    void* id = m_transport.Sync([&] { return m_native->GetImTextureID(handle, resources); });
    if (id) {
        m_textureIds.emplace(key, id);
    }
    return id;
}

void ThreadedImGuiRenderer::RegisterPlatformOwner(ImGuiContext* context, ThreadedImGuiRenderer* owner)
{
    // ImGui のコンテキストから、それを持つ描画器を引く表に登録する。ImGui のウィンドウ用コールバックは引数に持ち主を取れないため、この表で逆引きする。
    // 表は thread_local にしない。thread_local だと、ImGuiShutdown が ImGuiInit と別のスレッドで走ったとき (例えば描画器の破棄)、
    // 登録したスレッドの表に消えない持ち主の番地が残り、同じ番地のコンテキストが作り直されたときに壊れたポインターを返してしまう。
    // 全スレッドで 1 つの表を mutex で守れば、どのスレッドからの登録・解除も表に反映される。引くのは ImGui のコールバック (稀) だけなので、鍵の費用は無視できる。
    auto& table = PlatformOwnerTable();
    std::lock_guard lock(table.mutex);
    table.owners[context] = owner;
}

void ThreadedImGuiRenderer::UnregisterPlatformOwner(ImGuiContext* context)
{
    // 表から外す。登録したスレッドと別のスレッドからでもよい。
    auto& table = PlatformOwnerTable();
    std::lock_guard lock(table.mutex);
    table.owners.erase(context);
}

ThreadedImGuiRenderer& ThreadedImGuiRenderer::PlatformOwner()
{
    // 現在のコンテキストに対応する描画器を返す。登録されていなければ assert で検出する。
    // ImGui のコンテキストの現在値はスレッドごとなので、コールバックを呼んだスレッドの現在のコンテキストで引く。
    ThreadedImGuiRenderer* owner = nullptr;
    {
        auto& table = PlatformOwnerTable();
        std::lock_guard lock(table.mutex);
        const auto found = table.owners.find(ImGui::GetCurrentContext());
        assert(found != table.owners.end());
        owner = found != table.owners.end() ? found->second : nullptr;
    }
    return *owner;
}

void ThreadedImGuiRenderer::CreatePlatformWindow(ImGuiViewport* viewport)
{
    // ImGui が OS ウィンドウ用の描画資源を作ろうとしたとき、処理を描画スレッドへ転送して完了を待つ。以下 2 つ (破棄・サイズ変更) も同じ形。
    auto& owner = PlatformOwner();
    owner.m_transport.Sync([&] {
        const ImGuiContextScope scope(owner.m_renderContext.get());
        owner.m_createWindow(viewport);
    });
}

void ThreadedImGuiRenderer::DestroyPlatformWindow(ImGuiViewport* viewport)
{
    // OS ウィンドウ用の描画資源の破棄を、描画スレッドへ転送して完了を待つ。作成と同じ形。
    auto& owner = PlatformOwner();
    owner.m_transport.Sync([&] {
        const ImGuiContextScope scope(owner.m_renderContext.get());
        owner.m_destroyWindow(viewport);
    });
}

void ThreadedImGuiRenderer::ResizePlatformWindow(ImGuiViewport* viewport, ImVec2 size)
{
    // OS ウィンドウの大きさの変更を、描画スレッドへ転送して完了を待つ。作成と同じ形。
    auto& owner = PlatformOwner();
    owner.m_transport.Sync([&] {
        const ImGuiContextScope scope(owner.m_renderContext.get());
        owner.m_resizeWindow(viewport, size);
    });
}

size_t ThreadedImGuiRenderer::TextureKeyHash::operator()(const TextureKey& key) const
{
    // テクスチャ ID の検索キーのハッシュ。各項目を別のビット位置にずらして混ぜ、似たキーが同じ値になりにくくする。
    return std::hash<const void*>{}(key.resources) ^ static_cast<size_t>(key.id)
        ^ (static_cast<size_t>(key.generation) << 1) ^ (static_cast<size_t>(key.slot) << 17)
        ^ (static_cast<size_t>(key.target) << 25);
}

} // namespace fbzz::renderer
