/// @file    MeshRenderInputs.hpp
/// @brief   メッシュ、インスタンス、選択・マスクの描画入力。
/// @author  Hasegawa Jin
/// @date    2026-12-04
#pragma once

#include <Graphics/Renderer/Visibility/RenderObjectGeometry.hpp>
#include <Graphics/Renderer/Visibility/RenderObjectSelection.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace fbzz::renderer {

/// @brief 同じ値をマスクターゲットへ書き込むオブジェクトの集合。
struct RenderMaskGroup {
    math::Vector4 payload; ///< マスクターゲットへ書き込む値。
    bool visibleOnly = true; ///< 可視オブジェクトだけを書き込むか。
    std::vector<uint32_t> objectIndices; ///< MeshRenderInputs::Objects() 内の対象添字。
};

/// @brief レイ用の LOD0 を解決できなかった LODGroup の発生元と対象レイヤー。
struct RenderRayLodDiagnostic {
    uint32_t sourceIndex = 0; ///< 抽出元 Entity の添字。
    uint32_t sourceGeneration = 0; ///< Entity の添字を再利用した別個体と区別する世代。
    uint32_t layerMask = UINT32_MAX; ///< 発生元を含む描画レイヤーのビット集合。
};

/// @brief 補完時に差し替える可能性があるメッシュの姿勢と描画項目。
struct MeshRenderInputs {
    RenderObjectStorage geometry; ///< オブジェクトの姿勢列と Graphics の空間索引向けの差分。
    std::vector<RenderMeshItem> items; ///< マテリアルスロット単位のメッシュ候補。

    /// @return RenderMeshItem::objectIndex が指す姿勢列。使い終えるまで描画入力の所有者を保持する。
    [[nodiscard]] std::span<const RenderObject> Objects() const { return geometry.Read().objects; }
};

/// @brief 補完前後で同じメッシュ項目の順序を参照する描画入力。
struct MeshViewInputs {
    RenderObjectSelection selection; ///< ビューごとの選択フラグと選択されたオブジェクトの添字。
    std::vector<RenderInstanceInput> instances; ///< インスタンシングで描く候補。
    std::vector<RenderMaskGroup> maskGroups; ///< 同じ値を書き込むマスク対象のグループ列。
    uint32_t liveMaskRequests = 0; ///< このフレームで有効なマスク要求の数。
    std::vector<RenderRayLodDiagnostic> rayLodDiagnostics; ///< レイ用 LOD0 を取得できなかった候補の一覧。
    std::vector<uint32_t> shadowBakeMeshObjects; ///< 静的影ベイクに使う Objects() 内の添字。
    std::vector<uint32_t> waterfallObjects; ///< 遠景用の形状を持つ滝の Objects() 内の添字。
};

}
