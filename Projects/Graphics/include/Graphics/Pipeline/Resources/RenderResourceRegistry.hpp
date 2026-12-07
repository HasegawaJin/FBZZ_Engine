/// @file    RenderResourceRegistry.hpp
/// @brief   論理名 → 実ハンドルの対応表 (1 フレームぶんの束縛)。グラフの実行側が使う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 元は PassResources.hpp にあった。名前を唯一の正本にする方針は PassResources.hpp を参照。
#pragma once

#include <Graphics/Renderer/Resources/ResourceHandle.hpp>

#include <string>
#include <string_view>
#include <unordered_map>

namespace fbzz::renderer {

/// @note 名前 → 実ハンドルの対応表。1 フレームぶんの «今この名前が指している実体»。
/// @note 名前で持つ理由: グラフへ申告するのも名前なので、両者を同じ鍵で引けば «申告したのに
/// @note 別の実体を束縛する» が構造的に起きなくなる。
class RenderResourceRegistry {
public:
    void Clear()
    {
        m_targets.clear();
        m_textures.clear();
        m_buffers.clear();
        m_structuredBuffers.clear();
        m_accelerationStructures.clear();
    }

    void BindTarget(std::string_view name, renderer::ResourceHandle<renderer::RenderTargetTag> handle)
    {
        m_targets[std::string(name)] = handle;
    }

    void BindTexture(std::string_view name, renderer::ResourceHandle<renderer::TextureTag> handle)
    {
        m_textures[std::string(name)] = handle;
    }

    void BindBuffer(std::string_view name, renderer::ResourceHandle<renderer::BufferTag> handle)
    {
        m_buffers[std::string(name)] = handle;
    }

    void BindStructuredBuffer(std::string_view name,
                              renderer::ResourceHandle<renderer::StructuredBufferTag> handle)
    {
        m_structuredBuffers[std::string(name)] = handle;
    }

    void BindAccelerationStructure(std::string_view name,
                                   renderer::ResourceHandle<renderer::AccelerationStructureTag> handle)
    {
        m_accelerationStructures[std::string(name)] = handle;
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::RenderTargetTag>
    Target(std::string_view name) const
    {
        const auto it = m_targets.find(std::string(name));
        return it == m_targets.end() ? renderer::ResourceHandle<renderer::RenderTargetTag>{} : it->second;
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::TextureTag>
    Texture(std::string_view name) const
    {
        const auto it = m_textures.find(std::string(name));
        return it == m_textures.end() ? renderer::ResourceHandle<renderer::TextureTag>{} : it->second;
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::BufferTag>
    Buffer(std::string_view name) const
    {
        const auto it = m_buffers.find(std::string(name));
        return it == m_buffers.end() ? renderer::ResourceHandle<renderer::BufferTag>{} : it->second;
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::StructuredBufferTag>
    StructuredBuffer(std::string_view name) const
    {
        const auto it = m_structuredBuffers.find(std::string(name));
        return it == m_structuredBuffers.end() ? renderer::ResourceHandle<renderer::StructuredBufferTag>{} : it->second;
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::AccelerationStructureTag>
    AccelerationStructure(std::string_view name) const
    {
        const auto it = m_accelerationStructures.find(std::string(name));
        return it == m_accelerationStructures.end() ? renderer::ResourceHandle<renderer::AccelerationStructureTag>{} : it->second;
    }

    /// @note 束縛済みの名前を走査する。
    /// @note 引きだけでなく走査も要る理由: 診断側は «どの名前が差さっているか» を知る術が無く、
    /// @note 見たいリソース名を手で書き写すしかなかった (写した一覧は必ず本体と食い違う)。
    /// @note 走査順は unordered_map の内部順。表示する側が並べ替えること。
    template<typename Fn>
    void ForEachTarget(Fn&& fn) const
    {
        for (const auto& [name, handle] : m_targets) {
            fn(name, handle);
        }
    }

    template<typename Fn>
    void ForEachTexture(Fn&& fn) const
    {
        for (const auto& [name, handle] : m_textures) {
            fn(name, handle);
        }
    }

    template<typename Fn>
    void ForEachBuffer(Fn&& fn) const
    {
        for (const auto& [name, handle] : m_buffers) {
            fn(name, handle);
        }
    }

    template<typename Fn>
    void ForEachStructuredBuffer(Fn&& fn) const
    {
        for (const auto& [name, handle] : m_structuredBuffers) {
            fn(name, handle);
        }
    }

    template<typename Fn>
    void ForEachAccelerationStructure(Fn&& fn) const
    {
        for (const auto& [name, handle] : m_accelerationStructures) {
            fn(name, handle);
        }
    }

private:
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::RenderTargetTag>> m_targets; ///< 論理名から現在の描画ターゲットを引く登録表。
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::TextureTag>>      m_textures; ///< 論理名から現在のテクスチャを引く登録表。
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::BufferTag>> m_buffers; ///< 論理名から現在のバッファを引く登録表。
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::StructuredBufferTag>> m_structuredBuffers; ///< 論理名から現在の構造化バッファを引く登録表。
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::AccelerationStructureTag>> m_accelerationStructures; ///< 論理名から現在のレイ追跡用加速構造を引く登録表。
};

} // namespace fbzz::renderer
