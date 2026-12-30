/// @file    DX12ObjectNaming.hpp
/// @brief   D3D12 のオブジェクト (キュー・リスト・ヒープ・資源・PSO) へ、調査道具が表示する名前を付ける。
/// @author  Hasegawa Jin
/// @date    2026-12-30
/// @note 名前は Release でも付ける。GPU クラッシュの記録 (DRED) と PIX は、配布したビルドでも同じ名前を読む。
#pragma once
#include <cstdint>
#include <string_view>

struct ID3D12Object;

namespace fbzz::renderer {

/// @brief オブジェクトに名前を付ける。前の名前は上書きする。
/// @param[in] object 名前を付ける相手。nullptr なら何もしない。
/// @param[in] name UTF-8 の名前。空なら何もしない。
/// @note どのスレッドから呼んでもよい。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12object-setname ID3D12Object::SetName
void SetObjectName(ID3D12Object* object, std::string_view name);

/// @brief 同じ役割のオブジェクトが並ぶとき、名前の後ろに番号を付ける ("BackBuffer 1" など)。
/// @param[in] object 名前を付ける相手。nullptr なら何もしない。
/// @param[in] name UTF-8 の名前。
/// @param[in] index 並びの中の番号。
void SetIndexedObjectName(ID3D12Object* object, std::string_view name, uint32_t index);

/// @brief 資源の一部や付属物に「元の名前 + 役割」の名前を付ける ("SceneColor Depth" など)。
/// @param[in] object 名前を付ける相手。nullptr なら何もしない。
/// @param[in] owner 元の資源の名前。空なら何もしない。
/// @param[in] role 役割。
void SetPartObjectName(ID3D12Object* object, std::string_view owner, std::string_view role);

} // namespace fbzz::renderer
