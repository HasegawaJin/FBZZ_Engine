/// @file    BakedBoneReplay.hpp
/// @brief   ベイク済みの骨姿勢を GPU に保持し、シーンに依存せず骨パレットを再生する。
/// @author  Hasegawa Jin
/// @date    2026-10-12
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace fbzz::renderer {
class ResourceManager;
class ViewCore;

enum class BoneReplayStatus : uint8_t { OK, UNSUPPORTED, INVALID_SOURCE, INVALID_ROW, RESOURCE_FAILED, DISPATCH_FAILED };

/// @pre アセット層で検証済みであること。変換、ノード、骨の対応付けのストライドは順に 48、16、80 バイト。
/// @note Graphics が受け取るのは不変のバイト列と型付きハンドル。アセットパスとシーンへの参照は Engine が管理する。
struct BoneReplaySource {
    std::span<const std::byte> samples;  ///< ノードごとの変換サンプル (1 要素 48 バイト)。
    std::span<const std::byte> nodes;  ///< ノード情報 (1 要素 16 バイト)。
    std::span<const std::byte> bindings;  ///< 骨とノードの対応付け (1 要素 80 バイト)。
    uint32_t nodeCount = 0;  ///< ノード数。
    uint32_t boneCount = 0;  ///< 骨の数。
    math::Matrix4 rootInverse = math::Matrix4::Identity();  ///< ルートの逆行列。
};

/// @note フレームのオフセットは、サンプルの先頭ノードを指す絶対添字。ブレンド先は同じアトラス内の別クリップでもよい。
struct BoneReplayRow {
    uint32_t first = 0, second = 0;  ///< 再生元の 2 フレームの絶対添字。
    float alpha = 0.0f;  ///< first と second の補間率 [0,1]。
    uint32_t padding = 0;  ///< 32 バイトへ合わせる詰め物。
    uint32_t targetFirst = 0, targetSecond = 0;  ///< ブレンド先クリップの 2 フレームの絶対添字。
    float targetAlpha = 0.0f, blendWeight = 0.0f;  ///< ブレンド先の補間率と、ブレンド先への重み [0,1]。
};
static_assert(sizeof(BoneReplayRow) == 32);

/// @note GPU 資源を単独所有し、通常の ResourceManager の GPU フェンスに従って解放する。
struct BoneReplayGpuAsset {
    BoneReplayGpuAsset() = default;
    BoneReplayGpuAsset(const BoneReplayGpuAsset&) = delete;
    BoneReplayGpuAsset& operator=(const BoneReplayGpuAsset&) = delete;
    FBZZ_GRAPHICS_API ~BoneReplayGpuAsset();
    ResourceHandle<StructuredBufferTag> samples, nodes, bindings;  ///< サンプル・ノード・対応付けの構造化バッファ。
    uint32_t sampleCount = 0, nodeCount = 0, boneCount = 0;  ///< サンプル数・ノード数・骨数。
    uint64_t owner = 0, residentBytes = 0;  ///< 所有者の識別子と、GPU 上の常駐バイト数。
    ResourceEpoch epoch; ///< アップロード時の ResourceManager の世代。
    math::Matrix4 rootInverse = math::Matrix4::Identity();  ///< ルートの逆行列。
};

FBZZ_GRAPHICS_API std::unique_ptr<BoneReplayGpuAsset> UploadBakedBoneReplay(ResourceManager& resources,
    const BoneReplaySource& source, BoneReplayStatus& status);

struct BoneReplayResult {
    BoneReplayStatus status = BoneReplayStatus::UNSUPPORTED;  ///< 処理結果の状態。
    ResourceHandle<StructuredBufferTag> palette;  ///< 計算した骨パレット。
    uint64_t rowUploadBytes = 0;  ///< 行データの転送バイト数。
    uint32_t dispatchCount = 0;  ///< 発行した Dispatch の回数。
};

/// @note 描画スレッド専用。骨パレットは 3 レーンの動的バッファプールが所有し、呼び出し元からは解放しない。
/// @param[in] core 再生するビューの共通部分 (資源の管理器・能力の問い合わせ・コンピュートの記録だけを読む)。
/// @param[in] asset 読み込み済みの GPU 上の焼き込みデータ。
/// @param[in] rows 1 体 1 フレームぶんの再生指定 (参照する 2 フレームと補間係数)。
/// @param[in] shaderOverride 呼び出し元が所有するプログラムの任意指定。テストではエンジンのシェーダーを絶対パスから読み込める。
/// @return 失敗時は骨パレットを公開せず、呼び出し元が CPU または頂点シェーダーの代替経路と履歴を維持する。
FBZZ_GRAPHICS_API BoneReplayResult ReplayBakedBones(const ViewCore& core, const BoneReplayGpuAsset& asset,
                                 std::span<const BoneReplayRow> rows, ResourceHandle<ShaderTag> shaderOverride = {});
FBZZ_GRAPHICS_API void ReleaseBakedBoneReplayCaches(ResourceManager& resources);
}
