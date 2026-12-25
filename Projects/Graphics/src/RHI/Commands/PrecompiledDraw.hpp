/// @file    PrecompiledDraw.hpp
/// @brief   PSO の作成を先回りさせた描画の組み合わせと、それを覚える集合のハッシュ。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#pragma once
#include <Graphics/RHI/IPipelinePrecompiler.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace fbzz::renderer {
class ResourceManager;

/// @brief 先回りの作成を始めた描画の組み合わせ。ハンドルの値だけで比べ、資源は引かない。
struct PrecompiledDraw {
    ResourceHandle<ShaderTag> shader; ///< 描画のシェーダー。
    ResourceHandle<PipelineStateTag> state; ///< 描画の PSO 記述。
    DrawTargetBinding target; ///< 描画のときに束縛されている描画先。
    PrimitiveTopology topology = PrimitiveTopology::TRIANGLE_LIST; ///< 頂点列の組み立て方式。
    bool meshShader = false; ///< メッシュシェーダー経路か。
    const ResourceManager* resources = nullptr; ///< ハンドルを解決する管理器。
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const PrecompiledDraw& other) const
    {
        return shader.id == other.shader.id && shader.gen == other.shader.gen && shader.owner == other.shader.owner
            && state.id == other.state.id && state.gen == other.state.gen && state.owner == other.state.owner
            && target.target.id == other.target.target.id && target.target.gen == other.target.target.gen
            && target.target.owner == other.target.target.owner
            && target.explicitColorCount == other.target.explicitColorCount
            && topology == other.topology && meshShader == other.meshShader && resources == other.resources;
    }
};

/// @brief PrecompiledDraw のハンドルの値を混ぜたハッシュ。描画のたびに引くので、番号の違いを下の桁まで行き渡らせる。
struct PrecompiledDrawHash {
    size_t operator()(const PrecompiledDraw& draw) const
    {
        uint64_t hash = 14695981039346656037ull;
        const auto mix = [&hash](uint64_t value) {
            // 掛け算は上の桁へしか広がらない。番号は上の 32 桁に入り、unordered_set は下の桁で入れ物を選ぶので、上の桁を下へ折り返す。
            // 折り返さないと、番号だけが違う描画が同じ入れ物に並び、探すたびに端から比べることになる。
            hash = (hash ^ value) * 0x9E3779B97F4A7C15ull;
            hash ^= hash >> 32;
        };
        mix((uint64_t(draw.shader.id) << 32) | draw.shader.gen);
        mix(draw.shader.owner);
        mix((uint64_t(draw.state.id) << 32) | draw.state.gen);
        mix((uint64_t(draw.target.target.id) << 32) | draw.target.target.gen);
        mix(draw.target.target.owner);
        mix((uint64_t(draw.target.explicitColorCount) << 8) | (uint64_t(draw.topology) << 1) | (draw.meshShader ? 1u : 0u));
        mix(std::hash<const ResourceManager*>{}(draw.resources));
        return static_cast<size_t>(hash);
    }
};

} // namespace fbzz::renderer
