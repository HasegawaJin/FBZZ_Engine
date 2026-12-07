/// @file    BakedBoneReplay.hpp
/// @brief   ベイク済みの骨姿勢を GPU に保持し、シーンに依存せず骨パレットを再生する。
/// @author  Hasegawa Jin
/// @date    2026-10-12
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/ResourceEpoch.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace fbzz::renderer {
class ResourceManager;
struct RenderPassContext;

enum class BoneReplayStatus : uint8_t { OK, UNSUPPORTED, INVALID_SOURCE, INVALID_ROW, RESOURCE_FAILED, DISPATCH_FAILED };

/// @pre アセット層で検証済みであること。変換、ノード、骨の対応付けのストライドは順に 48、16、80 バイト。
/// @note Graphics が受け取るのは不変のバイト列と型付きハンドル。アセットパスとシーンへの参照は Engine が管理する。
struct BoneReplaySource {
    std::span<const std::byte> samples;
    std::span<const std::byte> nodes;
    std::span<const std::byte> bindings;
    uint32_t nodeCount = 0;
    uint32_t boneCount = 0;
    math::Matrix4 rootInverse = math::Matrix4::Identity();
};

/// @note フレームのオフセットは、サンプルの先頭ノードを指す絶対添字。ブレンド先は同じアトラス内の別クリップでもよい。
struct BoneReplayRow {
    uint32_t first = 0, second = 0;
    float alpha = 0.0f;
    uint32_t padding = 0;
    uint32_t targetFirst = 0, targetSecond = 0;
    float targetAlpha = 0.0f, blendWeight = 0.0f;
};
static_assert(sizeof(BoneReplayRow) == 32);

/// @note GPU 資源を単独所有し、通常の ResourceManager の GPU フェンスに従って解放する。
struct BoneReplayGpuAsset {
    BoneReplayGpuAsset() = default;
    BoneReplayGpuAsset(const BoneReplayGpuAsset&) = delete;
    BoneReplayGpuAsset& operator=(const BoneReplayGpuAsset&) = delete;
    FBZZ_GRAPHICS_API ~BoneReplayGpuAsset();
    ResourceHandle<StructuredBufferTag> samples, nodes, bindings;
    uint32_t sampleCount = 0, nodeCount = 0, boneCount = 0;
    uint64_t owner = 0, residentBytes = 0;
    ResourceEpoch epoch; ///< アップロード時の ResourceManager の世代。
    math::Matrix4 rootInverse = math::Matrix4::Identity();
};

FBZZ_GRAPHICS_API std::unique_ptr<BoneReplayGpuAsset> UploadBakedBoneReplay(ResourceManager& resources,
    const BoneReplaySource& source, BoneReplayStatus& status);

struct BoneReplayResult {
    BoneReplayStatus status = BoneReplayStatus::UNSUPPORTED;
    ResourceHandle<StructuredBufferTag> palette;
    uint64_t rowUploadBytes = 0;
    uint32_t dispatchCount = 0;
};

/// @note 描画スレッド専用。骨パレットは 3 レーンの動的バッファプールが所有し、呼び出し元からは解放しない。
/// @param[in] shaderOverride 呼び出し元が所有するプログラムの任意指定。テストではエンジンのシェーダーを絶対パスから読み込める。
/// @return 失敗時は骨パレットを公開せず、呼び出し元が CPU または頂点シェーダーの代替経路と履歴を維持する。
FBZZ_GRAPHICS_API BoneReplayResult ReplayBakedBones(RenderPassContext& context, const BoneReplayGpuAsset& asset,
                                 std::span<const BoneReplayRow> rows, ResourceHandle<ShaderTag> shaderOverride = {});
FBZZ_GRAPHICS_API void ReleaseBakedBoneReplayCaches(ResourceManager& resources);
}
