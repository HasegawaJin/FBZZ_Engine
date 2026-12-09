/// @file    RenderResourceRegistry.hpp
/// @brief   論理名 → 実ハンドルの対応表 (1 フレームぶんの束縛)。グラフの実行側が使う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 元は PassResources.hpp にあった。名前を唯一の正本にする方針は PassResources.hpp を参照。
#pragma once

#include <Graphics/RHI/Resources/ResourceHandle.hpp>

#include <string>
#include <string_view>
#include <unordered_map>

namespace fbzz::renderer {

/// @note 名前 → 実ハンドルの対応表。1 フレームぶんの «今この名前が指している実体»。
/// @note 名前で持つ理由: グラフへ申告するのも名前なので、両者を同じ鍵で引けば «申告したのに
/// @note 別の実体を束縛する» が構造的に起きなくなる。
class RenderResourceRegistry {
public:
    /// @brief 束縛をすべて消す。
    void Clear()
    {
        m_targets.clear();
        m_textures.clear();
        m_buffers.clear();
        m_structuredBuffers.clear();
        m_accelerationStructures.clear();
    }

    /// @brief 名前にレンダーターゲットを束縛する。
    /// @param[in] name リソース名。
    /// @param[in] handle 束縛するハンドル。同名の束縛は上書きする。
    void BindTarget(std::string_view name, renderer::ResourceHandle<renderer::RenderTargetTag> handle)
    {
        m_targets[std::string(name)] = handle;
    }

    /// @brief 名前にテクスチャを束縛する。
    /// @param[in] name リソース名。
    /// @param[in] handle 束縛するハンドル。同名の束縛は上書きする。
    void BindTexture(std::string_view name, renderer::ResourceHandle<renderer::TextureTag> handle)
    {
        m_textures[std::string(name)] = handle;
    }

    /// @brief 名前にバッファを束縛する。
    /// @param[in] name リソース名。
    /// @param[in] handle 束縛するハンドル。同名の束縛は上書きする。
    void BindBuffer(std::string_view name, renderer::ResourceHandle<renderer::BufferTag> handle)
    {
        m_buffers[std::string(name)] = handle;
    }

    /// @brief 名前に構造化バッファを束縛する。
    /// @param[in] name リソース名。
    /// @param[in] handle 束縛するハンドル。同名の束縛は上書きする。
    void BindStructuredBuffer(std::string_view name,
                              renderer::ResourceHandle<renderer::StructuredBufferTag> handle)
    {
        m_structuredBuffers[std::string(name)] = handle;
    }

    /// @brief 名前に加速構造を束縛する。
    /// @param[in] name リソース名。
    /// @param[in] handle 束縛するハンドル。同名の束縛は上書きする。
    void BindAccelerationStructure(std::string_view name,
                                   renderer::ResourceHandle<renderer::AccelerationStructureTag> handle)
    {
        m_accelerationStructures[std::string(name)] = handle;
    }

    /// @brief 名前に束縛されたレンダーターゲットを返す。
    /// @param[in] name リソース名。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::RenderTargetTag>
    Target(std::string_view name) const
    {
        return Lookup(m_targets, name);
    }

    /// @brief 名前に束縛されたテクスチャを返す。
    /// @param[in] name リソース名。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::TextureTag>
    Texture(std::string_view name) const
    {
        return Lookup(m_textures, name);
    }

    /// @brief 名前に束縛されたバッファを返す。
    /// @param[in] name リソース名。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::BufferTag>
    Buffer(std::string_view name) const
    {
        return Lookup(m_buffers, name);
    }

    /// @brief 名前に束縛された構造化バッファを返す。
    /// @param[in] name リソース名。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::StructuredBufferTag>
    StructuredBuffer(std::string_view name) const
    {
        return Lookup(m_structuredBuffers, name);
    }

    /// @brief 名前に束縛された加速構造を返す。
    /// @param[in] name リソース名。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::AccelerationStructureTag>
    AccelerationStructure(std::string_view name) const
    {
        return Lookup(m_accelerationStructures, name);
    }

    /// @note 束縛済みの名前を走査する。
    /// @note 引きだけでなく走査も要る理由: 診断側は «どの名前が差さっているか» を知る術が無く、
    /// @note 見たいリソース名を手で書き写すしかなかった (写した一覧は必ず本体と食い違う)。
    /// @note 走査順は unordered_map の内部順。表示する側が並べ替えること。
    template<typename Fn>
    void ForEachTarget(Fn&& fn) const
    {
        Each(m_targets, fn);
    }

    /// @brief 束縛済みのテクスチャを (名前, ハンドル) の組で走査する。
    /// @tparam Fn (名前, ハンドル) を受ける呼び出し可能オブジェクト。
    template<typename Fn>
    void ForEachTexture(Fn&& fn) const
    {
        Each(m_textures, fn);
    }

    /// @brief 束縛済みのバッファを (名前, ハンドル) の組で走査する。
    /// @tparam Fn (名前, ハンドル) を受ける呼び出し可能オブジェクト。
    template<typename Fn>
    void ForEachBuffer(Fn&& fn) const
    {
        Each(m_buffers, fn);
    }

    /// @brief 束縛済みの構造化バッファを (名前, ハンドル) の組で走査する。
    /// @tparam Fn (名前, ハンドル) を受ける呼び出し可能オブジェクト。
    template<typename Fn>
    void ForEachStructuredBuffer(Fn&& fn) const
    {
        Each(m_structuredBuffers, fn);
    }

    /// @brief 束縛済みの加速構造を (名前, ハンドル) の組で走査する。
    /// @tparam Fn (名前, ハンドル) を受ける呼び出し可能オブジェクト。
    template<typename Fn>
    void ForEachAccelerationStructure(Fn&& fn) const
    {
        Each(m_accelerationStructures, fn);
    }

private:
    /// @brief 名前で表を引く。未束縛なら無効なハンドル。
    template<typename Map>
    [[nodiscard]] static typename Map::mapped_type Lookup(const Map& map, std::string_view name)
    {
        const auto it = map.find(std::string(name));
        return it == map.end() ? typename Map::mapped_type{} : it->second;
    }

    /// @brief 表の (名前, ハンドル) を 1 組ずつ fn へ渡す。
    template<typename Map, typename Fn>
    static void Each(const Map& map, Fn& fn)
    {
        for (const auto& [name, handle] : map) {
            fn(name, handle);
        }
    }

    std::unordered_map<std::string, renderer::ResourceHandle<renderer::RenderTargetTag>> m_targets; ///< 論理名から現在の描画ターゲットを引く登録表。
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::TextureTag>>      m_textures; ///< 論理名から現在のテクスチャを引く登録表。
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::BufferTag>> m_buffers; ///< 論理名から現在のバッファを引く登録表。
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::StructuredBufferTag>> m_structuredBuffers; ///< 論理名から現在の構造化バッファを引く登録表。
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::AccelerationStructureTag>> m_accelerationStructures; ///< 論理名から現在のレイ追跡用加速構造を引く登録表。
};

} // namespace fbzz::renderer
