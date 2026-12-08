/// @file    ParticleCodecTests.cpp
/// @brief   カーブ / グラデーションの TOML 往復が値を落とさないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-08
/// @brief エフェクトの見た目は .mat と .particle に散らばった数十項目で決まる。
/// @brief 往復で 1 項目でも落ちると、開き直したときにその項目だけ既定値へ戻る ──
/// @brief 「昨日いじった炎が今日は違う」という、履歴からも追えない壊れ方をする。
#include <TestKit/TestKit.hpp>
#include <Engine/Asset/VFX/Particles/ParticleEmitterPresets.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Engine/Asset/VFX/Particles/ParticleEmitterAssetCodec.hpp>
#include <Engine/Asset/VFX/Particles/ParticleEmitterDocumentMigration.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleCurve.hpp>

#include <toml++/toml.hpp>

namespace fbzz::tests {
namespace {

/// @brief 既定値と全部違うカーブ。«書き忘れた項目» を既定値との一致で炙り出す。
renderer::ParticleCurve DistinctCurve()
{
    renderer::ParticleCurve curve;
    curve.keys[0]       = { 0.0f, 0.25f };
    curve.keys[1]       = { 0.3f, 1.5f };
    curve.keys[2]       = { 0.7f, 0.75f };
    curve.keys[3]       = { 1.0f, 0.0f };
    curve.keyCount      = 4;
    curve.interpolation = renderer::ParticleCurveInterpolation::Smooth;
    return curve;
}

renderer::ParticleGradient DistinctGradient()
{
    renderer::ParticleGradient gradient;
    // HDR の RGB
    gradient.keys[0]     = { 0.0f, { 2.0f, 0.5f, 0.25f, 1.0f } };
    gradient.keys[1]     = { 0.6f, { 1.0f, 1.0f, 0.0f, 0.5f } };
    gradient.keys[2]     = { 1.0f, { 0.0f, 0.0f, 0.0f, 0.0f } };
    gradient.keyCount    = 3;
    gradient.interpolation = renderer::ParticleCurveInterpolation::Step;
    return gradient;
}

/// @brief 1 つのテーブルへ書き出し、同じキーで読み戻す。
renderer::ParticleCurve RoundTrip(const renderer::ParticleCurve& curve)
{
    toml::table root;
    root.insert("curve", asset::SerializeParticleCurve(curve));

    renderer::ParticleCurve restored;
    asset::DeserializeParticleCurve(root, "curve", restored);
    return restored;
}

renderer::ParticleGradient RoundTrip(const renderer::ParticleGradient& gradient)
{
    toml::table root;
    root.insert("gradient", asset::SerializeParticleGradient(gradient));

    renderer::ParticleGradient restored;
    asset::DeserializeParticleGradient(root, "gradient", restored);
    return restored;
}

} /// @note namespace

class ParticleCodecTest : public testkit::EngineFixture {};

/// @name カーブ

/// @brief Curve keeps its keys through a round trip.
TEST_F(ParticleCodecTest, CurveKeepsItsKeysThroughARoundTrip)
{
    const renderer::ParticleCurve original = DistinctCurve();

    const renderer::ParticleCurve restored = RoundTrip(original);

    ASSERT_EQ(restored.keyCount, original.keyCount);
    for (std::uint32_t i = 0; i < original.keyCount; ++i) {
        EXPECT_NEAR(restored.keys[i].time, original.keys[i].time, testkit::kTolerance) << i;
        EXPECT_NEAR(restored.keys[i].value, original.keys[i].value, testkit::kTolerance) << i;
    }
}

/// @brief Curve keeps its interpolation mode.
TEST_F(ParticleCodecTest, CurveKeepsItsInterpolationMode)
{
    // モードを落とすと «なめらかにしたカーブが折れ線に戻る»。値は合っているので気づけない。
    const renderer::ParticleCurve restored = RoundTrip(DistinctCurve());

    EXPECT_EQ(restored.interpolation, renderer::ParticleCurveInterpolation::Smooth);
}

/// @brief Curve evaluates the same after a round trip.
TEST_F(ParticleCodecTest, CurveEvaluatesTheSameAfterARoundTrip)
{
    // 最終的に一致していてほしいのは «同じ時刻で同じ値» であること。
    const renderer::ParticleCurve original = DistinctCurve();
    const renderer::ParticleCurve restored = RoundTrip(original);

    for (int step = 0; step <= 20; ++step) {
        const float t = static_cast<float>(step) / 20.0f;

        EXPECT_NEAR(restored.Evaluate(t), original.Evaluate(t), testkit::kLooseTolerance)
            << "t=" << t;
    }
}

/// @brief Deserialising a missing key leaves the target alone.
TEST_F(ParticleCodecTest, DeserialisingAMissingKeyLeavesTheTargetAlone)
{
    // 古い .particle には新しい項目が無い。読めなくなるのではなく既定値のまま残す。
    const toml::table empty;
    renderer::ParticleCurve curve = DistinctCurve();

    asset::DeserializeParticleCurve(empty, "curve", curve);

    EXPECT_EQ(curve.keyCount, 4u);
    EXPECT_EQ(curve.interpolation, renderer::ParticleCurveInterpolation::Smooth);
}

/// @name グラデーション

/// @brief Gradient keeps every channel through a round trip.
TEST_F(ParticleCodecTest, GradientKeepsEveryChannelThroughARoundTrip)
{
    const renderer::ParticleGradient original = DistinctGradient();

    const renderer::ParticleGradient restored = RoundTrip(original);

    ASSERT_EQ(restored.keyCount, original.keyCount);
    for (std::uint32_t i = 0; i < original.keyCount; ++i) {
        EXPECT_NEAR(restored.keys[i].time, original.keys[i].time, testkit::kTolerance) << i;
        EXPECT_VEC4_NEAR(restored.keys[i].color, original.keys[i].color,
                         testkit::kLooseTolerance)
            << i;
    }
}

/// @brief Gradient keeps HDR values above one.
TEST_F(ParticleCodecTest, GradientKeepsHdrValuesAboveOne)
{
    // RGB は 1 を超えてよい (HDR)。保存時にクランプすると発光が死ぬ。
    const renderer::ParticleGradient restored = RoundTrip(DistinctGradient());

    EXPECT_GT(restored.keys[0].color.x, 1.0f);
}

/// @brief Gradient keeps its interpolation mode.
TEST_F(ParticleCodecTest, GradientKeepsItsInterpolationMode)
{
    const renderer::ParticleGradient restored = RoundTrip(DistinctGradient());

    EXPECT_EQ(restored.interpolation, renderer::ParticleCurveInterpolation::Step);
}

/// @brief Gradient evaluates the same after a round trip.
TEST_F(ParticleCodecTest, GradientEvaluatesTheSameAfterARoundTrip)
{
    const renderer::ParticleGradient original = DistinctGradient();
    const renderer::ParticleGradient restored = RoundTrip(original);

    for (int step = 0; step <= 20; ++step) {
        const float t = static_cast<float>(step) / 20.0f;

        EXPECT_VEC4_NEAR(restored.Evaluate(t), original.Evaluate(t), testkit::kLooseTolerance)
            << "t=" << t;
    }
}

/// @brief A default curve survives the round trip unchanged.
TEST_F(ParticleCodecTest, ADefaultCurveSurvivesTheRoundTripUnchanged)
{
    // 既定値そのものが往復で変わると、触っていないエフェクトの差分が出る。
    const renderer::ParticleCurve original;

    const renderer::ParticleCurve restored = RoundTrip(original);

    EXPECT_EQ(restored.keyCount, original.keyCount);
    EXPECT_EQ(restored.interpolation, original.interpolation);
    EXPECT_NEAR(restored.Evaluate(0.5f), original.Evaluate(0.5f), testkit::kTolerance);
}

/// @name 内蔵の流れ (localForces)
/// @brief 乱流・周回・放射は個別フィールドから流れのリストへ移り、さらに 2026-09-16 に
/// @brief 単位が加速度 [m/s^2] から流速 [m/s] へ変わった。重力と空気抵抗は «媒質の運動ではない»
/// @brief ので gravity / flowCoupling としてリストの外に出ている。
/// @brief ここが落ちると、既存のエフェクトが全部その場に浮くか、逆に一斉に減速する。

const scene::FlowFieldSettings* FindForce(
    const scene::ParticleEmitterSettings& emitter, scene::FlowFieldType type)
{
    return emitter.FindLocalForce(type);
}

/// @brief 旧形式の表を移行ツールと同じ経路 (Detect → Migrate) で現行形式へ書き換えてから読む。
void MigrateThenRead(toml::table& legacy, scene::ParticleEmitterSettings& emitter)
{
    EXPECT_TRUE(asset::ParticleEmitterDocumentNeedsMigration(legacy));
    EXPECT_TRUE(asset::MigrateParticleEmitterDocument(
        legacy, asset::DetectParticleEmitterDocumentVersion(legacy)));
    EXPECT_FALSE(asset::ParticleEmitterDocumentNeedsMigration(legacy));
    asset::DeserializeParticleEmitterSettings(legacy, emitter);
}

/// @brief 旧 strength [m/s^2] を流速 [m/s] へ写す換算 (1 / 当時の既定の結合係数 5.0)。
constexpr float kToFlow = 1.0f / 5.0f;

/// @brief Legacy gravity key becomes the emitter gravity.
TEST_F(ParticleCodecTest, LegacyGravityKeyBecomesTheEmitterGravity)
{
    toml::table legacy;
    legacy.insert("gravity", toml::array{ 0.0, -9.8, 0.0 });

    scene::ParticleEmitterSettings emitter;
    MigrateThenRead(legacy, emitter);

    // 重力は加速度のまま。場に相乗りしていたのをエミッターの枠へ戻すだけで換算は無い。
    EXPECT_VEC3_NEAR(emitter.gravity, math::Vector3(0.0f, -9.8f, 0.0f), testkit::kTolerance);
    EXPECT_EQ(FindForce(emitter, scene::FlowFieldType::Uniform), nullptr)
        << "重力が流れとして残ると、環境流と二重に掛かる";
}

/// @brief Checks legacy motion keys become the matching flows.
TEST_F(ParticleCodecTest, LegacyMotionKeysBecomeTheMatchingFlows)
{
    toml::table legacy;
    legacy.insert("gravity", toml::array{ 0.0, -5.0, 0.0 });
    legacy.insert("velocityDamping", 2.5);
    legacy.insert("noiseStrength", 3.0);
    legacy.insert("noiseFrequency", 1.25);
    legacy.insert("noiseSpeed", 2.0);
    legacy.insert("orbitalVelocity", 4.0);
    legacy.insert("orbitalAxis", toml::array{ 0.0, 0.0, 1.0 });
    legacy.insert("radialVelocity", -1.5);

    scene::ParticleEmitterSettings emitter;
    MigrateThenRead(legacy, emitter);

    // 旧 velocityDamping [1/s] と新 flowCoupling [1/s] は同じ単位。換算しない。
    EXPECT_NEAR(emitter.flowCoupling, 2.5f, testkit::kTolerance);
    EXPECT_VEC3_NEAR(emitter.gravity, math::Vector3(0.0f, -5.0f, 0.0f), testkit::kTolerance);

    const auto* curl = FindForce(emitter, scene::FlowFieldType::Curl);
    ASSERT_NE(curl, nullptr);
    EXPECT_NEAR(curl->strength, 3.0f * kToFlow, testkit::kTolerance);
    EXPECT_NEAR(curl->noiseFrequency, 1.25f, testkit::kTolerance);
    EXPECT_NEAR(curl->noiseSpeed, 2.0f, testkit::kTolerance);

    const auto* vortex = FindForce(emitter, scene::FlowFieldType::Vortex);
    ASSERT_NE(vortex, nullptr);
    EXPECT_NEAR(vortex->strength, 4.0f * kToFlow, testkit::kTolerance);
    EXPECT_VEC3_NEAR(vortex->direction, math::Vector3(0.0f, 0.0f, 1.0f), testkit::kTolerance);
    // 周回はエミッター原点まわりの運動。World にすると原点が世界の中心へ飛ぶ。
    EXPECT_EQ(vortex->space, scene::FlowFieldSpace::Emitter);

    // 旧 radialVelocity の負値は «吸い込み»。Source の負の強さと同じ規約なので符号を保つ。
    const auto* source = FindForce(emitter, scene::FlowFieldType::Source);
    ASSERT_NE(source, nullptr);
    EXPECT_NEAR(source->strength, -1.5f * kToFlow, testkit::kTolerance);
    EXPECT_EQ(source->space, scene::FlowFieldSpace::Emitter);
}

/// @brief Legacy file without motion keys gets no flows.
TEST_F(ParticleCodecTest, LegacyFileWithoutMotionKeysGetsNoFlows)
{
    // 旧ファイルが gravity を書いていない = 既定 (0,-5,0) だった、が正しい復元。
    toml::table legacy;
    legacy.insert("emitRate", 10.0);

    scene::ParticleEmitterSettings emitter;
    MigrateThenRead(legacy, emitter);

    EXPECT_TRUE(emitter.localForces.empty());
    EXPECT_VEC3_NEAR(emitter.gravity, scene::kDefaultParticleGravity, testkit::kTolerance);
}

/// @brief 2026-09-11〜09-16 の形式 (localForces はあるが flowCoupling が無い)。
/// @brief 下向きの Uniform は重力、Drag は結合係数、それ以外は加速度 → 流速。
TEST_F(ParticleCodecTest, LegacyAccelerationForcesBecomeFlowSpeeds)
{
    toml::table wind;
    wind.insert("fieldType", static_cast<std::int64_t>(scene::FlowFieldType::Uniform));
    wind.insert("space", static_cast<std::int64_t>(scene::FlowFieldSpace::World));
    wind.insert("direction", toml::array{ 0.0, -1.0, 0.0 });
    wind.insert("strength", 5.0);
    wind.insert("radius", 0.0);

    // 廃止した型 (Drag = 5) は enum に無いので整数で書く。
    toml::table drag;
    drag.insert("fieldType", static_cast<std::int64_t>(5));
    drag.insert("strength", 2.0);

    toml::table breeze;
    breeze.insert("fieldType", static_cast<std::int64_t>(scene::FlowFieldType::Uniform));
    breeze.insert("space", static_cast<std::int64_t>(scene::FlowFieldSpace::World));
    breeze.insert("direction", toml::array{ 1.0, 0.0, 0.0 });
    breeze.insert("strength", 10.0);
    breeze.insert("radius", 3.0);

    toml::table legacy;
    legacy.insert("localForces", toml::array{ wind, drag, breeze });

    scene::ParticleEmitterSettings emitter;
    MigrateThenRead(legacy, emitter);

    // 真下を向いた World の Uniform は重力へ。残るのは横向きの 1 本だけ。
    EXPECT_VEC3_NEAR(emitter.gravity, math::Vector3(0.0f, -5.0f, 0.0f), testkit::kTolerance);
    EXPECT_NEAR(emitter.flowCoupling, 2.0f, testkit::kTolerance);
    ASSERT_EQ(emitter.localForces.size(), 1u);
    EXPECT_EQ(emitter.localForces[0].fieldType, scene::FlowFieldType::Uniform);
    EXPECT_NEAR(emitter.localForces[0].strength, 10.0f * kToFlow, testkit::kTolerance);
}

/// @brief 移行は冪等で、現行の書き出しは移行を要さない。
TEST_F(ParticleCodecTest, MigrationIsIdempotentAndCurrentOutputNeedsNone)
{
    toml::table legacy;
    legacy.insert("velocityDamping", 2.5);
    legacy.insert("radialVelocity", 1.0);
    EXPECT_EQ(asset::DetectParticleEmitterDocumentVersion(legacy), 0);
    EXPECT_TRUE(asset::MigrateParticleEmitterDocument(legacy, 0));
    EXPECT_EQ(asset::DetectParticleEmitterDocumentVersion(legacy), asset::kParticleEmitterDocumentVersion);
    EXPECT_FALSE(asset::MigrateParticleEmitterDocument(
        legacy, asset::DetectParticleEmitterDocumentVersion(legacy)))
        << "2 回目は何も変えない";

    const toml::table current = asset::SerializeParticleEmitterSettings(scene::ParticleEmitterSettings{});
    EXPECT_FALSE(asset::ParticleEmitterDocumentNeedsMigration(current));
}

/// @brief 受け取り側のキー名・色空間・見た目キーの旧形式を現行へ写すか取り除く。
TEST_F(ParticleCodecTest, MigrationRenamesOldKeysAndDropsLookKeys)
{
    toml::table legacy;
    legacy.insert("flowCoupling", 3.0);
    legacy.insert("receiveForceFields", false);
    legacy.insert("forceFieldChannels", static_cast<std::int64_t>(6));
    legacy.insert("gradientColorSpace", static_cast<std::int64_t>(1));
    legacy.insert("softParticles", true);
    legacy.insert("blendMode", static_cast<std::int64_t>(2));

    EXPECT_TRUE(asset::ParticleEmitterDocumentNeedsMigration(legacy));
    EXPECT_TRUE(asset::MigrateParticleEmitterDocument(
        legacy, asset::DetectParticleEmitterDocumentVersion(legacy)));

    EXPECT_FALSE(legacy.contains("receiveForceFields"));
    EXPECT_FALSE(legacy.contains("forceFieldChannels"));
    EXPECT_FALSE(legacy.contains("gradientColorSpace"));
    EXPECT_FALSE(legacy.contains("softParticles"));
    EXPECT_FALSE(legacy.contains("blendMode"));
    EXPECT_EQ(legacy["receiveFlowFields"].value_or(true), false);
    EXPECT_EQ(legacy["flowFieldChannels"].value_or(std::int64_t{ 0 }), 6);
    EXPECT_EQ(legacy["colorGradient"]["space"].value_or(std::int64_t{ -1 }), 1);

    scene::ParticleEmitterSettings emitter;
    asset::DeserializeParticleEmitterSettings(legacy, emitter);
    EXPECT_FALSE(emitter.receiveFlowFields);
    EXPECT_EQ(emitter.flowFieldChannels, 6u);
}

/// @brief 欠番の型 (旧 Drag) を読んだ力は無効にして流れとして働かせない。
TEST_F(ParticleCodecTest, RetiredFlowTypeIsDisabledByTheReader)
{
    toml::table drag;
    drag.insert("fieldType", static_cast<std::int64_t>(5));
    drag.insert("strength", 2.0);

    toml::array forces;
    forces.push_back(drag);
    toml::table current;
    current.insert("flowCoupling", 1.0);
    current.insert("localForces", std::move(forces));

    scene::ParticleEmitterSettings emitter;
    asset::DeserializeParticleEmitterSettings(current, emitter);

    ASSERT_EQ(emitter.localForces.size(), 1u);
    EXPECT_FALSE(emitter.localForces[0].enabled);
}

/// @brief An empty flow list survives the round trip.
TEST_F(ParticleCodecTest, AnEmptyFlowListSurvivesTheRoundTrip)
{
    // «流れを全部消した» と «旧ファイル» は区別が要る。前者で既定が復活すると、
    // 意図して止めたエフェクトが開き直すたびに動き始める。
    scene::ParticleEmitterSettings original;
    original.localForces.clear();
    original.flowCoupling = 1.25f;
    original.gravity = { 0.0f, 0.0f, 0.0f };
    original.randomStartRotation = false;

    scene::ParticleEmitterSettings restored;
    asset::DeserializeParticleEmitterSettings(
        asset::SerializeParticleEmitterSettings(original), restored);

    EXPECT_TRUE(restored.localForces.empty());
    EXPECT_NEAR(restored.flowCoupling, 1.25f, testkit::kTolerance);
    EXPECT_VEC3_NEAR(restored.gravity, math::Vector3::ZERO, testkit::kTolerance);
    EXPECT_FALSE(restored.randomStartRotation);
}

/// @brief A baked flow survives the round trip.
TEST_F(ParticleCodecTest, ABakedFlowSurvivesTheRoundTrip)
{
    scene::ParticleEmitterSettings original;
    original.localForces.clear();
    scene::FlowFieldSettings field;
    field.fieldType          = scene::FlowFieldType::Baked;
    field.space              = scene::FlowFieldSpace::Emitter;
    field.strength           = 3.5f;
    field.vectorFieldPath    = "Assets/VFX/Tornado_Velocity.png";
    field.vectorFieldExtents = { 2.0f, 8.0f, 2.0f };
    original.localForces.push_back(field);

    scene::ParticleEmitterSettings restored;
    asset::DeserializeParticleEmitterSettings(
        asset::SerializeParticleEmitterSettings(original), restored);

    ASSERT_EQ(restored.localForces.size(), 1u);
    const auto& r = restored.localForces[0];
    EXPECT_EQ(r.fieldType, scene::FlowFieldType::Baked);
    EXPECT_EQ(r.space, scene::FlowFieldSpace::Emitter);
    EXPECT_NEAR(r.strength, 3.5f, testkit::kTolerance);
    EXPECT_EQ(r.vectorFieldPath, "Assets/VFX/Tornado_Velocity.png");
    EXPECT_VEC3_NEAR(r.vectorFieldExtents, math::Vector3(2.0f, 8.0f, 2.0f), testkit::kTolerance);
}


/// @brief Starters replace conflicting modules and keep identity controls.
TEST_F(ParticleCodecTest, StartersReplaceConflictingModulesAndKeepIdentityControls)
{
    for (const auto& preset : asset::ParticleEmitterPresets()) {
        scene::ParticleEmitterSettings settings;
        settings.enabled = false;
        settings.randomSeed = 17;
        settings.subEmitterScopeRoot = {7, 3};
        settings.useSpeedSizeCurve = true;
        settings.light.lightEnabled = true;
        settings.collisionMode = scene::ParticleCollisionMode::Physics;
        settings.deathSubEmitter = "OldEmitter";
        settings.rateOverDistance = 900.0f;
        asset::ApplyParticleEmitterPreset(settings, preset.id);
        EXPECT_FALSE(settings.enabled);
        EXPECT_EQ(settings.randomSeed, 17u);
        EXPECT_EQ(settings.subEmitterScopeRoot, (scene::EntityID{7, 3}));
        EXPECT_FALSE(settings.light.lightEnabled);
        EXPECT_FALSE(settings.useSpeedSizeCurve);
        EXPECT_EQ(settings.collisionMode, scene::ParticleCollisionMode::None);
        EXPECT_TRUE(settings.deathSubEmitter.empty());
        EXPECT_LT(settings.rateOverDistance, 900.0f);
        EXPECT_FALSE(settings.receiveFlowFields);
    }
}

/// @brief Starter modules and material references survive serialization.
TEST_F(ParticleCodecTest, StarterModulesAndMaterialReferencesSurviveSerialization)
{
    for (const auto& preset : asset::ParticleEmitterPresets()) {
        SCOPED_TRACE(preset.name);
        scene::ParticleEmitterSettings original;
        asset::ApplyParticleEmitterPreset(original, preset.id);
        scene::ParticleEmitterSettings restored;
        asset::DeserializeParticleEmitterSettings(asset::SerializeParticleEmitterSettings(original), restored);
        EXPECT_EQ(restored.materialPath, original.materialPath);
        EXPECT_EQ(restored.maxParticles, original.maxParticles);
        EXPECT_EQ(restored.simulationMode, original.simulationMode);
        EXPECT_EQ(restored.trail.trailEnabled, original.trail.trailEnabled);
        EXPECT_EQ(restored.trail.trailRibbon, original.trail.trailRibbon);
        EXPECT_EQ(restored.bursts.size(), original.bursts.size());
        EXPECT_EQ(restored.useSizeCurve, original.useSizeCurve);
        EXPECT_EQ(restored.useColorGradient, original.useColorGradient);
        EXPECT_EQ(restored.colorGradient.colorSpace, original.colorGradient.colorSpace);
        for (int step = 0; step <= 10; ++step) {
            const float t = step * 0.1f;
            EXPECT_NEAR(restored.sizeCurve.Evaluate(t), original.sizeCurve.Evaluate(t), testkit::kTolerance);
            EXPECT_VEC4_NEAR(restored.colorGradient.EvaluateLinear(t), original.colorGradient.EvaluateLinear(t), testkit::kLooseTolerance);
        }
    }
}

} /// @note namespace fbzz::tests
