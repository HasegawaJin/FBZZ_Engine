/// @file    OwnedImGuiDrawData.cpp
/// @brief   ImGui 描画データの所有コピーの実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "OwnedImGuiDrawData.hpp"
#include "ImGuiContextScope.hpp"
#include <cstring>

namespace fbzz::renderer {

void OwnedImGuiDrawData::Copy(const ImDrawData& source)
{
    // ImGui (デバッグ UI ライブラリ) が作った描画データ (ImDrawData: 頂点・インデックス・描画コマンドの一覧) を、自分が所有するコピーとして作り直す。
    // UI を作るスレッドと描画を実行するスレッドが別で、元のデータは次のフレームの UI 構築で書き換わるため、その前に複製しておく。
    // 呼ばれる時期: UI の 1 フレーム分の構築が終わり、描画スレッドへ渡す直前。
    // 配列などの確保済みメモリは使い回し、毎フレームの確保を減らす。
    // 複製の一時確保を UI 側の確保数に数えさせないため、この間だけ ImGui の context (UI 状態の入れ物) を「無し」にする。
    // こうしておくと、リーク検査が誤って「未解放」と見なすのを防げる。破棄も別スレッドの context 外で行う。
    const ImGuiContextScope scope(nullptr);
    // 画面上の位置・サイズ・拡大率・頂点数・インデックス数など、描画データ全体の基本情報をそのまま写す。
    data.Valid = source.Valid;
    data.TotalIdxCount = source.TotalIdxCount;
    data.TotalVtxCount = source.TotalVtxCount;
    data.DisplayPos = source.DisplayPos;
    data.DisplaySize = source.DisplaySize;
    data.FramebufferScale = source.FramebufferScale;
    // ビューポート (描画先ウィンドウの情報) もコピーして、自前のデータから参照させる。元が無ければ空の値にする。
    // 条件演算子で値コピーすると、所有権を持つ一時オブジェクトができ、その破棄時に借り物のバックエンド userdata で assert が出るため、if / else で代入している。
    if (source.OwnerViewport) {
        viewport = *source.OwnerViewport;
    }
    else {
        viewport = ImGuiViewport{};
    }
    // コピー側のビューポートと描画データが、元ではなくコピー同士で指し合うようにつなぎ直す。
    viewport.DrawData = &data;
    data.OwnerViewport = &viewport;
    // テクスチャの一覧はここでは持たず null にする。各描画コマンドに入っているテクスチャ ID を使う。
    data.Textures = nullptr;
    // 描画コマンドリスト (ImGui のウィンドウなどの単位で分かれた描画命令の束) の数だけ入れ物を用意し、1 つずつ複製する。
    data.CmdLists.resize(source.CmdLists.Size);
    for (int index = 0; index < source.CmdLists.Size; ++index) {
        const auto* sourceList = source.CmdLists[index];
        // 前フレームまでに作った複製用リストが足りない時だけ新しく作り、足りていれば使い回して確保の回数を減らす。
        if (static_cast<size_t>(index) == lists.size()) {
            lists.emplace_back(sourceList->CloneOutput());
        }
        auto& list = *lists[index];
        // 描画命令・インデックス (頂点の並び順)・頂点の 3 種類の配列を中身ごとコピーする。GPU へ渡す頂点データの本体になる。
        CopyBuffer(list.CmdBuffer, sourceList->CmdBuffer);
        CopyBuffer(list.IdxBuffer, sourceList->IdxBuffer);
        CopyBuffer(list.VtxBuffer, sourceList->VtxBuffer);
        // 描画フラグも写す。
        list.Flags = sourceList->Flags;
        // 各描画命令のテクスチャ参照を、ImTextureRef (新しい ImGui のテクスチャ指定方式) の形に作り直す。
        for (auto& command : list.CmdBuffer) {
            command.TexRef = ImTextureRef(command.GetTexID());
        }
        data.CmdLists[index] = &list;
    }
    // 最後に、コマンドリストの総数をデータ本体へ反映して、描画データとして整合した状態にする。
    data.CmdListsCount = data.CmdLists.Size;
}

} // namespace fbzz::renderer
