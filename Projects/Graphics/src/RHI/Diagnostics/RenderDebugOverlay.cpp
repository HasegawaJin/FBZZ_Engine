/// @file    RenderDebugOverlay.cpp
/// @brief   主要 RT サムネイル (HDR/LDR/GBuffer) とパスタイミングを表示するデバッグオーバーレイ。
/// @author  Hasegawa Jin
/// @date    2026-05-28
/// @note 呼び出しタイミングの分離について:
/// @note DX12 の GetImTextureID は、開いているフレームのコマンドリストへ「読み取り状態への遷移バリア」を記録し、ImGui 用ヒープへディスクリプターをコピーする。
/// @note 描画パスの記録中に呼ぶと、そのパスが書き込み中の RT の状態を変えてしまう。
/// @note そのため RenderSystem では UpdateSnapshot() でハンドルだけ保存し、
/// @note 描画の記録が終わった後の ImGui フレーム内で DrawIfEnabled() を呼ぶ 2 ステップ構成にしている。
#include <Graphics/RHI/Diagnostics/RenderDebugOverlay.hpp>
#include <bit>
#include <cmath>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>

#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <imgui.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace fbzz::renderer {

/// @note 静的スナップショット
/// @note UpdateSnapshot() で書き込み、DrawIfEnabled() で読み出す。
/// @note RenderSystem が GPU 実行中に書き、ImGui フレーム内で読む設計なので
/// @note シングルスレッド前提 (エンジン全体のスレッドモデルに準拠)。

namespace {

// 描画デバッグオーバーレイが表示するデータの保管場所 (最新の統計と、表示するかどうか)。
struct StoredState {
    RenderDebugOverlay::Snapshot snap;  ///< 最新の統計スナップショット。
    bool enabled = false;  ///< オーバーレイを表示するか。
};
StoredState s_state;

} // namespace (closed after Draw impl)

// 描画側が、最新の統計と表示の有無を保存する。描画中に呼ばれ、画面への実際の描画は DrawIfEnabled が後で行う。
void RenderDebugOverlay::UpdateSnapshot(const Snapshot& snapshot, bool enabled)
{
    s_state.snap    = snapshot;
    s_state.enabled = enabled;
}

// 最後に保存された統計を返す。
const RenderDebugOverlay::Snapshot& RenderDebugOverlay::GetLastSnapshot()
{
    return s_state.snap;
}

// 表示が有効なら、保存された統計をウィンドウとして描く。ImGui のフレームの中で呼ぶ。無効なら何もしない。
// デバッグウィンドウを描く。上段に HDR・LDR・GBuffer のサムネイル、下段にパスごとの CPU / GPU 時間の棒グラフを並べる。
void RenderDebugOverlay::DrawIfEnabled(IImGuiRenderer& imguiRenderer, ResourceManager& resources)
{
    if (!s_state.enabled) {
        return;
    }
    Draw(imguiRenderer, resources, s_state.snap);
}

