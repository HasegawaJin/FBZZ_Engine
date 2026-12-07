/// @file    SequenceAssetRoundTripTests.cpp
/// @brief   SequenceAsset の Reflect による読み書きが、値・キー名・ファイル上の構造を保つことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Asset/Animation/Sequences/SequenceAsset.hpp>
#include <toml++/toml.hpp>
#include <cmath>
#include <limits>
#include <string>

namespace fbzz::tests {
namespace {

using SequenceAssetRoundTripTest = testkit::EngineFixture;

/// @brief 7 種のトラックすべてに既定値以外を入れた設定を作る。
asset::SequenceAsset MakeDistinctSequence()
{
    asset::SequenceAsset sequence;
    sequence.name = "Intro";
    sequence.duration = 12.5;
    sequence.wrapMode = asset::SequenceWrapMode::HoldEnd;
    sequence.timeMode = asset::SequenceTimeMode::Unscaled;

    asset::SequenceTrack animation;
    animation.type = asset::SequenceTrackType::Animation;
    animation.name = "Anim";
    animation.binding = "hero";
    animation.muted = true;
    animation.layerName = "Upper";
    asset::SequenceAnimationClip clip;
    clip.start = 1.25;
    clip.duration = 2.5;
    clip.clipName = "Run";
    clip.speed = 1.5f;
    clip.loop = true;
    clip.clipIn = 0.5;
    clip.blendIn = 0.25f;
    clip.blendOut = 0.125f;
    animation.animationClips = { clip };

    asset::SequenceTrack transform;
    transform.type = asset::SequenceTrackType::Transform;
    transform.binding = "door";
    transform.restoreOnStop = false;
    transform.space = asset::SequenceTransformSpace::RelativeToStart;
    transform.interp = asset::AnimInterp::Step;
    transform.positions = { { 0.0, { 1.0f, 2.0f, 3.0f } }, { 1.5, { 4.0f, 5.0f, 6.0f } } };
    transform.rotations = { { 0.5, math::Quaternion{ 0.0f, 0.5f, 0.0f, 0.5f } } };
    transform.scales = { { 2.0, { 2.0f, 2.0f, 2.0f } } };

    asset::SequenceTrack property;
    property.type = asset::SequenceTrackType::Property;
    property.binding = "lamp";
    property.property.targetType = asset::AnimTargetType::MaterialProperty;
    property.property.valueType = asset::AnimValueType::Float;
    property.property.interp = asset::AnimInterp::Cubic;
    property.property.propertyName = "emission";
    property.property.materialSlot = 2;
    property.property.floatKeys = { { 0.0, 1.0f, 0.5f, 0.25f }, { 1.0, 2.0f, 0.0f, 0.0f } };
    property.property.intKeys = { { 0.25, 7 } };
    property.property.boolKeys = { { 0.75, true } };
    property.property.vector4Keys = { { 0.5, { 1.0f, 0.5f, 0.25f, 0.125f } } };

    asset::SequenceTrack activation;
    activation.type = asset::SequenceTrackType::Activation;
    activation.binding = "fx";
    activation.ranges = { { 1.0, 2.0 }, { 3.0, 4.5 } };

    asset::SequenceTrack audio;
    audio.type = asset::SequenceTrackType::Audio;
    audio.audioClips = { { 0.5, "", "BGM", 0.75f, true, 9.0 }, { 2.0, "", "SE", 1.0f, false, 0.0 } };

    asset::SequenceTrack vfx;
    vfx.type = asset::SequenceTrackType::VFX;
    vfx.binding = "spark";
    vfx.vfxClips = { { 1.0, 3.0, false } };

    asset::SequenceTrack events;
    events.type = asset::SequenceTrackType::Event;
    events.eventKeys = { { 0.5, "boss.entry", 3, 0.5f }, { 1.0, "boss.exit", 0, 0.0f } };

    sequence.tracks = { animation, transform, property, activation, audio, vfx, events };
    return sequence;
}

} // namespace

/// @brief 書き → 読み → 書きで本文が一致し、主要な値も同じになる。
TEST_F(SequenceAssetRoundTripTest, WriteReadWriteKeepsEveryValue)
{
    const asset::SequenceAsset source = MakeDistinctSequence();
    std::string first;
    ASSERT_TRUE(asset::SerializeSequenceAsset(source, first));

    asset::SequenceAsset restored;
    ASSERT_TRUE(asset::LoadSequenceAssetFromToml(first, restored));
    std::string second;
    ASSERT_TRUE(asset::SerializeSequenceAsset(restored, second));
    EXPECT_EQ(second, first);

    EXPECT_EQ(restored.name, "Intro");
    EXPECT_DOUBLE_EQ(restored.duration, 12.5);
    EXPECT_EQ(restored.wrapMode, asset::SequenceWrapMode::HoldEnd);
    EXPECT_EQ(restored.timeMode, asset::SequenceTimeMode::Unscaled);
    ASSERT_EQ(restored.tracks.size(), source.tracks.size());
    EXPECT_TRUE(restored.tracks[0].muted);
    EXPECT_EQ(restored.tracks[0].layerName, "Upper");
    ASSERT_EQ(restored.tracks[0].animationClips.size(), 1u);
    EXPECT_DOUBLE_EQ(restored.tracks[0].animationClips[0].clipIn, 0.5);
    EXPECT_FLOAT_EQ(restored.tracks[0].animationClips[0].speed, 1.5f);
    EXPECT_FALSE(restored.tracks[1].restoreOnStop);
    EXPECT_EQ(restored.tracks[1].space, asset::SequenceTransformSpace::RelativeToStart);
    EXPECT_EQ(restored.tracks[1].interp, asset::AnimInterp::Step);
    ASSERT_EQ(restored.tracks[1].positions.size(), 2u);
    EXPECT_FLOAT_EQ(restored.tracks[1].positions[1].value.z, 6.0f);
    ASSERT_EQ(restored.tracks[1].rotations.size(), 1u);
    EXPECT_FLOAT_EQ(restored.tracks[1].rotations[0].value.w, 0.5f);
    EXPECT_EQ(restored.tracks[2].property.targetType, asset::AnimTargetType::MaterialProperty);
    EXPECT_EQ(restored.tracks[2].property.materialSlot, 2);
    ASSERT_EQ(restored.tracks[2].property.floatKeys.size(), 2u);
    EXPECT_FLOAT_EQ(restored.tracks[2].property.floatKeys[0].outTangent, 0.25f);
    ASSERT_EQ(restored.tracks[2].property.vector4Keys.size(), 1u);
    EXPECT_FLOAT_EQ(restored.tracks[2].property.vector4Keys[0].value.w, 0.125f);
    EXPECT_EQ(restored.tracks[2].property.intKeys[0].value, 7);
    EXPECT_TRUE(restored.tracks[2].property.boolKeys[0].value);
    ASSERT_EQ(restored.tracks[3].ranges.size(), 2u);
    EXPECT_DOUBLE_EQ(restored.tracks[3].ranges[1].end, 4.5);
    ASSERT_EQ(restored.tracks[4].audioClips.size(), 2u);
    EXPECT_EQ(restored.tracks[4].audioClips[0].bus, "BGM");
    EXPECT_DOUBLE_EQ(restored.tracks[4].audioClips[0].end, 9.0);
    EXPECT_FALSE(restored.tracks[5].vfxClips[0].restart);
    ASSERT_EQ(restored.tracks[6].eventKeys.size(), 2u);
    EXPECT_EQ(restored.tracks[6].eventKeys[0].intParam, 3);
}

/// @brief ファイル上のキー名・入れ子・型が従来のまま、既定値の任意キーは省かれる。
TEST_F(SequenceAssetRoundTripTest, FileKeepsLegacyKeysAndOmitsDefaults)
{
    std::string text;
    ASSERT_TRUE(asset::SerializeSequenceAsset(MakeDistinctSequence(), text));
    const auto parsed = toml::parse(text);
    ASSERT_TRUE(parsed);
    const toml::table& root = parsed.table();
    EXPECT_EQ(root["version"].value<int64_t>(), 1);
    EXPECT_EQ(root["sequence"]["wrapMode"].value<std::string>(), std::string("HoldEnd"));
    EXPECT_DOUBLE_EQ(root["sequence"]["duration"].value_or(0.0), 12.5);
    const toml::array* tracks = root["tracks"].as_array();
    ASSERT_NE(tracks, nullptr);
    ASSERT_EQ(tracks->size(), 7u);

    const toml::table* animation = (*tracks)[0].as_table();
    EXPECT_EQ((*animation)["type"].value<std::string>(), std::string("Animation"));
    EXPECT_EQ((*animation)["muted"].value<bool>(), true);
    EXPECT_FALSE(animation->contains("restoreOnStop"));
    const toml::table* clip = (*(*animation)["clips"].as_array())[0].as_table();
    EXPECT_DOUBLE_EQ((*clip)["speed"].value_or(0.0), 1.5);
    EXPECT_TRUE(clip->contains("source"));

    const toml::table* transform = (*tracks)[1].as_table();
    EXPECT_FALSE(transform->contains("muted"));
    EXPECT_EQ((*transform)["restoreOnStop"].value<bool>(), false);
    EXPECT_FALSE(transform->contains("clips"));
    EXPECT_TRUE(transform->contains("positions"));

    const toml::table* property = (*tracks)[2].as_table();
    EXPECT_FALSE(property->contains("vector2Keys"));
    EXPECT_TRUE(property->contains("floatKeys"));
    const toml::table* secondKey = (*(*property)["floatKeys"].as_array())[1].as_table();
    EXPECT_FALSE(secondKey->contains("inTangent"));
    EXPECT_FALSE(secondKey->contains("outTangent"));

    const toml::table* audio = (*tracks)[4].as_table();
    const toml::table* once = (*(*audio)["clips"].as_array())[1].as_table();
    EXPECT_FALSE(once->contains("loop"));
    EXPECT_FALSE(once->contains("end"));
    const toml::table* events = (*tracks)[6].as_table();
    const toml::table* plain = (*(*events)["keys"].as_array())[1].as_table();
    EXPECT_FALSE(plain->contains("int"));
    EXPECT_FALSE(plain->contains("float"));
}

/// @brief 読み込み後の整理 (時刻順・非有限の除外・未知の種別の既定) が従来どおり。
TEST_F(SequenceAssetRoundTripTest, LoadSortsKeysAndDropsNonFiniteOnes)
{
    const std::string text =
        "version = 1\n"
        "[sequence]\nname = 'Legacy'\n"
        "[[tracks]]\ntype = 'Transform'\n"
        "[[tracks.positions]]\ntime = 2.0\nvalue = [2.0, 0.0, 0.0]\n"
        "[[tracks.positions]]\ntime = nan\nvalue = [9.0, 9.0, 9.0]\n"
        "[[tracks.positions]]\ntime = 1\nvalue = [1.0, 0.0, 0.0]\n"
        "[[tracks]]\ntype = 'Unknown'\n"
        "[[tracks.keys]]\ntime = 3.0\nname = 'b'\n"
        "[[tracks.keys]]\ntime = 1.0\nname = 'a'\n";
    asset::SequenceAsset loaded;
    ASSERT_TRUE(asset::LoadSequenceAssetFromToml(text, loaded));
    EXPECT_EQ(loaded.wrapMode, asset::SequenceWrapMode::Once);
    ASSERT_EQ(loaded.tracks.size(), 2u);
    ASSERT_EQ(loaded.tracks[0].positions.size(), 2u);
    EXPECT_DOUBLE_EQ(loaded.tracks[0].positions[0].time, 1.0);
    EXPECT_FLOAT_EQ(loaded.tracks[0].positions[0].value.x, 1.0f);
    EXPECT_DOUBLE_EQ(loaded.tracks[0].positions[1].time, 2.0);
    EXPECT_EQ(loaded.tracks[1].type, asset::SequenceTrackType::Event);
    ASSERT_EQ(loaded.tracks[1].eventKeys.size(), 2u);
    EXPECT_EQ(loaded.tracks[1].eventKeys[0].name, "a");
}

/// @brief 非有限の尺は読み込みも書き出しも拒否する。
TEST_F(SequenceAssetRoundTripTest, NonFiniteDurationIsRejected)
{
    asset::SequenceAsset sequence;
    sequence.duration = std::numeric_limits<double>::infinity();
    std::string text;
    EXPECT_FALSE(asset::SerializeSequenceAsset(sequence, text));
    asset::SequenceAsset loaded;
    EXPECT_FALSE(asset::LoadSequenceAssetFromToml("[sequence]\nduration = inf\n", loaded));
}

} // namespace fbzz::tests
