/// @file    DataAssetFactory.hpp
/// @brief   DataAssetRegistry が保存された型名から DataAsset 実体を復元するための型レジストリ。
/// @author  Hasegawa Jin
/// @date    2026-07-01

/// @note Engine 組み込みの DataAsset 型だけを型名キーで生成する。C# 側の型は登録しない。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/Data/DataAsset.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <vector>

namespace fbzz::asset {

namespace detail {

/// @note 生成時に得た実体のポインターと変換関数。保持期間は CreatedDataAsset の所有権に従う。
struct NativeDataAssetType {
    void* instance = nullptr; ///< 生成された具体型の実体への非所有ポインター。asset の寿命に従う。
    void* (*query)(void*, const std::type_info&) = nullptr;
};

struct CreatedDataAsset {
    std::unique_ptr<DataAsset> asset; ///< 型レジストリーから生成した DataAsset の所有ポインター。
    NativeDataAssetType nativeType; ///< 所有実体を要求型へ照合・変換するための実体参照と問合せ関数。
};

/// @brief 型名からデータアセットを作る。
/// @param[in] typeName 登録済みの型名。
[[nodiscard]] CreatedDataAsset CreateDataAsset(const std::string& typeName);

}

/// @brief Engine 組み込みの DataAsset 型を型名で管理するレジストリ。
/// @note 登録は Engine 内の静的初期化 (FBZZ_REGISTER_BUILTIN_DATA_ASSET) だけで行い、実行中に外さない。
/// @note 未登録の型名 (旧 native 型など) の .fzdata は DataAssetRegistry が型名つきで警告し、読込を失敗させる。
class DataAssetFactory {
public:
    /// @brief Engine 組み込みの型を登録する。
    /// @note 基底として参照する型を Bases に列挙する。T から各基底へ公開かつ曖昧でない変換が必要。
    /// @return 登録できたとき true。型名が空のとき false。
    template<typename T, typename... Bases>
    static bool RegisterBuiltin()
    {
        return RegisterNative(T::TYPE_NAME, &CreateNative<T, Bases...>);
    }

    /// @brief 型名からデータアセットを作る。
    /// @param[in] typeName 登録済みの型名。
    /// @return 生成した実体。未登録なら null。
    FBZZ_ENGINE_API static std::unique_ptr<DataAsset> Create(const std::string& typeName);
    /// @brief 登録済みの型名の一覧を返す。
    FBZZ_ENGINE_API static std::vector<std::string> RegisteredTypeNames();

    /// @note 登録内容が変わるたびに進む世代番号。
    /// @note DataAssetRegistry が「生成に失敗した型をもう一度試す価値があるか」の判定に使う。
    FBZZ_ENGINE_API static std::uint64_t RegistrationEpoch();

private:
    using NativeFactory = detail::CreatedDataAsset (*)();

    FBZZ_ENGINE_API static bool RegisterNative(const std::string& typeName, NativeFactory factory);

    template<typename T, typename... Bases>
    static void* QueryNativeType(void* original, const std::type_info& requestedType)
    {
        auto* instance = static_cast<T*>(original);
        if (requestedType == typeid(T)) {
            return instance;
        }
        const std::array<std::pair<const std::type_info*, void*>, sizeof...(Bases)> bases{{
            {&typeid(Bases), static_cast<Bases*>(instance)}...
        }};
        for (const auto& [type, address] : bases) {
            if (requestedType == *type) {
                return address;
            }
        }
        return nullptr;
    }

    template<typename T, typename... Bases>
    static detail::CreatedDataAsset CreateNative()
    {
        static_assert(std::is_convertible_v<T*, DataAsset*>);
        static_assert((std::is_convertible_v<T*, Bases*> && ...));
        auto asset = std::make_unique<T>();
        auto* instance = asset.get();
        // 所有権を消去する前の T* から変換するため、仮想基底や多重継承でも部分オブジェクトを調整できる。
        return {std::move(asset), {instance, &QueryNativeType<T, Bases...>}};
    }
};

}

#define FBZZ_DATA_ASSET_FACTORY_CONCAT_INNER(a, b) a##b
#define FBZZ_DATA_ASSET_FACTORY_CONCAT(a, b) FBZZ_DATA_ASSET_FACTORY_CONCAT_INNER(a, b)

/// @brief Engine 組み込みの DataAsset 型を静的登録するマクロ。Engine 内の `.cpp` 専用。
#define FBZZ_REGISTER_BUILTIN_DATA_ASSET(...) \
    namespace { \
        [[maybe_unused]] const bool FBZZ_DATA_ASSET_FACTORY_CONCAT(s_fbzzBuiltinDataAssetRegistered_, __COUNTER__) = []() { \
            ::fbzz::asset::DataAssetFactory::RegisterBuiltin<__VA_ARGS__>(); \
            return true; \
        }(); \
    }
