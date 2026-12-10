/// @file    RenderLightAtlases.cpp
/// @brief   影と Cookie のアトラス割り当てと投影行列。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include "RenderLightExtraction.hpp"
#include <Graphics/Frame/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Frame/View/CubemapFaces.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

namespace fbzz::scene::light_extraction_detail {

namespace {

/// キューブ 1 面ぶんの半画角 (= 90 度の半分)。Point シャドウの 6 面で使う。
constexpr float CUBE_FACE_HALF_FOV = 3.14159265f / 4.0f;
constexpr int CUBE_FACE_COUNT = static_cast<int>(renderer::CUBEMAP_FACE_BASES.size());
constexpr int NO_TILE = -1;

/// @brief 影アトラスのタイル 1 枚の大きさと UV 換算。
struct AtlasGeometry {
    uint32_t tileSize;        ///< タイル 1 枚の一辺 [texel]。
    float atlasResolution;    ///< アトラスの一辺 [texel]。
    float uvScale;            ///< タイル 1 枚の一辺を UV へ直した値。
};

/// @brief タイル 1 枚ぶんのビューを組み立てる入力。
struct PunctualViewParams {
    int slot;                        ///< 書き込む論理ビュー番号。
    uint32_t tile;                   ///< 割り当てた物理タイル番号。
    math::Vector3 lightPosition;     ///< 光源のワールド位置。
    math::Vector3 direction;         ///< タイルの向き。
    math::Vector3 up;                ///< タイルの上方向。
    float halfFovRad;                ///< そのタイルの投影半画角 [rad]。
    float nearDepth;                 ///< 近クリップ。
    float farDepth;                  ///< 遠クリップ (光の届く範囲)。
    float biasScale;                 ///< ライトごとのバイアス倍率。
    float strength;                  ///< 影の強さ。
    float sourceRadius;              ///< 光源の半径。半影の幅に使う。
};

/// @brief タイル 1 枚を組み立てる。
void BuildPunctualView(renderer::PunctualShadowView& view, const AtlasGeometry& atlas, const PunctualViewParams& params)
{
    const math::Vector3& lightPosition = params.lightPosition;
    const float halfFovRad = params.halfFovRad;
    const float nearDepth = params.nearDepth;
    const float farDepth = params.farDepth;
    view.view           = math::Matrix4::LookAt(lightPosition, lightPosition + params.direction, params.up);
    view.viewProjection =
        math::Matrix4::Perspective(halfFovRad * 2.0f, 1.0f, nearDepth, farDepth) * view.view;
    view.eyePos         = lightPosition;
    view.frustum        = math::Frustum::FromViewProjection(view.viewProjection);
    view.shadowStrength = params.strength;

    const uint32_t tileX = params.tile % renderer::PUNCTUAL_SHADOW_TILES_PER_SIDE;
    const uint32_t tileY = params.tile / renderer::PUNCTUAL_SHADOW_TILES_PER_SIDE;
    view.viewportX    = tileX * atlas.tileSize;
    view.viewportY    = tileY * atlas.tileSize;
    view.viewportSize = atlas.tileSize;
    view.atlasRect    = {
        static_cast<float>(view.viewportX) / atlas.atlasResolution,
        static_cast<float>(view.viewportY) / atlas.atlasResolution,
        atlas.uvScale, atlas.uvScale
    };

    // 基本バイアスは「1 テクセルが覆うワールド距離」。アクネはテクセルの幅の中で
    // 面の深度が変わることから出るので、補正量はテクセルの実寸そのものになる
    // (斜め面ぶんの tan(theta) はシェーダー側の FBZZ_PunctualSlopeBias が掛ける)。
    // 評価点が range の中ほどなのは、透視投影ではテクセル実寸が深度に比例するため。
    const float middleDepth       = (std::max)((nearDepth + farDepth) * 0.5f, nearDepth * 2.0f);
    const float texelWorldSize =
        2.0f * middleDepth * std::tan(halfFovRad) / static_cast<float>(atlas.tileSize);
    // 透視投影の NDC 深度は非線形なので、ワールド距離をそのまま渡せない。
    // z_ndc = f/(f-n) * (1 - n/z)  →  dz_ndc/dz = f*n / ((f-n) * z^2)
    const float ndcPerWorld =
        (farDepth * nearDepth) / ((std::max)(farDepth - nearDepth, 0.001f) * middleDepth * middleDepth);
    view.biasNDC = texelWorldSize * ndcPerWorld * params.biasScale;

    // 1 テクセルが張る角度。ShadowPass の極小 caster カリングが使う。
    view.texelAngularSize =
        2.0f * std::tan(halfFovRad) / static_cast<float>(atlas.tileSize);

    // 光源半径がシャドウマップ上で何テクセルぶんの半影になるか。
    // 本来は「光源の大きさ × 遮蔽物と受光面の距離比」だが、ブロッカー探索が無いので
    // 比を 1 とみなす。遮蔽物が遠いほど硬くなるが「大きな電球ほど柔らかい」は出る。
    view.penumbraTexels = (texelWorldSize > 0.0f) ? (params.sourceRadius / texelWorldSize) : 0.0f;
}

/// @brief 影を落とすと決めた Spot / Point の候補と本数。
struct PunctualShadowSelection {
    std::array<const PunctualShadowCandidate*, renderer::kMaxPunctualShadows> candidates{}; ///< 選ばれた候補 (距離順)。
    size_t count = 0;                                                                        ///< 選ばれた本数。
};

/// @brief 影を持てるライトを距離順とタイルの容量で選ぶ。ステンシル用の 1 灯はここで別枠にする。
PunctualShadowSelection SelectShadowedCandidates(const std::vector<PunctualShadowCandidate>& shadowCandidates,
    const renderer::RenderSettings& settings, bool stencilSupported, RenderLightExtraction& output)
{
    PunctualShadowSelection selection;
    if (!settings.shadow.enabled) {
        return selection;
    }
    auto& punctualLights = output.punctualLights;
    auto& legacyShadowSlots = output.legacyShadowSlots;
    int selectedTileCount = 0;
    // キューブ 6 面を使ったライトの本数 (Point / Sphere / Tube)。
    int shadowedCubeCount = 0;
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

        selection.candidates[selection.count++] = &shadowCandidate;
        selectedTileCount += requiredTiles;
        if (shadowCandidate.needsCube) {
            ++shadowedCubeCount;
        }
    }
    return selection;
}

/// @brief 選ばれ続ける固定 Spot の物理タイルを先に予約する。論理ビューと Point の面順は従来どおり。
/// @return 予約済みタイルのビット集合。
uint32_t ReserveCachedSpotTiles(const PunctualShadowSelection& selection,
    renderer::PunctualShadowTileHistory* tileHistory, std::array<int, renderer::kMaxPunctualShadows>& reservedTiles)
{
    reservedTiles.fill(NO_TILE);
    uint32_t occupiedTiles = 0;
    if (!tileHistory) {
        return occupiedTiles;
    }
    const auto& previousOwners = tileHistory->cachedSpotOwners;
    for (size_t index = 0; index < selection.count; ++index) {
        const auto& candidate = *selection.candidates[index];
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
    return occupiedTiles;
}

/// @brief 選ばれた候補から論理ビューを詰めて発行し、物理タイルの位置を各ビューに付ける。
class PunctualViewEmitter {
public:
    PunctualViewEmitter(const AtlasGeometry& atlas, uint32_t occupiedTiles, RenderLightExtraction& output,
        renderer::PunctualShadowTileHistory* tileHistory)
        : m_atlas(atlas), m_occupiedTiles(occupiedTiles), m_output(output), m_tileHistory(tileHistory)
    {
    }

    /// @brief 候補 1 灯ぶんのビューを発行し、ライトとレガシー経路へ論理ビュー番号を返す。
    void Emit(const PunctualShadowCandidate& candidate, int reservedTile)
    {
        PunctualViewParams params{};
        params.slot = m_output.punctualShadowViewCount;
        params.lightPosition = candidate.position;
        params.farDepth = candidate.range;
        params.nearDepth = (std::min)(candidate.nearPlane, params.farDepth * 0.5f);
        params.biasScale = candidate.bias;
        params.strength = candidate.strength;
        params.sourceRadius = candidate.sourceRadius;
        const int baseSlot = params.slot;
        if (candidate.needsCube) {
            EmitCubeViews(params);
        } else {
            EmitSpotView(candidate, params, reservedTile);
        }

        // クラスタ経路と b12 の対応表には同じ論理ビュー番号を出力する。
        m_output.punctualLights[candidate.punctualIndex].shadowIndex = baseSlot;
        if (candidate.legacySlot >= 0 && candidate.legacySlot < renderer::kMaxLegacyPunctualLights) {
            m_output.legacyShadowSlots[candidate.legacySlot] = baseSlot;
        }
    }

private:
    uint32_t ClaimFreeTile()
    {
        const auto tile = static_cast<uint32_t>(std::countr_one(m_occupiedTiles));
        m_occupiedTiles |= 1u << tile;
        return tile;
    }

    void EmitCubeViews(PunctualViewParams params)
    {
        const int baseSlot = params.slot;
        params.halfFovRad = CUBE_FACE_HALF_FOV;
        for (int face = 0; face < CUBE_FACE_COUNT; ++face) {
            const auto& basis = renderer::CUBEMAP_FACE_BASES[face];
            params.slot = baseSlot + face;
            params.tile = ClaimFreeTile();
            params.direction = basis.forward;
            params.up = basis.up;
            BuildPunctualView(m_output.punctualShadowViews[params.slot], m_atlas, params);
        }
        m_output.punctualShadowViewCount += CUBE_FACE_COUNT;
    }

    void EmitSpotView(const PunctualShadowCandidate& candidate, PunctualViewParams params, int reservedTile)
    {
        // PCF の端が切れないように、錐台を Spot の円錐よりわずかに広げる。
        params.halfFovRad = (std::min)(
            std::clamp(candidate.outerCone, 1.0f, 79.0f) * DEGREES_TO_RADIANS * 1.05f,
            CUBE_FACE_HALF_FOV * 1.9f);
        params.direction = candidate.direction;
        params.up = (std::abs(candidate.direction.y) > 0.99f)
            ? math::Vector3{ 1.0f, 0.0f, 0.0f } : math::Vector3{ 0.0f, 1.0f, 0.0f };
        params.tile = reservedTile == NO_TILE ? ClaimFreeTile() : static_cast<uint32_t>(reservedTile);
        auto& view = m_output.punctualShadowViews[params.slot];
        BuildPunctualView(view, m_atlas, params);
        view.cacheStaticDepth = candidate.cacheStaticDepth;
        if (m_tileHistory && candidate.cacheStaticDepth) {
            m_tileHistory->cachedSpotOwners[params.tile] = candidate.ownerKey;
        }
        ++m_output.punctualShadowViewCount;
    }

    AtlasGeometry m_atlas;                                     ///< アトラスのタイル寸法。
    uint32_t m_occupiedTiles;                                  ///< 使用済み物理タイルのビット集合。
    RenderLightExtraction& m_output;                           ///< ビューと対応表の書き込み先。
    renderer::PunctualShadowTileHistory* m_tileHistory;        ///< 固定 Spot のタイル履歴 (無ければ nullptr)。
};

} // namespace

void BuildPunctualShadowAtlas(std::vector<PunctualShadowCandidate>& shadowCandidates,
    const renderer::RenderSettings& settings, uint32_t atlasResolution, RenderLightExtraction& output, bool stencilSupported,
    renderer::PunctualShadowTileHistory* tileHistory)
{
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

    // b3 経路 (既定の Forward) 向けのスロット番号。-1 = 影なし。
    for (int& slot : output.legacyShadowSlots) {
        slot = -1;
    }

    // 影を持てるライトは従来どおり距離順とタイルの容量で決める。
    const PunctualShadowSelection selection =
        SelectShadowedCandidates(shadowCandidates, settings, stencilSupported, output);

    std::array<int, renderer::kMaxPunctualShadows> reservedTiles;
    const uint32_t occupiedTiles = ReserveCachedSpotTiles(selection, tileHistory, reservedTiles);

    PunctualViewEmitter emitter({ punctualTileSize, atlasResolutionFloat, punctualUvScale },
        occupiedTiles, output, tileHistory);
    for (size_t index = 0; index < selection.count; ++index) {
        emitter.Emit(*selection.candidates[index], reservedTiles[index]);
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
