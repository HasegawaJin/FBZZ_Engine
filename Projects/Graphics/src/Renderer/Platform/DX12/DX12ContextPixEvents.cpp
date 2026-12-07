/// @file    DX12ContextPixEvents.cpp
/// @brief   DirectX 12 の PIX GPU イベントの開始・終了。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12Context.hpp"
#include "DX12ContextSupport.hpp"
#include "Commands/DX12FenceCompletion.hpp"
#include <Graphics/Effects/Animation/PreparedSkinning.hpp>
#include <Core/Profiler/FrameTimeline.hpp>

#include "../GpuValidation.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Renderer/Platform/RuntimePackageValidation.hpp>
#include <Core/Util/StringUtils.hpp>
#include "GraphicsRuntimeContract.hpp"
#include <cstring>
#include <cwchar>
#include <algorithm>
#include <iterator>
#include <vector>
#include <pix3.h>
#if defined(FBZZ_GPU_VALIDATION)
#include <d3d12sdklayers.h>
#endif

namespace fbzz::renderer {

using dx12_context_detail::EmitPixEvent;

uint64_t DX12Context::BeginPixEvent(ID3D12GraphicsCommandList* commands,
                                   std::string_view name, uint64_t color)
{
    if (!commands) {
        return 0;
    }
    const auto emit = [commands](bool begin, uint64_t eventColor, const std::string& eventName) {
        EmitPixEvent(commands, begin, eventColor, eventName);
    };
    if (commands == m_computeList.Get() && IsComputeListOpen()) {
        return m_computePixEvents.Begin(name, color, emit);
    }
    if (commands == m_commandList.Get() && IsFrameOpen()) {
        return m_graphicsPixEvents.Begin(name, color, emit);
    }
    return 0;
}

void DX12Context::EndPixEvent(ID3D12GraphicsCommandList* commands, uint64_t token)
{
    if (!commands || token == 0) {
        return;
    }
    const auto emit = [commands](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(commands, begin, color, name);
    };
    if (commands == m_computeList.Get()) {
        m_computePixEvents.End(token, emit);
    }
    else if (commands == m_commandList.Get()) {
        m_graphicsPixEvents.End(token, emit);
    }
}

} // namespace fbzz::renderer
