/// @file    ViewCascadeShadows.cpp
/// @brief   カスケードシャドウマップの分割・視錐台スライスの外接球・ライト空間へのフィッティングと、アトラスへの割り当て。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string_view>
#include <utility>

namespace fbzz::renderer {

namespace {

/// キャッシュして使い回す遠景カスケードの範囲を広げる割合 (12.5%)。使い回している間にカメラが少し動いても、影の範囲から外れないための余白。
constexpr float CACHED_SHADOW_PADDING = 0.125f;

/// @note 視錐台スライス [nearZ, farZ] の外接球。centerDistance はカメラ前方への距離。
/// @note 8 頂点へ合わせるとカメラの回転で箱の大きさが変わり、影の精細度が脈動する。
/// @note 外接球の半径は向きに依存しない。
struct FrustumSliceSphere {
    float centerDistance = 0.0f;  ///< スライス球の中心までの距離。
    float radius         = 0.0f;  ///< スライス球の半径。
};

FrustumSliceSphere ComputeFrustumSliceSphere(const renderer::Camera& camera,
                                             float nearZ, float farZ)
{
    // 視錐台の一部 (nearZ〜farZ の区間) を包む球 (中心までの距離と半径) を求める。カスケードシャドウの範囲を決めるのに使う。
    // 球を使うのは、カメラが回っても球の大きさが変わらないため。箱を使うと回転で影の細かさが脈動する。
    // 度からラジアンへの変換係数 (円周率 / 180)。
    constexpr float DEG_TO_RAD = 0.01745329251994329577f;
    nearZ = (std::max)(nearZ, 0.01f);
    farZ  = (std::max)(farZ, nearZ + 0.01f);

    // 平行投影は錐台ではなく直方体なので、対角の傾きという概念が無い。
    // スライスの外接球は「中央 + 半対角」でそのまま求まる。
    // 正射影の場合は、区間の直方体の中心と、中心から角までの距離 (半対角) で求まる。
    if (IsOrthographicProjection(camera.m_projection)) {
        const float halfH = (std::max)(camera.m_orthoHeight, 0.01f) * 0.5f;
        const float halfW = halfH * camera.m_aspect;
        const float halfD = (farZ - nearZ) * 0.5f;
        FrustumSliceSphere box;
        box.centerDistance = (nearZ + farZ) * 0.5f;
        box.radius = std::sqrt(halfW * halfW + halfH * halfH + halfD * halfD);
        return box;
    }

    // 視錐台の対角方向の傾き。k = |(±aspect*t, ±t, 1)| の xy 成分の長さ。
    // 透視投影の場合、視野角から視錐台の対角方向の広がり k を求め、球の中心と半径を式で出す。
    const float tanHalfFov = std::tan(camera.m_fovY * 0.5f * DEG_TO_RAD);
    const float k  = tanHalfFov * std::sqrt(1.0f + camera.m_aspect * camera.m_aspect);
    const float k2 = k * k;

    FrustumSliceSphere sphere;
    // near 面が far 面より広いほど中心は手前へ寄る。k² が十分大きいときは
    // far 面の外接円がスライス全体を包むので、中心は far 面上に載る。
    if (k2 >= (farZ - nearZ) / (farZ + nearZ)) {
        sphere.centerDistance = farZ;
        sphere.radius         = farZ * k;
        return sphere;
    }

    const float sum  = farZ + nearZ;
    const float diff = farZ - nearZ;
    sphere.centerDistance = 0.5f * sum * (1.0f + k2);
    sphere.radius = 0.5f * std::sqrt(diff * diff
                                   + 2.0f * (farZ * farZ + nearZ * nearZ) * k2
                                   + sum * sum * k2 * k2);
    return sphere;
}

/// @note practical split scheme。対数分割 (手前を細かく) と等分割 (遠方を細かく) を lambda で補間する。
/// @note 対数だけだと遠景の影が溶け、等分だけだと足元が粗くなる。
/// @note outSplits[i] は「カスケード i が担当する far 距離」。outSplits[count-1] == shadowDistance。
void ComputeCascadeSplits(float nearZ, float shadowDistance, int cascadeCount,
                          float lambda, float* outSplits)
{
    // カスケードの境目の距離を求める。手前を細かくする対数分割と、均等な分割を、lambda (0〜1) で混ぜる実用的な方式 (practical split scheme)。
    // 結果は outSplits に書く。
    // lambda を 0〜1 に収め、各カスケードについて、対数分割と均等分割の値を混ぜた境目を計算する。
    const float clampedLambda = std::clamp(lambda, 0.0f, 1.0f);
    const float range         = shadowDistance - nearZ;

    // カスケードを 1 つずつ作る。担当する区間の球を求め、範囲を決め、ライトから見た正射影行列を作る。
    for (int i = 0; i < cascadeCount; ++i) {
        const float ratio = static_cast<float>(i + 1) / static_cast<float>(cascadeCount);
        const float logSplit     = nearZ * std::pow(shadowDistance / nearZ, ratio);
        const float uniformSplit = nearZ + range * ratio;
        outSplits[i] = clampedLambda * logSplit + (1.0f - clampedLambda) * uniformSplit;
    }
    // 丸め誤差で最遠が shadowDistance を下回ると、影の到達距離が設定より短くなる。
    outSplits[cascadeCount - 1] = shadowDistance;
}

} // namespace

namespace {
/// アトラス (複数の影を 1 枚のテクスチャに並べたもの) の配置。1 分割なら全面、2 分割以上なら 2x2 タイル。
struct ShadowAtlasLayout {
    uint32_t atlasResolution = 1;  ///< アトラス全体の 1 辺の画素数。
    uint32_t tilesPerSide = 1;     ///< 1 辺に並べるタイルの数。
    uint32_t tileSize = 1;         ///< タイル 1 枚の 1 辺の画素数。
};

/// 1 つのカスケードの球と、1 画素が覆うワールド距離。
struct CascadeFit {
    math::Vector3 center;      ///< 球の中心 (テクセルスナップ後)。
    float radius = 0.0f;       ///< 球の半径。
    float texelWorldSize = 0.0f;  ///< 影テクスチャの 1 画素のワールドでの大きさ。
};

/// ライトの向きから決まる、カスケード共通の座標系。
struct CascadeLightFrame {
    math::Vector3 direction;  ///< 光の向き。
    math::Vector3 up;         ///< 光から見たときの上方向。
    math::Matrix4 snapView;   ///< 位置を持たない回転だけのライト空間。テクセルスナップの量子化格子として使う。
    math::Matrix4 snapViewInv; ///< snapView の逆行列。
};

/// カスケードの数に応じて、アトラスのタイルの配置を決める。
/// 1 枚に収めれば影を読む 20 以上のシェーダーがバインドもサンプラーも変えずに済む。解像度とメモリは分割数によらず一定で、変わるのは面積の配分だけ。
ShadowAtlasLayout MakeShadowAtlasLayout(const RenderSettings& settings, int cascadeCount)
{
    ShadowAtlasLayout layout;
    layout.atlasResolution = (std::max)(settings.shadow.mapResolution, 1u);
    layout.tilesPerSide    = (cascadeCount > 1) ? 2u : 1u;
    layout.tileSize        = (std::max)(layout.atlasResolution / layout.tilesPerSide, 1u);
    return layout;
}

/// ライトの向きから、カスケード共通の座標系を作る。光が真上・真下に近いと通常の上方向と平行になるので、そのときだけ別の軸を使う。
CascadeLightFrame MakeCascadeLightFrame(const math::Vector3& lightDirection)
{
    CascadeLightFrame frame;
    frame.direction = lightDirection;
    frame.up = (std::abs(lightDirection.y) > 0.99f) ? math::Vector3{ 1.0f, 0.0f, 0.0f } : math::Vector3{ 0.0f, 1.0f, 0.0f };
    frame.snapView = math::Matrix4::LookAt(math::Vector3::ZERO, lightDirection, frame.up);
    frame.snapViewInv = math::Matrix4::Inverse(frame.snapView);
    return frame;
}

/// 視錐台スライスの外接球を、シーン全体の球 (bounds) の中に収め、テクセルスナップして、カスケードの球を決める。
/// pad が真なら、キャッシュして使い回す遠景のカスケードとして範囲に余白を足す。
CascadeFit FitCascade(const Camera& camera, const ShadowBounds& bounds, const FrustumSliceSphere& slice,
    const CascadeLightFrame& light, uint32_t tileSize, bool pad)
{
    // シーン全体より大きい影ボリュームを作っても無駄なテクセルが増えるだけ。
    CascadeFit fit;
    fit.radius = (std::max)((std::min)(slice.radius, bounds.radius), 1.0f);
    math::Vector3 center = camera.m_position + camera.GetForward() * slice.centerDistance;
    if (fit.radius < bounds.radius) {
        // シーン球からはみ出さないよう、中心をシーン球内へ引き戻す。
        const math::Vector3 offset   = center - bounds.center;
        const float         distance = offset.Length();
        const float         limit    = (std::max)(bounds.radius - fit.radius, 0.0f);
        if (distance > limit && distance > 0.0001f) {
            center = bounds.center + offset * (limit / distance);
        }
    } else {
        center = bounds.center;
    }
    if (pad) {
        fit.radius *= 1.0f + CACHED_SHADOW_PADDING;
    }
    // テクセルスナップ。中心がカメラに追従するとサブテクセルのずれで輪郭が波打つ
    // (shadow swimming)。ライト空間で 1 テクセル単位へ量子化すると標本位置が固定される。
    fit.texelWorldSize = (fit.radius * 2.0f) / static_cast<float>(tileSize);
    math::Vector4 lightSpace = light.snapView * math::Vector4{ center.x, center.y, center.z, 1.0f };
    lightSpace.x = std::floor(lightSpace.x / fit.texelWorldSize) * fit.texelWorldSize;
    lightSpace.y = std::floor(lightSpace.y / fit.texelWorldSize) * fit.texelWorldSize;
    const math::Vector4 snapped = light.snapViewInv * lightSpace;
    fit.center = { snapped.x, snapped.y, snapped.z };
    return fit;
}

/// カスケードの球から、ビュー・射影、視錐台、1 画素の大きさ、分割の遠端、バイアス (自己影を避ける補正) を作る。
ShadowCascade BuildCascade(const CascadeFit& fit, const CascadeLightFrame& light, float sceneRadius, float shadowBias,
    float sliceFar)
{
    // 深度レンジ。ボリュームの外にいる背の高い caster も影を落とせるよう、
    // ライト方向の引きはシーン全体の広がりから取る (near/far を広げても塗る面積は増えない)。
    const float radius     = fit.radius;
    const float pullback   = (std::max)(sceneRadius, radius) + 20.0f;
    const float depthRange = pullback + radius + 20.0f;
    const math::Vector3 eye  = fit.center - light.direction * pullback;
    const math::Matrix4 view = math::Matrix4::LookAt(eye, fit.center, light.up);
    const math::Matrix4 proj = math::Matrix4::Orthographic(-radius, radius, -radius, radius, 1.0f, depthRange);
    ShadowCascade cascade;
    cascade.viewProjection = proj * view;
    cascade.view           = view;
    cascade.eyePos         = eye;
    cascade.frustum        = math::Frustum::FromViewProjection(cascade.viewProjection);
    cascade.texelWorldSize = fit.texelWorldSize;
    cascade.splitFar       = sliceFar;
    // ワールド空間で約 5mm 相当の一定バイアスになるよう深度レンジで正規化する。
    // カスケードごとにレンジが違うので、値もカスケードごとに持つ。
    cascade.biasNDC = (0.005f * shadowBias) / (std::max)(depthRange - 1.0f, 1.0f);
    return cascade;
}

/// @brief 受光する範囲をライトの XY 軸に投影し、影を落とす側の判定だけを絞る。
/// 太陽に向かって延長しても XY は変わらないため、画面外の建物が落とす影も残る。
/// Z と実際の描画行列は変更しない。投影に収まらない手前のタイルからの参照も含める。
void FitReceiverFrustum(ShadowCascade& cascade, const Camera& camera, const ShadowSettings& shadow)
{
    if (IsOrthographicProjection(camera.m_projection) || cascade.viewportSize == 0) {
        return;
    }
    const auto projection = camera.GetProjectionMatrix();
    const float scaleX = std::abs(projection.m[0][0]);
    const float scaleY = std::abs(projection.m[1][1]);
    if (!(scaleX > 0.0f && scaleY > 0.0f)) {
        return;
    }
    // Shadow.hlsli の PCSS 遮蔽物探索は光源半径の 10 倍、最終 PCF は最大 8 テクセル。
    // 補間とテクセル丸め用にさらに 2 テクセル、画面のジッター用に投影幅の 1% を残す。
    const float filter = shadow.pcssEnabled ? std::max(8.0f, 10.0f * std::abs(shadow.pcssLightRadius)) : 0.0f;
    const float border = 2.0f * (std::max(filter, static_cast<float>(shadow.pcfRadius)) + 2.0f)
        / static_cast<float>(cascade.viewportSize);
    const auto forward = camera.GetForward();
    const auto right = camera.GetRight();
    const auto up = camera.GetUp();
    auto clip = cascade.viewProjection;
    for (int axis = 0; axis < 2; ++axis) {
        // 正射影の行はワールド座標から直接 NDC へ変換する。深さ 0 と分割遠端の
        // 断面の和集合を取り、カスケードの境界で両タイルが必要な範囲を残す。
        auto& row = clip.m[axis];
        const math::Vector3 normal{row[0], row[1], row[2]};
        const float eye = math::Vector3::Dot(normal, camera.m_position) + row[3];
        const float center = eye + math::Vector3::Dot(normal, forward) * cascade.splitFar;
        const float extent = 1.01f * cascade.splitFar * (std::abs(math::Vector3::Dot(normal, right)) / scaleX
            + std::abs(math::Vector3::Dot(normal, up)) / scaleY);
        const float lower = std::max(-1.0f, std::min(eye, center - extent) - border);
        const float upper = std::min(1.0f, std::max(eye, center + extent) + border);
        if (!(upper > lower)) {
            return;
        }
        row[3] -= (upper + lower) * 0.5f;
        for (auto& value : row) {
            value *= 2.0f / (upper - lower);
        }
    }
    cascade.frustum = math::Frustum::FromViewProjection(clip);
}

/// アトラス内のタイル位置 (2x2 を左上から Z 字順に埋める) と、アトラス内の UV の矩形を決める。
void AssignAtlasTile(ShadowCascade& cascade, int index, const ShadowAtlasLayout& layout)
{
    const uint32_t tileX = static_cast<uint32_t>(index) % layout.tilesPerSide;
    const uint32_t tileY = static_cast<uint32_t>(index) / layout.tilesPerSide;
    cascade.viewportX    = tileX * layout.tileSize;
    cascade.viewportY    = tileY * layout.tileSize;
    cascade.viewportSize = layout.tileSize;
    const float atlas   = static_cast<float>(layout.atlasResolution);
    const float uvScale = static_cast<float>(layout.tileSize) / atlas;
    cascade.atlasRect = {
        static_cast<float>(cascade.viewportX) / atlas,
        static_cast<float>(cascade.viewportY) / atlas,
        uvScale, uvScale
    };
}
} // namespace

PreparedShadows PrepareShadows(const Camera& camera, const RenderSettings& settings,
    const ShadowBounds& bounds, const math::Vector3& lightDirection, const ShadowFit& fit)
{
    // カスケードシャドウ (CSM) の領域をすべて計算して返す。
    // 1 枚の影の画像で遠くまで覆うと足元が粗くなるので、視錐台を距離で区切り、手前ほど狭い範囲に 1 枚ずつ割り当てて、足元の精細さを保つ。
    // 結果: 各カスケードのビュー・射影行列、アトラス内の位置、1 画素の大きさ、バイアスなど。
    // 精細さを決めるのは解像度ではなく「1 テクセルが覆うワールド距離」。単一マップでは
    // 到達距離を伸ばすと分母が伸びるだけで、近距離の精細さと両立しない。
    // shadowBounds (シーン全体) は「これ以上大きくしない」上限としてだけ使う。
    PreparedShadows result;
    const int cascadeCount = std::clamp(settings.shadow.cascadeCount, 1, fbzz::renderer::kMaxShadowCascades);
    result.count = cascadeCount;
    const ShadowAtlasLayout layout = MakeShadowAtlasLayout(settings, cascadeCount);

    // 影が届く最大距離。ライトに手動の指定があればそれを、無ければ設定の自動値を使う。
    const float shadowDistance = (fit.distance > 0.0f)
        ? (std::max)(fit.distance, 1.0f)
        : (std::max)(settings.shadow.autoFitDistance, 1.0f);
    float cascadeSplits[fbzz::renderer::kMaxShadowCascades] = {};
    // カスケードの境目の距離を求める。
    ComputeCascadeSplits((std::max)(camera.m_near, 0.01f), shadowDistance,
                         cascadeCount, settings.shadow.cascadeSplitLambda, cascadeSplits);
    const CascadeLightFrame light = MakeCascadeLightFrame(lightDirection);

    auto& cascades = result.cascades;
    float cascadeSliceNear = (std::max)(camera.m_near, 0.01f);
    for (int i = 0; i < cascadeCount; ++i) {
        const float sliceFar = cascadeSplits[i];
        // このカスケードが担当する視錐台スライスの外接球 (向きに依存しないので回転で脈動しない)。
        const FrustumSliceSphere slice = ComputeFrustumSliceSphere(camera, cascadeSliceNear, sliceFar);
        const bool pad = fit.padCachedCascades && i >= std::min(2, cascadeCount - 1);
        const CascadeFit cascadeFit = FitCascade(camera, bounds, slice, light, layout.tileSize, pad);
        cascades[i] = BuildCascade(cascadeFit, light, bounds.radius, fit.bias, sliceFar);
        AssignAtlasTile(cascades[i], i, layout);
        // キャッシュを使うタイルの描画範囲は、カメラが移動しても全域のまま保持する。
        // 最遠タイルも従来どおり lightVP を直接参照する描画に備えて残す。
        if (!pad && i + 1 < cascadeCount) {
            FitReceiverFrustum(cascades[i], camera, settings.shadow);
        }
        cascadeSliceNear = sliceFar;
    }

    // 単一のライト行列で足りるパス (パーティクル自己影など) 向けの代表値。
    // 到達範囲を最も広く覆う最遠カスケードを渡す。ビルボードの正対に view の内訳が要るので、
    // view と viewProjection は必ず同じカスケードから対で渡す。
    const ShadowCascade& widestCascade = cascades[cascadeCount - 1];
    result.lightVP = widestCascade.viewProjection;
    result.lightView = widestCascade.view;
    result.lightPos = widestCascade.eyePos;
    return result;
}

/// @see https://www.cryengine.com/docs/static/engines/cryengine-3/categories/1114113/pages/21267738 Cached Shadows: Placement and Update。
bool PrepareShadowCascadeCache(ShadowCascadeCache& cache, PreparedShadows& shadows,
    const Camera& camera, const math::Vector3& lightDirection, const FarShadowCacheKey& key, const CascadeSlot& slot)
{
    const auto [frame, index] = slot;
    // 遠景のカスケードを前フレームの結果で使い回せるかを判定する。
    // 署名を毎フレーム検証できる静止光では、周期だけを理由に投影を作り直さない。
    // 使い回せるなら、前のカスケードの内容へ差し替えて true を返し、そうでなければ今回のカスケードを新しい基準として保存する。
    constexpr float MIN_CAMERA_FORWARD_DOT = 0.966f;
    constexpr float MIN_LIGHT_DIRECTION_DOT = 0.9999905f;
    if (index <= 0 || index >= shadows.count) {
        return false;
    }
    const bool farthest = index == shadows.count - 1;
    const uint64_t interval = farthest ? 8u : 4u;
    const uint64_t phase = farthest ? 0u : 2u;
    auto& cascade = shadows.cascades[index];
    const float precedingSplit = shadows.cascades[index - 1].splitFar;
    const auto cameraForward = camera.GetForward();
    const float radius = cache.cascade.texelWorldSize * static_cast<float>(cache.cascade.viewportSize) * 0.5f;
    // 投影の余白を一部残し、テクセル丸めとライトの微小回転でも受光範囲が端から外れないようにする。
    const float translationLimit = radius * CACHED_SHADOW_PADDING * 0.5f;
    // 公開済みの深度で光軸と解像度が変わらない場合に限る。移動量は初回の投影から測り、
    // 微小な移動を繰り返しても余白を使い切る前に描き直す。回転する光は従来の周期を守る。
    const bool stable = cache.contentKey != 0 && cache.lightDirection.x == lightDirection.x
        && cache.lightDirection.y == lightDirection.y && cache.lightDirection.z == lightDirection.z
        && cascade.texelWorldSize > 0.0f && cascade.biasNDC != 0.0f;
    const bool inPeriod = frame % interval != phase && frame - cache.updateFrame < interval;
    const bool reuse = cache.valid && cache.key == key && frame == cache.previousFrame + 1
        && (stable || inPeriod) && cache.precedingSplit == precedingSplit
        && cache.cascade.splitFar == cascade.splitFar && cache.cascade.viewportSize == cascade.viewportSize
        && cache.cascade.viewportX == cascade.viewportX && cache.cascade.viewportY == cascade.viewportY
        && std::abs(cache.cascade.texelWorldSize - cascade.texelWorldSize) <= cache.cascade.texelWorldSize * 0.01f
        && std::abs(cache.cascade.biasNDC - cascade.biasNDC) <= std::abs(cache.cascade.biasNDC) * 0.01f
        && math::Vector3::Dot(cache.cameraForward, cameraForward) >= MIN_CAMERA_FORWARD_DOT
        && math::Vector3::Dot(cache.lightDirection, lightDirection) >= MIN_LIGHT_DIRECTION_DOT
        && (std::abs(cache.lightDirection.y) > 0.99f) == (std::abs(lightDirection.y) > 0.99f)
        && (cascade.eyePos - cache.cascade.eyePos).Length() <= translationLimit;

    cache.previousFrame = frame;
    if (reuse) {
        cascade = cache.cascade;
        if (farthest) {
            shadows.lightVP = cascade.viewProjection;
            shadows.lightView = cascade.view;
            shadows.lightPos = cascade.eyePos;
        }
    } else {
        cache.valid = false;
        cache.cascade = cascade;
        cache.key = key;
        cache.cameraForward = cameraForward;
        cache.lightDirection = lightDirection;
        cache.updateFrame = frame;
        cache.precedingSplit = precedingSplit;
    }
    return reuse;
}

} // namespace fbzz::renderer
