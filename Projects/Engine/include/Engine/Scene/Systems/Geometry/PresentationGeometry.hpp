/// @file    PresentationGeometry.hpp
/// @brief   Sprite と Line の描画用頂点列と正確な入力 snapshot を生成する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <span>
#include <vector>

namespace fbzz::scene {
/// @brief 形状生成で借用する Line の設定と実効点列。
/// @note points の座標系は space で指定する。生成した GPU ジオメトリとストレージを共有しない。
struct LineGeometryView {
    const LineRendererComponent& settings; ///< 借用する Line の設定。
    std::span<const math::Vector3> points; ///< 実効点列。座標系は space で決まる。
    LineSpace space = LineSpace::Local; ///< 点列の座標系。
};

/// @note 点列の順序、色、空間、断面と頂点生成に必要な world TRS / camera の全成分を保持する。hash の一致を変更なしの根拠にしない。
FBZZ_ENGINE_API void CaptureLineGeometryInputs(const LineRendererComponent& line, const Transform& transform,
    const math::Vector3* cameraWorldPosition, std::vector<float>& output);
/// @brief アダプターで解決した点列から正確なメッシュ入力を取得する。
FBZZ_ENGINE_API void CaptureLineGeometryInputs(const LineGeometryView& geometry, const Transform& transform,
    const math::Vector3* cameraWorldPosition, std::vector<float>& output);
/// @brief スプライトの形状を決める入力を記録する。
/// @param[in] sprite 対象のスプライト。
/// @param[in] resolved 解決済みのスプライトの情報。
/// @param[out] output 記録先。
FBZZ_ENGINE_API void CaptureSpriteGeometryInputs(const SpriteRendererComponent& sprite, const asset::ResolvedSprite& resolved,
    std::vector<float>& output);
/// @return 非有限入力、負の幅、world 空間の特異な姿勢では false と空の頂点列。重複した区間は描画しない。
/// @note 色と幅は全経路の距離比で補間する。World は座標と幅とも world の m、Local は local の m。
FBZZ_ENGINE_API bool BuildLineGeometry(const LineRendererComponent& line, const Transform& transform,
    const math::Vector3* cameraWorldPosition, std::vector<renderer::Vertex>& vertices, std::vector<uint32_t>& indices);
/// @brief アダプターで解決した点列から Line メッシュを作る。制作データは変更しない。
FBZZ_ENGINE_API bool BuildLineGeometry(const LineGeometryView& geometry, const Transform& transform,
    const math::Vector3* cameraWorldPosition, std::vector<renderer::Vertex>& vertices, std::vector<uint32_t>& indices);
/// @note Sliced の border は元画像の pixel / pixelsPerUnit による local m。狭い出力では両 border を同比率で縮める。
/// @see Docs/design/sprite-reference.md
FBZZ_ENGINE_API bool BuildSpriteGeometry(const SpriteRendererComponent& sprite, const asset::ResolvedSprite& resolved,
    std::vector<renderer::Vertex>& vertices, std::vector<uint32_t>& indices);
}
