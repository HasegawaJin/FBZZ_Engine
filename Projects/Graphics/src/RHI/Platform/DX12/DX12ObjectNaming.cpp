/// @file    DX12ObjectNaming.cpp
/// @brief   D3D12 のオブジェクトへの名前付け。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include "DX12ObjectNaming.hpp"
#include <Core/Util/StringUtils.hpp>
#include <d3d12.h>
#include <string>

namespace fbzz::renderer {

void SetObjectName(ID3D12Object* object, std::string_view name)
{
    if (object == nullptr || name.empty()) {
        return;
    }
    // 名前が付かなくても描画には影響しないので、失敗は無視する。
    static_cast<void>(object->SetName(util::StringUtils::ToWide(std::string(name)).c_str()));
}

void SetIndexedObjectName(ID3D12Object* object, std::string_view name, uint32_t index)
{
    SetObjectName(object, std::string(name) + " " + std::to_string(index));
}

void SetPartObjectName(ID3D12Object* object, std::string_view owner, std::string_view role)
{
    if (owner.empty()) {
        return;
    }
    SetObjectName(object, std::string(owner) + " " + std::string(role));
}

} // namespace fbzz::renderer
