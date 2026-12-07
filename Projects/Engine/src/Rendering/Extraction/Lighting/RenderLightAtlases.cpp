/// @file    RenderLightAtlases.cpp
/// @brief   影と Cookie のアトラス割り当てと投影行列。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include "RenderLightExtraction.hpp"
#include <Graphics/Pipeline/Resources/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Renderer/View/CubemapFaces.hpp>
#include <Engine/Rendering/Passes/RenderPassContext.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

namespace fbzz::scene::light_extraction_detail {

void BuildPunctualShadowAtlas(std::vector<PunctualShadowCandidate>& shadowCandidates,
    const renderer::RenderSettings& settings, uint32_t atlasResolution, RenderLightExtraction& output, bool stencilSupported,
    renderer::PunctualShadowTileHistory* tileHistory)
{
    // キューブ 1 面ぶんの半画角 (= 90 度の半分)。Point シャドウの 6 面で使う。
    constexpr float CUBE_FACE_HALF_FOV = 3.14159265f / 4.0f;
    constexpr int CUBE_FACE_COUNT = static_cast<int>(renderer::CUBEMAP_FACE_BASES.size());
    auto& punctualLights = output.punctualLights;

    // Spot / Point シャドウのスロット割り当てと行列の組み立て
    // カメラから近い順。遠いライトの影は数ピクセルにしかならず落としても気づかれにくい。
    // 距離キーは連続に変化するので、あふれの切り替わりも端から 1 つずつ起きる。
    std::sort(shadowCandidates.begin(), shadowCandidates.end(),
              [](const PunctualShadowCandidate& a, const PunctualShadowCandidate& b) {
                  return a.cameraDistanceSquared < b.cameraDistanceSquared;
              });

    // アトラスは 4x4 = kMaxPunctualShadows タイル。Spot が 1 枚、Point が 6 枚を使う。
    const uint32_t punctualTileSize =
        (std::max)(atlasResolution / renderer::PUNCTUAL_SHADOW_TILES_PER_SIDE, 1u);
    const float    atlasResolutionFloat = static_cast<float>(atlasResolution);
    const float    punctualUvScale   =
        static_cast<float>(punctualTileSize) / atlasResolutionFloat;

    auto& punctualViews = output.punctualShadowViews;
    auto& punctualViewCount = output.punctualShadowViewCount;
    // キューブ 6 面を使ったライトの本数 (Point / Sphere / Tube)。
    int shadowedCubeCount   = 0;
    // b3 経路 (既定の Forward) 向けのスロット番号。-1 = 影なし。
    auto& legacyShadowSlots = output.legacyShadowSlots;
    for (int& slot : legacyShadowSlots) {
        slot = -1;
    }

    // タイル 1 枚を組み立てる。halfFovRad はそのタイルの投影半画角。
    const auto buildPunctualView =
        [&](int slot, uint32_t tile, const math::Vector3& lightPosition, const math::Vector3& direction,
            const math::Vector3& up, float halfFovRad, float nearDepth, float farDepth,
            float biasScale, float strength, float sourceRadius) {
        renderer::PunctualShadowView& view = punctualViews[slot];
        view.view           = math::Matrix4::LookAt(lightPosition, lightPosition + direction, up);
        view.viewProjection =
            math::Matrix4::Perspective(halfFovRad * 2.0f, 1.0f, nearDepth, farDepth) * view.view;
        view.eyePos         = lightPosition;
        view.frustum        = math::Frustum::FromViewProjection(view.viewProjection);
        view.shadowStrength = strength;

        const uint32_t tileX = tile % renderer::PUNCTUAL_SHADOW_TILES_PER_SIDE;
        const uint32_t tileY = tile / renderer::PUNCTUAL_SHADOW_TILES_PER_SIDE;
        view.viewportX    = tileX * punctualTileSize;
        view.viewportY    = tileY * punctualTileSize;
        view.viewportSize = punctualTileSize;
        view.atlasRect    = {
            static_cast<float>(view.viewportX) / atlasResolutionFloat,
            static_cast<float>(view.viewportY) / atlasResolutionFloat,
            punctualUvScale, punctualUvScale
        };

        // 基本バイアスは「1 テクセルが覆うワールド距離」。アクネはテクセルの幅の中で
        // 面の深度が変わることから出るので、補正量はテクセルの実寸そのものになる
        // (斜め面ぶんの tan(theta) はシェーダー側の FBZZ_PunctualSlopeBias が掛ける)。
        // 評価点が range の中ほどなのは、透視投影ではテクセル実寸が深度に比例するため。
        const float middleDepth       = (std::max)((nearDepth + farDepth) * 0.5f, nearDepth * 2.0f);
        const float texelWorldSize =
            2.0f * middleDepth * std::tan(halfFovRad) / static_cast<float>(punctualTileSize);
        // 透視投影の NDC 深度は非線形なので、ワールド距離をそのまま渡せない。
        // z_ndc = f/(f-n) * (1 - n/z)  →  dz_ndc/dz = f*n / ((f-n) * z^2)
        const float ndcPerWorld =
            (farDepth * nearDepth) / ((std::max)(farDepth - nearDepth, 0.001f) * middleDepth * middleDepth);
        view.biasNDC = texelWorldSize * ndcPerWorld * biasScale;

        // 1 テクセルが張る角度。ShadowPass の極小 caster カリングが使う。
        view.texelAngularSize =
            2.0f * std::tan(halfFovRad) / static_cast<float>(punctualTileSize);

        // 光源半径がシャドウマップ上で何テクセルぶんの半影になるか。
        // 本来は「光源の大きさ × 遮蔽物と受光面の距離比」だが、ブロッカー探索が無いので
        // 比を 1 とみなす。遮蔽物が遠いほど硬くなるが「大きな電球ほど柔らかい」は出る。
        view.penumbraTexels = (texelWorldSize > 0.0f) ? (sourceRadius / texelWorldSize) : 0.0f;
    };

    // 影を持てるライトは従来どおり距離順とタイルの容量で決める。
    std::array<const PunctualShadowCandidate*, renderer::kMaxPunctualShadows> selected{};
    size_t selectedCount = 0;
    int selectedTileCount = 0;
    if (settings.shadowEnabled) {
        for (const PunctualShadowCandidate& shadowCandidate : shadowCandidates) {
            // ビューに一番近い指定点光源だけにステンシルを割り当て、残りは従来のアトラスを使う。
            if (shadowCandidate.stencilVolume && stencilSupported && settings.UsesGBuffer() && output.stencilLight.w == 0.0f) {
                const auto& position = shadowCandidate.position;
                output.stencilLight = {position.x, position.y, position.z, shadowCandidate.strength};
                output.stencilLightRange = shadowCandidate.range;
                punctualLights[shadowCandidate.punctualIndex].shadowIndex = renderer::STENCIL_SHADOW_INDEX;
                if (shadowCandidate.legacySlot >= 0) {
                    legacyShadowSlots[shadowCandidate.legacySlot] = renderer::STENCIL_SHADOW_INDEX;
                }
                continue;
            }

            const int requiredTiles = shadowCandidate.needsCube ? CUBE_FACE_COUNT : 1;
            // break ではなく continue。全方位のライトが入らなかっただけで、後ろに続く
            // Spot / Area は 1 枚で収まる可能性がある。
            if (selectedTileCount + requiredTiles > renderer::kMaxPunctualShadows) {
                continue;
            }
            if (shadowCandidate.needsCube && shadowedCubeCount >= settings.shadow.maxShadowedPointLights) {
                continue;
            }

            selected[selectedCount++] = &shadowCandidate;
            selectedTileCount += requiredTiles;
            if (shadowCandidate.needsCube) {
                ++shadowedCubeCount;
            }
        }
    }

    // 選ばれ続ける固定 Spot の物理タイルを先に予約する。論理ビューと Point の面順は従来どおり。
    constexpr int NO_TILE = -1;
    std::array<int, renderer::kMaxPunctualShadows> reservedTiles;
    reservedTiles.fill(NO_TILE);
    uint32_t occupiedTiles = 0;
    if (tileHistory) {
        const auto& previousOwners = tileHistory->cachedSpotOwners;
        for (size_t index = 0; index < selectedCount; ++index) {
            const auto& candidate = *selected[index];
            if (!candidate.cacheStaticDepth) {
                continue;
            }
            const auto previous = std::find(previousOwners.begin(), previousOwners.end(), candidate.ownerKey);
            if (previous != previousOwners.end()) {
                const auto tile = static_cast<int>(previous - previousOwners.begin());
                reservedTiles[index] = tile;
                occupiedTiles |= 1u << tile;
            }
        }
        tileHistory->cachedSpotOwners.fill(0);
    }

    const auto claimFreeTile = [&occupiedTiles] {
        const auto tile = static_cast<uint32_t>(std::countr_one(occupiedTiles));
        occupiedTiles |= 1u << tile;
        return tile;
    };
    for (size_t index = 0; index < selectedCount; ++index) {
        const auto& candidate = *selected[index];
        // 絞り込みの結果から論理ビューを詰めて発行し、物理タイルの位置を各ビューに付ける。
        const float farDepth = candidate.range;
        const float nearDepth = (std::min)(candidate.nearPlane, farDepth * 0.5f);
        const int baseSlot = punctualViewCount;
        if (candidate.needsCube) {
            for (int face = 0; face < CUBE_FACE_COUNT; ++face) {
                const auto& basis = renderer::CUBEMAP_FACE_BASES[face];
                buildPunctualView(baseSlot + face, claimFreeTile(), candidate.position, basis.forward, basis.up,
                    CUBE_FACE_HALF_FOV, nearDepth, farDepth, candidate.bias, candidate.strength, candidate.sourceRadius);
            }
            punctualViewCount += CUBE_FACE_COUNT;
        } else {
            // PCF の端が切れないように、錐台を Spot の円錐よりわずかに広げる。
            const float halfFov = (std::min)(
                std::clamp(candidate.outerCone, 1.0f, 79.0f) * DEGREES_TO_RADIANS * 1.05f,
                CUBE_FACE_HALF_FOV * 1.9f);
            const math::Vector3 up = (std::abs(candidate.direction.y) > 0.99f)
                ? math::Vector3{ 1.0f, 0.0f, 0.0f } : math::Vector3{ 0.0f, 1.0f, 0.0f };
            const uint32_t tile = reservedTiles[index] == NO_TILE
                ? claimFreeTile() : static_cast<uint32_t>(reservedTiles[index]);
            buildPunctualView(baseSlot, tile, candidate.position, candidate.direction, up,
                halfFov, nearDepth, farDepth, candidate.bias, candidate.strength, candidate.sourceRadius);
            punctualViews[baseSlot].cacheStaticDepth = candidate.cacheStaticDepth;
            if (tileHistory && candidate.cacheStaticDepth) {
                tileHistory->cachedSpotOwners[tile] = candidate.ownerKey;
            }
            ++punctualViewCount;
        }

        // クラスタ経路と b12 の対応表には同じ論理ビュー番号を出力する。
        punctualLights[candidate.punctualIndex].shadowIndex = baseSlot;
        if (candidate.legacySlot >= 0 && candidate.legacySlot < renderer::kMaxLegacyPunctualLights) {
            legacyShadowSlots[candidate.legacySlot] = baseSlot;
        }
    }
}

void BuildLightCookieAtlas(std::vector<LightCookieCandidate>& cookieCandidates, RenderLightExtraction& output)
{
    auto& punctualLights = output.punctualLights;

    // Cookie のスロット割り当て
    // 影と同じくカメラから近い順。タイルは 8 枚しかない。
    std::sort(cookieCandidates.begin(), cookieCandidates.end(),
              [](const LightCookieCandidate& a, const LightCookieCandidate& b) {
                  return a.cameraDistanceSquared < b.cameraDistanceSquared;
              });

    auto& cookieViews = output.lightCookieViews;
    auto& cookieViewCount = output.lightCookieViewCount;
    auto& legacyCookieSlots = output.legacyCookieSlots;
    for (int& slot : legacyCookieSlots) {
        slot = -1;
    }

    for (const LightCookieCandidate& cookieCandidate : cookieCandidates) {
        if (cookieViewCount >= renderer::kMaxLightCookies) {
            break;
        }

        const int slot = cookieViewCount++;
        renderer::LightCookieView& view = cookieViews[slot];

        // 投影は影と同じ「スポットの円錐に外接する透視錐台」。
        // 影の行列を流用しないのは、Cookie が影を落とさないライトにも付くため。
        // 縁を広げないのは、近傍サンプルが無く広げると模様がコーンより内側で終わるため。
        const float farDepth    = cookieCandidate.range;
        const float nearDepth   = (std::min)(cookieCandidate.nearPlane, farDepth * 0.5f);
        const float halfFov = std::clamp(cookieCandidate.outerCone, 1.0f, 79.0f) * DEGREES_TO_RADIANS;
        const math::Vector3 up = (std::abs(cookieCandidate.direction.y) > 0.99f)
                                 ? math::Vector3{ 1.0f, 0.0f, 0.0f }
                                 : math::Vector3{ 0.0f, 1.0f, 0.0f };

        const math::Matrix4 cookieView =
            math::Matrix4::LookAt(cookieCandidate.position, cookieCandidate.position + cookieCandidate.direction, up);
        view.viewProjection =
            math::Matrix4::Perspective(halfFov * 2.0f, 1.0f, nearDepth, farDepth) * cookieView;

        const uint32_t tileX = static_cast<uint32_t>(slot) % renderer::kLightCookieAtlasCols;
        const uint32_t tileY = static_cast<uint32_t>(slot) / renderer::kLightCookieAtlasCols;
        view.viewportX = tileX * renderer::kLightCookieTileSize;
        view.viewportY = tileY * renderer::kLightCookieTileSize;
        view.atlasRect = {
            static_cast<float>(view.viewportX) / static_cast<float>(renderer::kLightCookieAtlasWidth),
            static_cast<float>(view.viewportY) / static_cast<float>(renderer::kLightCookieAtlasHeight),
            static_cast<float>(renderer::kLightCookieTileSize) / static_cast<float>(renderer::kLightCookieAtlasWidth),
            static_cast<float>(renderer::kLightCookieTileSize) / static_cast<float>(renderer::kLightCookieAtlasHeight)
        };
        view.sourcePath  = cookieCandidate.path;
        view.rotationRad = cookieCandidate.rotationRad;

        punctualLights[cookieCandidate.punctualIndex].cookieIndex = slot;
        if (cookieCandidate.legacySlot >= 0 && cookieCandidate.legacySlot < renderer::kMaxLegacyPunctualLights) {
            legacyCookieSlots[cookieCandidate.legacySlot] = slot;
        }
    }
}

} // namespace fbzz::scene::light_extraction_detail
