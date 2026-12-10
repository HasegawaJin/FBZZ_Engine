/// @file    ManagedProxyTable.hpp
/// @brief   Script の Proxy へ転送する selector の表と、その実行文脈を共通にする。
/// @author  Hasegawa Jin
/// @date    2026-12-10
#pragma once
#include "ManagedServiceRoutes.hpp"
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <utility>

namespace fbzz::scene::managed_detail {

/// 整数引数の検証方式。PLAIN は整数 0 を要求し、INT は int に収まる値、BOOL は 0 か 1 を受ける。
enum class ProxyArgs : uint8_t { PLAIN, INT, BOOL };

/// Proxy サービス 1 回分の実行文脈。表の各項目が使う入出力と Proxy を束ねる。
template<class Proxy>
struct ProxyCall {
    Proxy proxy;
    GameObject& target;
    const ManagedServiceArguments& arguments;
    ManagedServiceResult& output;

    GameObject* Self() const { return &target; }
    const std::string& Text(std::size_t index) const { return arguments.text[index]; }
    float Value(std::size_t index) const { return arguments.values[index]; }
    int64_t Integer() const { return arguments.integer; }
    math::Vector2 Vec2() const { return math::Vector2{arguments.values[0], arguments.values[1]}; }
    math::Vector4 Vec4() const { return math::Vector4{arguments.values[0], arguments.values[1], arguments.values[2], arguments.values[3]}; }
    void OutFloat(float value) { output.values = {value}; }
    template<class T>
    void OutInt(T value) { output.integer = static_cast<int64_t>(value); }
    template<class T>
    void OutText(T&& value) { output.text.emplace_back(std::forward<T>(value)); }
    template<class Vec>
    void OutVec(const Vec& value)
    {
        output.values.clear();
        output.values.push_back(value.x);
        output.values.push_back(value.y);
        if constexpr (requires { value.z; }) {
            output.values.push_back(value.z);
        }
        if constexpr (requires { value.w; }) {
            output.values.push_back(value.w);
        }
    }
};

/// selector ごとの引数の形と処理。flags は読み取りなら 1、書き込みなら 0 (INT / BOOL は常に 0)。
template<class Selector, class Call>
struct ProxyEntry {
    Selector selector;
    ProxyArgs args;
    uint32_t flags;
    uint8_t floatCount;
    uint8_t stringCount;
    void (*run)(Call&);
};

/// 表から selector の項目を探し、整数引数の検証方式に合わせて引数の形を確かめてから実行する。表に無ければ UNSUPPORTED。
template<class Selector, class Call, std::size_t N>
ManagedBridgeStatus RunProxyEntry(const ProxyEntry<Selector, Call> (&table)[N], Call& call, const ManagedBridgeRequest& request)
{
    const auto selector = static_cast<Selector>(request.index);
    for (const auto& entry : table) {
        if (entry.selector != selector) {
            continue;
        }
        const auto action = [&] { entry.run(call); };
        if (entry.args == ProxyArgs::INT) {
            return RunWithIntArgument(request, call.arguments, entry.floatCount, entry.stringCount, action);
        }
        if (entry.args == ProxyArgs::BOOL) {
            return RunWithBoolArgument(request, call.arguments, entry.floatCount, entry.stringCount, action);
        }
        return RunWithArguments(request, call.arguments, entry.flags, entry.floatCount, entry.stringCount, action);
    }
    return ManagedBridgeStatus::UNSUPPORTED;
}

} // namespace fbzz::scene::managed_detail
