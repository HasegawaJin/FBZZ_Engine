/// @file    MaterialAuthoring.hpp
/// @brief   テストが材質スロットへ解決済みの参照を結び付けるための、本番と同じ編集経路の呼び出し口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <TestKit/TestKit.hpp>
#include <Engine/Asset/Material/MaterialAuthoringState.hpp>
#include <string>

namespace fbzz::testkit {

/// @brief 材質アセットのハンドルだけを、パスを変えずにスロットへ結び付ける。
/// @param[in,out] owner BeginAuthoringEdit を持つ材質スロットまたはコンポーネント。
/// @param[in] handle 結び付ける材質アセットのハンドル。
/// @note 本番の SetMaterialPath と同じく BeginAuthoringEdit と Commit で公開する。
template<typename Owner, typename Handle>
void BindMaterialAsset(Owner& owner, const Handle& handle)
{
    auto edit = owner.BeginAuthoringEdit();
    edit.Draft().materialAsset = handle;
    EXPECT_NE(edit.Commit(owner), asset::detail::MaterialAuthoringCommitResult::CONFLICT);
}

/// @brief 材質アセットのパスとハンドルを同時にスロットへ結び付ける。
/// @param[in,out] owner BeginAuthoringEdit を持つ材質スロットまたはコンポーネント。
/// @param[in] path 材質アセットのパス。
/// @param[in] handle パスから解決済みの材質アセットのハンドル。
template<typename Owner, typename Handle>
void BindMaterialReference(Owner& owner, std::string path, const Handle& handle)
{
    auto edit = owner.BeginAuthoringEdit();
    edit.Draft().materialPath = std::move(path);
    edit.Draft().materialAsset = handle;
    EXPECT_NE(edit.Commit(owner), asset::detail::MaterialAuthoringCommitResult::CONFLICT);
}

} // namespace fbzz::testkit
