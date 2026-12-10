/// @file    AnimationImporter.cpp
/// @brief   .anim バイナリ v3 → AnimationClip デシリアライザ。
/// @author  Hasegawa Jin
/// @date    2026-06-18
///
/// v3 の型付き Property / Material / Morph Track を復元する。
#include <Engine/Asset/Animation/Clips/AnimationImporter.hpp>
#include <Engine/Asset/Storage/BinaryReader.hpp>
#include <Engine/Format/FzAssetFormat.hpp>
#include <Core/Logger/Logger.hpp>

namespace fbzz::asset {

namespace {

struct FzAnimV3Extension {
    double   durationSeconds; ///< クリップの長さ [s]。
    float    frameRate; ///< サンプリングのフレームレート [fps]。
    uint8_t  loop; ///< 0 以外ならループ再生。
    uint8_t  hasRootMotion; ///< 0 以外ならルートモーションを持つ。
    uint8_t  rootMotionApplyXZ; ///< 0 以外なら XZ 平面の移動をルートモーションとして適用する。
    uint8_t  rootMotionApplyY; ///< 0 以外なら Y 方向の移動をルートモーションとして適用する。
    uint8_t  rootMotionApplyRotation; ///< 0 以外なら回転をルートモーションとして適用する。
    uint8_t  optimized; ///< 0 以外ならキーの間引きを適用済み。
    uint8_t  _pad[2]; ///< 8 バイト境界へ揃える予約。
    uint32_t rootMotionTrackIndex; ///< ルートモーションに使うトラックの添字。
    uint32_t eventCount; ///< イベントの数。
    uint32_t propertyTrackCount; ///< プロパティトラックの数。
    float    positionError; ///< 間引きで許した位置の誤差。
    float    rotationErrorDegrees; ///< 間引きで許した回転の誤差 [度]。
    float    scaleError; ///< 間引きで許したスケールの誤差。
};
static_assert(sizeof(FzAnimV3Extension) == 48, "FzAnimV3Extension size mismatch");

struct FzAnimEventV3 {
    double  time; ///< イベントの時刻。
    char    name[64]; ///< イベント名 (終端 NUL を含む)。
    int32_t intParam; ///< イベントの整数引数。
    float   floatParam; ///< イベントの小数引数。
};
static_assert(sizeof(FzAnimEventV3) == 80, "FzAnimEventV3 size mismatch");

struct FzAnimTrackHeaderV3 {
    char     targetPath[256]; ///< 対象の階層パス。
    char     nodeName[128]; ///< 対象のノード名。
    uint8_t  interp; ///< 補間方法 (AnimInterp の値)。
    uint8_t  _pad[3]; ///< 4 バイト境界へ揃える予約。
    uint32_t positionCount; ///< 位置キーの数。
    uint32_t rotationCount; ///< 回転キーの数。
    uint32_t scaleCount; ///< スケールキーの数。
};
static_assert(sizeof(FzAnimTrackHeaderV3) == 400, "FzAnimTrackHeaderV3 size mismatch");

struct FzPropertyTrackHeaderV3 {
    char     targetPath[256]; ///< 対象の階層パス。
    char     componentType[64]; ///< 対象のコンポーネント型名。
    char     propertyName[128]; ///< 対象のプロパティ名。
    uint8_t  targetType; ///< 対象の種類 (AnimTargetType の値)。
    uint8_t  valueType; ///< 値の型 (AnimValueType の値)。
    uint8_t  interp; ///< 補間方法 (AnimInterp の値)。
    uint8_t  _pad; ///< 予約。
    int32_t  materialSlot; ///< 対象のマテリアルスロット。対象がマテリアルでなければ未使用。
    int32_t  meshIndex; ///< 対象のメッシュの添字。
    uint32_t floatCount; ///< float キーの数。
    uint32_t vector2Count; ///< Vector2 キーの数。
    uint32_t vector3Count; ///< Vector3 キーの数。
    uint32_t vector4Count; ///< Vector4 キーの数。
    uint32_t intCount; ///< int キーの数。
    uint32_t boolCount; ///< bool キーの数。
};
static_assert(sizeof(FzPropertyTrackHeaderV3) == 484, "FzPropertyTrackHeaderV3 size mismatch");

struct FzFloatKeyV3 {
    double time; ///< キーの時刻 [tick]。
    float value; ///< キーの値。
    float inTangent; ///< 入る側の接線。
    float outTangent; ///< 出る側の接線。
    float _pad; ///< 24 バイトへ揃える予約。
};
static_assert(sizeof(FzFloatKeyV3) == 24, "FzFloatKeyV3 size mismatch");

struct FzVector2KeyV3 {
    double time; ///< キーの時刻 [tick]。
    float x, y;
};
struct FzVector4KeyV3 {
    double time; ///< キーの時刻 [tick]。
    float x, y, z, w;
};
struct FzIntKeyV3 {
    double time; ///< キーの時刻 [tick]。
    int32_t value; ///< キーの値。
    int32_t _pad; ///< 16 バイトへ揃える予約。
};
struct FzBoolKeyV3 {
    double time; ///< キーの時刻 [tick]。
    uint8_t value; ///< キーの値 (0 か 1)。
    uint8_t _pad[7]; ///< 16 バイトへ揃える予約。
};

/// @brief rootMotionTrackIndex から人が読めるノード名を復元する。
/// @note .anim v3 のヘッダーにはノード名を入れる余地が無いため、トラック配列から引いて
///       Inspector や RootMotionSource::NodeName の突き合わせへ提示する。
void ResolveRootMotionNodeName(AnimationClip& clip)
{
    clip.rootMotionNodeName.clear();
    if (clip.rootMotionTrackIndex < clip.tracks.size()) {
        clip.rootMotionNodeName = clip.tracks[clip.rootMotionTrackIndex].nodeName;
    }
}

/// @brief 固定長のキーを 1 つずつ読み、変換して配列へ書く。
/// @tparam Raw ファイル上のキーの型。
/// @param[in,out] r 読み取り元。
/// @param[in,out] keys 長さを決めた書き込み先。
/// @param[in] convert Raw とキーの参照を受け取り、キーへ書く関数。
/// @return すべて読めたら true。
template <typename Raw, typename Key, typename Convert>
bool ReadKeyArray(BinaryReader& r, std::vector<Key>& keys, Convert convert)
{
    for (auto& key : keys) {
        Raw value{};
        if (!r.Read(value)) {
            return false;
        }
        convert(value, key);
    }
    return true;
}

/// @brief v3 拡張ヘッダーのクリップ全体の設定をクリップへ写す。
/// @param[in,out] clip 書き込み先。
/// @param[in] hdr 共通ヘッダー。
/// @param[in] ext v3 拡張ヘッダー。
void ApplyV3ClipSettings(AnimationClip& clip, const FzAnimHeader& hdr, const FzAnimV3Extension& ext)
{
    clip.name = hdr.name;
    clip.durationTicks = hdr.durationTicks;
    clip.ticksPerSecond = hdr.ticksPerSecond > 0.0 ? hdr.ticksPerSecond : 30.0;
    clip.durationSeconds = ext.durationSeconds;
    clip.frameRate = ext.frameRate;
    clip.loop = ext.loop != 0;
    clip.hasRootMotion = ext.hasRootMotion != 0;
    clip.rootMotionApplyXZ = ext.rootMotionApplyXZ != 0;
    clip.rootMotionApplyY = ext.rootMotionApplyY != 0;
    clip.rootMotionApplyRotation = ext.rootMotionApplyRotation != 0;
    clip.rootMotionTrackIndex = ext.rootMotionTrackIndex;
    clip.optimized = ext.optimized != 0;
    clip.positionError = ext.positionError;
    clip.rotationErrorDegrees = ext.rotationErrorDegrees;
    clip.scaleError = ext.scaleError;
}

/// @brief アニメーションイベントを eventCount 個読む。
/// @param[in,out] r 読み取り元。
/// @param[in,out] clip イベントの書き込み先。
/// @param[in] eventCount イベントの数。
/// @return すべて読めたら true。
bool ReadV3Events(BinaryReader& r, AnimationClip& clip, uint32_t eventCount)
{
    clip.events.resize(eventCount);
    for (uint32_t i = 0; i < eventCount; ++i) {
        FzAnimEventV3 ev{};
        if (!r.Read(ev)) {
            return false;
        }
        clip.events[i] = { ev.time, ev.name, ev.intParam, ev.floatParam };
    }
    return true;
}

/// @brief ボーンのトランスフォームトラック 1 本 (位置・回転・スケール) を読む。
/// @param[in,out] r 読み取り元。
/// @param[in,out] track 書き込み先。
/// @return すべて読めたら true。
bool ReadV3TransformTrack(BinaryReader& r, NodeAnimationTrack& track)
{
    FzAnimTrackHeaderV3 th{};
    if (!r.Read(th)) {
        return false;
    }
    track.targetPath = th.targetPath;
    track.nodeName = th.nodeName;
    track.interp = static_cast<AnimInterp>(th.interp);
    track.positions.resize(th.positionCount);
    track.rotations.resize(th.rotationCount);
    track.scales.resize(th.scaleCount);
    const auto toVector = [](const FzVectorKey& value, auto& key) {
        key = { value.time, { value.x, value.y, value.z } };
    };
    if (!ReadKeyArray<FzVectorKey>(r, track.positions, toVector)) {
        return false;
    }
    const auto toRotation = [](const FzQuaternionKey& value, auto& key) {
        key = {
            value.time,
            math::Quaternion{ value.x, value.y, value.z, value.w }.Normalized()
        };
    };
    if (!ReadKeyArray<FzQuaternionKey>(r, track.rotations, toRotation)) {
        return false;
    }
    const auto toScale = [](const FzVectorKey& value, auto& key) {
        key = { value.time, { value.x, value.y, value.z } };
    };
    return ReadKeyArray<FzVectorKey>(r, track.scales, toScale);
}

/// @brief プロパティトラック 1 本 (float から bool までのキー列) を読む。
/// @param[in,out] r 読み取り元。
/// @param[in,out] track 書き込み先。
/// @return すべて読めたら true。
bool ReadV3PropertyTrack(BinaryReader& r, PropertyAnimationTrack& track)
{
    FzPropertyTrackHeaderV3 th{};
    if (!r.Read(th)) {
        return false;
    }
    track.targetPath = th.targetPath;
    track.componentType = th.componentType;
    track.propertyName = th.propertyName;
    track.targetType = static_cast<AnimTargetType>(th.targetType);
    track.valueType = static_cast<AnimValueType>(th.valueType);
    track.interp = static_cast<AnimInterp>(th.interp);
    track.materialSlot = th.materialSlot;
    track.meshIndex = th.meshIndex;

    track.floatKeys.resize(th.floatCount);
    if (!ReadKeyArray<FzFloatKeyV3>(r, track.floatKeys, [](const FzFloatKeyV3& value, auto& key) {
            key = { value.time, value.value, value.inTangent, value.outTangent };
        })) {
        return false;
    }
    track.vector2Keys.resize(th.vector2Count);
    if (!ReadKeyArray<FzVector2KeyV3>(r, track.vector2Keys, [](const FzVector2KeyV3& value, auto& key) {
            key = { value.time, { value.x, value.y } };
        })) {
        return false;
    }
    track.vector3Keys.resize(th.vector3Count);
    if (!ReadKeyArray<FzVectorKey>(r, track.vector3Keys, [](const FzVectorKey& value, auto& key) {
            key = { value.time, { value.x, value.y, value.z } };
        })) {
        return false;
    }
    track.vector4Keys.resize(th.vector4Count);
    if (!ReadKeyArray<FzVector4KeyV3>(r, track.vector4Keys, [](const FzVector4KeyV3& value, auto& key) {
            key = { value.time, { value.x, value.y, value.z, value.w } };
        })) {
        return false;
    }
    track.intKeys.resize(th.intCount);
    if (!ReadKeyArray<FzIntKeyV3>(r, track.intKeys, [](const FzIntKeyV3& value, auto& key) {
            key = { value.time, value.value };
        })) {
        return false;
    }
    track.boolKeys.resize(th.boolCount);
    return ReadKeyArray<FzBoolKeyV3>(r, track.boolKeys, [](const FzBoolKeyV3& value, auto& key) {
        key = { value.time, value.value != 0 };
    });
}

std::unique_ptr<AnimationClip> LoadV3(BinaryReader& r, const FzAnimHeader& hdr)
{
    FzAnimV3Extension ext{};
    if (!r.Read(ext)) {
        return nullptr;
    }

    auto clip = std::make_unique<AnimationClip>();
    ApplyV3ClipSettings(*clip, hdr, ext);
    if (!ReadV3Events(r, *clip, ext.eventCount)) {
        return nullptr;
    }

    clip->tracks.resize(hdr.trackCount);
    for (auto& track : clip->tracks) {
        if (!ReadV3TransformTrack(r, track)) {
            return nullptr;
        }
    }

    clip->propertyTracks.resize(ext.propertyTrackCount);
    for (auto& track : clip->propertyTracks) {
        if (!ReadV3PropertyTrack(r, track)) {
            return nullptr;
        }
    }
    ResolveRootMotionNodeName(*clip);
    return clip;
}

} // namespace

std::unique_ptr<AnimationClip> AnimationImporter::Import(
    const std::string&         absPath,
    renderer::ResourceManager* /*resources*/)
{
    BinaryReader r;
    if (!r.Open(absPath)) {
        FBZZ_LOG_ERROR("AnimationImporter: cannot open [%s]", absPath.c_str());
        return nullptr;
    }

    FzAnimHeader hdr{};
    if (!r.Read(hdr) ||
        hdr.magic[0] != 'F' || hdr.magic[1] != 'Z' ||
        hdr.magic[2] != 'A' || hdr.magic[3] != 'N') {
        FBZZ_LOG_ERROR("AnimationImporter: bad magic [%s]", absPath.c_str());
        return nullptr;
    }

    if (hdr.version == 3) {
        return LoadV3(r, hdr);
    }

    FBZZ_LOG_ERROR("AnimationImporter: unsupported .anim version %u (expected v3) [%s]",
                   hdr.version,
                   absPath.c_str());
    return nullptr;
}

} // namespace fbzz::asset
