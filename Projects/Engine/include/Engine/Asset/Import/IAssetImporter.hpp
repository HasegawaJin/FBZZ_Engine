/// @file    IAssetImporter.hpp
/// @brief   ランタイムアセットローダーの基底インターフェース。
/// @author  Hasegawa Jin
/// @date    2026-06-18
///
/// AssetManager が内部で使う。Load<T> の特殊化が型ごとにディスパッチする。
#pragma once
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::asset {

template<typename T>
class IAssetImporter {
public:
    virtual ~IAssetImporter() = default;

    /// absPath: 絶対ファイルパス。失敗時は nullptr を返す。例外は使わない。
    /// resources: GPU アップロードが必要な型のみ使用（不要な型では nullptr も可）
    [[nodiscard]] virtual std::unique_ptr<T> Import(
        const std::string&         absPath,
        renderer::ResourceManager* resources) = 0;
};

} // namespace fbzz::asset
