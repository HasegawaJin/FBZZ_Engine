/// @file    SharedMeshContent.hpp
/// @brief   メッシュの配列と、GPU バッファの読み返しが、同じ中身を共有しているかを調べる。
/// @author  Hasegawa Jin
/// @date    2026-12-25
#pragma once
#include <Graphics/RHI/Geometry/SharedArray.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <gtest/gtest.h>
#include <cstring>
#include <vector>

namespace fbzz::testkit {

/// @brief buffer が values と同じ配列を読んでいて、values を書き換えても buffer の内容は変わらないことを確かめる。
/// @param[in] buffer values の全体から作ったバッファ。
/// @param[in,out] values 調べる配列。中身を書き換えるので、呼んだ後は使わない。
/// @note 誰かと共有している間だけ、Edit は別の番地へ移る。共有しているかどうかは、これで見分ける。
template<typename T>
void ExpectBufferSharesTheArray(const renderer::IBuffer* buffer, renderer::SharedArray<T>& values)
{
    ASSERT_NE(buffer, nullptr);
    ASSERT_FALSE(values.empty());
    const std::vector<T> before = values.Values();
    const T* const shared = values.data();

    values.Edit().assign(before.size(), T{});

    EXPECT_NE(values.data(), shared) << "バッファが自分のコピーを持ったままで、配列を共有していない";
    std::vector<T> read(before.size());
    ASSERT_TRUE(buffer->CopyData(0, read.size() * sizeof(T), read.data()));
    EXPECT_EQ(std::memcmp(read.data(), before.data(), read.size() * sizeof(T)), 0);
}

} // namespace fbzz::testkit