namespace {

/// @note サムネイルの幅 (px)。高さはスクリーンのアスペクト比から算出する。
// 以下の 3 つはウィンドウ内の寸法 (ピクセル)。サムネイルの幅、棒グラフの最大幅、棒の高さ。
constexpr float THUMB_W = 200.0f;

/// @note タイミングバーチャートの最大幅 (px)。最長パスがこの幅になるよう正規化する。
constexpr float BAR_MAX_W = 180.0f;

/// @note バーの高さ (px)。
constexpr float BAR_H = 12.0f;

/// @note ImTextureID へ変換するヘルパー。GetImTextureID が返す void* を ImGui が要求する型に合わせる。
/// @note reinterpret_cast を uintptr_t 経由で行うことで、ポインタ幅の差異を吸収する。
// 描画器が返す void* のテクスチャ ID を、ImGui が受け取る型へ変換する。
ImTextureID ToImTexID(void* ptr)
{
    // ImTextureID はこのプロジェクトでは整数型として定義されているため static_cast を使う。
    // ViewportPanel.cpp と同様のパターン。
    return static_cast<ImTextureID>(std::bit_cast<uintptr_t>(ptr));
}

/// 表示する描画先 1 枚ぶん (ラベルと ImGui のテクスチャ ID)。
struct ResolvedSlot {
    const char* label;  ///< 表示ラベル。
    ImTextureID texID = 0;  ///< ImGui のテクスチャ ID。
};

/// @brief 上段: 取得できたサムネイルを横に並べる。無ければ代わりに文言を出す。
void DrawThumbnails(const ResolvedSlot* slots, int count, float thumbH)
{
    if (count > 0) {
        for (int i = 0; i < count; ++i) {
            if (i > 0) {
                ImGui::SameLine(0.0f, 16.0f);
            }
            const auto& slot = slots[i];

            ImGui::BeginGroup();
            ImGui::TextUnformatted(slot.label);
            ImGui::Image(slot.texID, { THUMB_W, thumbH });

            // ホバー時に拡大プレビューをツールチップとして表示する。
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                ImGui::Image(slot.texID, { THUMB_W * 2.5f, thumbH * 2.5f });
                ImGui::EndTooltip();
            }

            ImGui::EndGroup();
        }
    } else {
        ImGui::TextDisabled("No render targets available.");
    }
}

/// @brief 下段: パスごとの CPU 時間の棒と数値を描く。GPU 時間が取れるパスは並べて出し、同名のパスが複数あれば赤い棒と [DUP] で目立たせる。
void DrawPassTimings(const RenderDebugOverlay::Snapshot& snapshot)
{
    ImGui::Separator();
    ImGui::TextUnformatted("Pass timings  [CPU | GPU]");
    if (snapshot.gpuProfiler.available && !snapshot.gpuProfiler.passes.empty()) {
        ImGui::TextDisabled("GPU source frame %llu / view %llu%s",
            static_cast<unsigned long long>(snapshot.gpuProfiler.passes.front().metadata.applicationFrameSerial),
            static_cast<unsigned long long>(snapshot.gpuCurrentView.viewId),
            snapshot.gpuProfiler.complete ? "" : " [partial]");
    } else {
        ImGui::TextDisabled("GPU unavailable");
    }
    ImGui::Spacing();

    // GPU 時間を名前引きできるよう map に変換する。
    // GPU 時間は名前が 1 つだけのパスに限り、名前から引ける表にする (同名が複数あると、どれの時間か決められない)。
    std::unordered_map<std::string, double> gpuMap;
    std::unordered_map<std::string, int> gpuNameCount;
    for (const auto& [name, ms] : snapshot.gpuPassTimings) {
        ++gpuNameCount[name];
    }
    for (const auto& [name, ms] : snapshot.gpuPassTimings) {
        if (gpuNameCount[name] == 1) {
            gpuMap[name] = ms;
        }
    }

    // 最長パスを 1.0 として正規化する。
    // 棒の長さを揃えるため、一番長い CPU 時間を基準 (1.0) にする。すべて 0 以下なら 1 にして 0 での割り算を避ける。
    double maxMs = 0.0;
    for (const auto& [name, ms] : snapshot.passTimings) {
        maxMs = std::max(maxMs, ms);
    }
    if (maxMs <= 0.0) {
        maxMs = 1.0;
    }

    // 同名パスが複数あれば警告色で強調する (Editor が Scene/Game 両方から同一パスを呼ぶ等)。
    std::unordered_map<std::string, int> nameCount;
    for (const auto& [name, ms] : snapshot.passTimings) {
        ++nameCount[name];
    }

    // パスごとに 1 行ずつ、CPU 時間の棒と数値を描く。同名のパスが複数あれば、赤い棒と [DUP] で目立たせる。
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    for (const auto& [name, ms] : snapshot.passTimings) {
        const bool isDup = nameCount[name] > 1;

        const ImVec2 cursor = ImGui::GetCursorScreenPos();

        // CPU バー (重複=赤、通常=青)
        const float cpuW = static_cast<float>(ms / maxMs) * BAR_MAX_W;
        drawList->AddRectFilled(cursor,
                                { cursor.x + cpuW, cursor.y + BAR_H },
                                isDup ? IM_COL32(255, 80, 80, 200)
                                      : IM_COL32(80, 160, 255, 200));
        ImGui::Dummy({ BAR_MAX_W + 8.0f, BAR_H });
        ImGui::SameLine();

        auto gpuIt = gpuMap.find(name);
        if (isDup) {
            const ImVec4 red{ 1.0f, 0.35f, 0.35f, 1.0f };
            ImGui::TextColored(red, "%-20s  CPU %.3f ms  [DUP]", name.c_str(), ms);
        } else {
            if (gpuIt != gpuMap.end()) {
                ImGui::Text("%-20s  CPU %.3f ms  GPU %.3f ms",
                            name.c_str(), ms, gpuIt->second);
            } else {
                ImGui::Text("%-20s  CPU %.3f ms", name.c_str(), ms);
            }
        }
    }
}

} // namespace

