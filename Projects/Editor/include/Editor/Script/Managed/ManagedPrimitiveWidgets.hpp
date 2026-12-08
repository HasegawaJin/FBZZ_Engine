/// @file    ManagedPrimitiveWidgets.hpp
/// @brief   Managed の Scene と DataAsset の設定で共有する、プリミティブの厳密な表示。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#pragma once
namespace fbzz::editor {
struct ImGuiReflector;
class OpData;
/// @return False for nonnumeric/nonfinite input, leaving output unchanged; integer tokens are converted explicitly.
bool TryReadManagedPrimitiveReal(const OpData& value, double& output);
/// @return True for a numeric/enum schema; candidate validation remains in the shared Host settings transaction.
/// @note I64 / U64 / decimal は正規の文字列を保ち、char は UInt16 のコード単位のままにする。
bool DrawManagedPrimitive(ImGuiReflector& ui, const char* label, const OpData& schema, OpData& value);
}
