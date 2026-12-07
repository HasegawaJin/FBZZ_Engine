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
    // clone の一時確保を UI context の未解放数に加算しない。破棄も別スレッドの context 外で行う。
    const ImGuiContextScope scope(nullptr);
    data.Valid = source.Valid;
    data.TotalIdxCount = source.TotalIdxCount;
    data.TotalVtxCount = source.TotalVtxCount;
    data.DisplayPos = source.DisplayPos;
    data.DisplaySize = source.DisplaySize;
    data.FramebufferScale = source.FramebufferScale;
    // A conditional value-copy creates an owning temporary whose destructor asserts on borrowed backend userdata.
    if (source.OwnerViewport) {
        viewport = *source.OwnerViewport;
    }
    else {
        viewport = ImGuiViewport{};
    }
    viewport.DrawData = &data;
    data.OwnerViewport = &viewport;
    data.Textures = nullptr;
    data.CmdLists.resize(source.CmdLists.Size);
    for (int index = 0; index < source.CmdLists.Size; ++index) {
        const auto* sourceList = source.CmdLists[index];
        if (static_cast<size_t>(index) == lists.size()) {
            lists.emplace_back(sourceList->CloneOutput());
        }
        auto& list = *lists[index];
        CopyBuffer(list.CmdBuffer, sourceList->CmdBuffer);
        CopyBuffer(list.IdxBuffer, sourceList->IdxBuffer);
        CopyBuffer(list.VtxBuffer, sourceList->VtxBuffer);
        list.Flags = sourceList->Flags;
        for (auto& command : list.CmdBuffer) {
            command.TexRef = ImTextureRef(command.GetTexID());
        }
        data.CmdLists[index] = &list;
    }
    data.CmdListsCount = data.CmdLists.Size;
}

} // namespace fbzz::renderer