void RenderDebugOverlay::Draw(IImGuiRenderer& imguiRenderer, ResourceManager& resources,
                              const Snapshot& snapshot)
{
    // アスペクト比を元に高さを決める。解像度が未設定なら 16:9 をフォールバックとする。
    // サムネイルの高さを、画面の縦横比から決める。
    const float thumbH = (snapshot.width > 0 && snapshot.height > 0)
        ? THUMB_W * (static_cast<float>(snapshot.height) / static_cast<float>(snapshot.width))
        : THUMB_W * 9.0f / 16.0f;

    // GetImTextureID は呼ぶたびに遷移バリアの記録とディスクリプターの引き当てを行うため、
    // 表示ループの中で繰り返し呼ばず、1 回だけ呼んで ImTextureID を控えてから ImGui に渡す。
    // テクスチャ ID の取得は 1 回だけにして、結果を配列に溜めてから描く。
    ResolvedSlot resolved[3];
    int validSlotCount = 0;

    // 描画先が有効で、ImGui 用のテクスチャ ID が取れたときだけ、表示する枠として追加する。
    auto tryResolve = [&](const char* label, const ResourceHandle<RenderTargetTag>& rt) {
        if (!rt.IsValid()) {
            return;
        }
        void* rawID = imguiRenderer.GetImTextureID(rt, resources, 0);
        if (!rawID) {
            return;
        }
        resolved[validSlotCount++] = { label, ToImTexID(rawID) };
    };
    tryResolve("HDR",     snapshot.hdrRT);
    tryResolve("LDR",     snapshot.ldrRT);
    tryResolve("GBuffer", snapshot.gbufferRT);

    // ウィンドウの初期サイズを、サムネイルの数と棒グラフの行数から求める。以降はユーザーが変えられる (初回だけ設定)。
    const float timingH = snapshot.passTimings.empty()
        ? 0.0f
        : static_cast<float>(snapshot.passTimings.size()) * (BAR_H + 4.0f) + 30.0f;
    const float initW = validSlotCount > 0
        ? THUMB_W * static_cast<float>(validSlotCount) + 16.0f * static_cast<float>(validSlotCount - 1) + 20.0f
        : 300.0f;
    const float initH = thumbH + 36.0f + timingH;

    // ウィンドウの大きさと背景の透け具合を決めて、ウィンドウを開く。
    ImGui::SetNextWindowSize({ initW, initH }, ImGuiCond_Once);
    ImGui::SetNextWindowBgAlpha(0.90f);
    ImGui::Begin("Render Debug##passvwr", nullptr, ImGuiWindowFlags_NoScrollbar);

    // 上段: 取得できたサムネイルを横に並べる。無ければ代わりに文言を出す。
    DrawThumbnails(resolved, validSlotCount, thumbH);

    // 下段: パス CPU / GPU タイミングバーチャート
    if (!snapshot.passTimings.empty()) {
        DrawPassTimings(snapshot);
    }

    ImGui::End();
}

} // namespace fbzz::renderer
