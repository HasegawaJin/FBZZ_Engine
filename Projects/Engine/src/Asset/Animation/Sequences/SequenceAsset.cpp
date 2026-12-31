/// @file    SequenceAsset.cpp
/// @brief   .sequence (TOML) の読み書きと尺の導出
/// @author  Hasegawa Jin
/// @date    2026-08-26
#include <Engine/Asset/Animation/Sequences/SequenceAsset.hpp>

#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/References/GuidRefCodec.hpp>
#include <Core/Util/FileIO.hpp>
#include <Engine/Serialization/ReflectorFields.hpp>
#include <Engine/Serialization/TomlReflector.hpp>

#include <toml++/toml.hpp>

#include <algorithm>
#include <cmath>
#include <span>
#include <sstream>
#include <type_traits>
#include <utility>

namespace fbzz::asset {
namespace {

constexpr int64_t kSequenceFormatVersion = 1;

/// @name 列挙 ⇄ 文字列
/// @note .sequence は人が読んで尺を追う対象で diff にも出るため、数値ではなく名前で書く。
/// @note       type = 3 では何のトラックか分からず、列挙へ値を挿し込んだ瞬間に全ファイルがずれる。

struct EnumName {
    const char* name; ///< 保存名。
    int         value; ///< 列挙値。
};

int NameToEnum(std::string_view name, std::span<const EnumName> table, int fallback)
{
    for (const auto& entry : table)
        if (name == entry.name) {
            return entry.value;
        }
    return fallback;
}

const char* EnumToName(int value, std::span<const EnumName> table, const char* fallback)
{
    for (const auto& entry : table)
        if (entry.value == value) {
            return entry.name;
        }
    return fallback;
}

constexpr EnumName kTrackTypes[] = {
    { "Animation",  static_cast<int>(SequenceTrackType::Animation)  },
    { "Transform",  static_cast<int>(SequenceTrackType::Transform)  },
    { "Property",   static_cast<int>(SequenceTrackType::Property)   },
    { "Activation", static_cast<int>(SequenceTrackType::Activation) },
    { "Audio",      static_cast<int>(SequenceTrackType::Audio)      },
    { "VFX",        static_cast<int>(SequenceTrackType::VFX)        },
    { "Event",      static_cast<int>(SequenceTrackType::Event)      },
};

constexpr EnumName kWrapModes[] = {
    { "Once",    static_cast<int>(SequenceWrapMode::Once)    },
    { "Loop",    static_cast<int>(SequenceWrapMode::Loop)    },
    { "HoldEnd", static_cast<int>(SequenceWrapMode::HoldEnd) },
};

constexpr EnumName kTimeModes[] = {
    { "Scaled",   static_cast<int>(SequenceTimeMode::Scaled)   },
    { "Unscaled", static_cast<int>(SequenceTimeMode::Unscaled) },
};

constexpr EnumName kSpaces[] = {
    { "Local",           static_cast<int>(SequenceTransformSpace::Local)           },
    { "World",           static_cast<int>(SequenceTransformSpace::World)           },
    { "RelativeToStart", static_cast<int>(SequenceTransformSpace::RelativeToStart) },
};

constexpr EnumName kInterps[] = {
    { "Step",   static_cast<int>(AnimInterp::Step)   },
    { "Linear", static_cast<int>(AnimInterp::Linear) },
    { "Cubic",  static_cast<int>(AnimInterp::Cubic)  },
};

constexpr EnumName kTargetTypes[] = {
    { "Component", static_cast<int>(AnimTargetType::ComponentProperty) },
    { "Material",  static_cast<int>(AnimTargetType::MaterialProperty)  },
    { "Morph",     static_cast<int>(AnimTargetType::MorphWeight)       },
};

constexpr EnumName kValueTypes[] = {
    { "Float",   static_cast<int>(AnimValueType::Float)   },
    { "Vector2", static_cast<int>(AnimValueType::Vector2) },
    { "Vector3", static_cast<int>(AnimValueType::Vector3) },
    { "Vector4", static_cast<int>(AnimValueType::Vector4) },
    { "Color",   static_cast<int>(AnimValueType::Color)   },
    { "Int",     static_cast<int>(AnimValueType::Int)     },
    { "Bool",    static_cast<int>(AnimValueType::Bool)    },
};

/// @name Reflect による読み書き
/// @note キー名の定義は Reflect* だけが持つ。読み込みと書き出しは同じ関数を通る。
/// @note 値の整理 (時刻順・非有限値の除外) は FinishLoadedTrack、既定値の省略は PruneDefaults が受け持つ。

template<typename Enum>
void NamedEnum(scene::IReflector& reflector, const char* key, Enum& value,
               std::span<const EnumName> table, const char* fallbackName)
{
    util::NamedEnumField(reflector, key, value,
        [&](Enum v) { return EnumToName(static_cast<int>(v), table, fallbackName); },
        [&](std::string_view name) {
            return static_cast<Enum>(NameToEnum(name, table,
                NameToEnum(fallbackName, table, 0)));
        });
}

/// @brief キー配列を { time, value... } の要素の配列として宣言する。
template<typename Key, typename ReflectValue>
void ReflectKeyList(scene::IReflector& reflector, const char* name, std::vector<Key>& keys,
                    ReflectValue reflectValue)
{
    util::ObjectListField(reflector, name, keys,
        [&](scene::IReflector& element, Key& key) {
            element.DoubleField("time", key.time);
            reflectValue(element, key);
        });
}

void ReflectFloatKey(scene::IReflector& element, FloatKey& key)
{
    element.Field("value", key.value);
    element.Field("inTangent", key.inTangent);
    element.Field("outTangent", key.outTangent);
}

template<typename Key>
void ReflectKeyValue(scene::IReflector& element, Key& key)
{
    element.Field("value", key.value);
}

void ReflectPropertyTrack(scene::IReflector& reflector, PropertyAnimationTrack& property)
{
    NamedEnum(reflector, "targetType", property.targetType, kTargetTypes, "Component");
    NamedEnum(reflector, "valueType", property.valueType, kValueTypes, "Float");
    NamedEnum(reflector, "interp", property.interp, kInterps, "Linear");
    reflector.Field("componentType", property.componentType);
    reflector.Field("property", property.propertyName);
    reflector.Field("materialSlot", property.materialSlot);
    reflector.Field("meshIndex", property.meshIndex);
    ReflectKeyList(reflector, "floatKeys", property.floatKeys, ReflectFloatKey);
    ReflectKeyList(reflector, "vector2Keys", property.vector2Keys, ReflectKeyValue<Vector2Key>);
    ReflectKeyList(reflector, "vector3Keys", property.vector3Keys, ReflectKeyValue<VectorKey>);
    ReflectKeyList(reflector, "vector4Keys", property.vector4Keys, ReflectKeyValue<Vector4Key>);
    ReflectKeyList(reflector, "intKeys", property.intKeys, ReflectKeyValue<IntKey>);
    ReflectKeyList(reflector, "boolKeys", property.boolKeys, ReflectKeyValue<BoolKey>);
}

void ReflectAnimationClip(scene::IReflector& element, SequenceAnimationClip& clip)
{
    element.DoubleField("start", clip.start);
    element.DoubleField("duration", clip.duration);
    element.Field("source", clip.sourcePath);
    element.Field("clip", clip.clipName);
    element.Field("speed", clip.speed);
    element.Field("loop", clip.loop);
    element.DoubleField("clipIn", clip.clipIn);
    element.Field("blendIn", clip.blendIn);
    element.Field("blendOut", clip.blendOut);
}

void ReflectRange(scene::IReflector& element, SequenceRange& range)
{
    element.DoubleField("start", range.start);
    element.DoubleField("end", range.end);
}

void ReflectAudioClip(scene::IReflector& element, SequenceAudioClip& clip)
{
    element.DoubleField("start", clip.start);
    element.Field("clip", clip.clipPath);
    element.Field("bus", clip.bus);
    element.Field("volume", clip.volume);
    element.Field("loop", clip.loop);
    element.DoubleField("end", clip.end);
}

void ReflectVfxClip(scene::IReflector& element, SequenceVfxClip& clip)
{
    element.DoubleField("start", clip.start);
    element.DoubleField("end", clip.end);
    element.Field("restart", clip.restart);
}

void ReflectEventKey(scene::IReflector& element, SequenceEventKey& key)
{
    element.DoubleField("time", key.time);
    element.Field("name", key.name);
    element.Field("int", key.intParam);
    element.Field("float", key.floatParam);
}

/// @brief トラック 1 本のキーを宣言する。type を最初に読み、その種別のキーだけを扱う。
void ReflectTrack(scene::IReflector& reflector, SequenceTrack& track)
{
    NamedEnum(reflector, "type", track.type, kTrackTypes, "Event");
    reflector.Field("name", track.name);
    reflector.Field("binding", track.binding);
    reflector.Field("muted", track.muted);
    reflector.Field("restoreOnStop", track.restoreOnStop);

    switch (track.type) {
    case SequenceTrackType::Animation:
        reflector.Field("layer", track.layerName);
        util::ObjectListField(reflector, "clips", track.animationClips, ReflectAnimationClip);
        break;
    case SequenceTrackType::Transform:
        NamedEnum(reflector, "space", track.space, kSpaces, "Local");
        NamedEnum(reflector, "interp", track.interp, kInterps, "Cubic");
        ReflectKeyList(reflector, "positions", track.positions, ReflectKeyValue<VectorKey>);
        ReflectKeyList(reflector, "rotations", track.rotations, ReflectKeyValue<QuaternionKey>);
        ReflectKeyList(reflector, "scales", track.scales, ReflectKeyValue<VectorKey>);
        break;
    case SequenceTrackType::Property:
        ReflectPropertyTrack(reflector, track.property);
        break;
    case SequenceTrackType::Activation:
        util::ObjectListField(reflector, "ranges", track.ranges, ReflectRange);
        break;
    case SequenceTrackType::Audio:
        util::ObjectListField(reflector, "clips", track.audioClips, ReflectAudioClip);
        break;
    case SequenceTrackType::VFX:
        util::ObjectListField(reflector, "clips", track.vfxClips, ReflectVfxClip);
        break;
    case SequenceTrackType::Event:
        util::ObjectListField(reflector, "keys", track.eventKeys, ReflectEventKey);
        break;
    }
}

/// @brief .sequence 全体のキーを宣言する。
/// @param[in,out] version 書き出す形式版。読み込みでは読むだけで使わない。
void ReflectSequenceAsset(scene::IReflector& reflector, SequenceAsset& asset, int& version)
{
    reflector.Field("version", version);
    {
        util::ObjectScope header(reflector, "sequence");
        reflector.Field("name", asset.name);
        reflector.DoubleField("duration", asset.duration);
        NamedEnum(reflector, "wrapMode", asset.wrapMode, kWrapModes, "Once");
        NamedEnum(reflector, "timeMode", asset.timeMode, kTimeModes, "Scaled");
    }
    util::ObjectListField(reflector, "tracks", asset.tracks, ReflectTrack);
}

/// @brief 読み込み後の段階。比較で順序を定められない時刻のキーを捨て、時刻順に並べる。
/// @note 非有限の時刻は stable_sort の前提を破るため、サンプリングへ渡さない。
template<typename Key>
void FinishKeys(std::vector<Key>& keys)
{
    std::erase_if(keys, [](const Key& key) {
        if (!std::isfinite(key.time)) {
            return true;
        }
        if constexpr (std::is_same_v<Key, FloatKey>) {
            return !std::isfinite(key.value) || !std::isfinite(key.inTangent)
                || !std::isfinite(key.outTangent);
        } else {
            return false;
        }
    });
    std::stable_sort(keys.begin(), keys.end(),
                     [](const Key& a, const Key& b) { return a.time < b.time; });
}

/// @brief 読み込み後の段階。種別ごとのキー列を整え、アニメーションクリップとイベントを時刻順に並べる。
void FinishLoadedTrack(SequenceTrack& track)
{
    FinishKeys(track.positions);
    FinishKeys(track.rotations);
    FinishKeys(track.scales);
    FinishKeys(track.property.floatKeys);
    FinishKeys(track.property.vector2Keys);
    FinishKeys(track.property.vector3Keys);
    FinishKeys(track.property.vector4Keys);
    FinishKeys(track.property.intKeys);
    FinishKeys(track.property.boolKeys);
    std::stable_sort(track.animationClips.begin(), track.animationClips.end(),
                     [](const SequenceAnimationClip& a, const SequenceAnimationClip& b) {
                         return a.start < b.start;
                     });
    std::stable_sort(track.eventKeys.begin(), track.eventKeys.end(),
                     [](const SequenceEventKey& a, const SequenceEventKey& b) {
                         return a.time < b.time;
                     });
}

/// @brief 配列 key の各要素テーブルへ fn を適用する。
template<typename Fn>
void ForEachElement(toml::table& table, const char* key, Fn fn)
{
    toml::array* array = table[key].as_array();
    if (array == nullptr) {
        return;
    }
    for (auto& element : *array) {
        if (toml::table* elementTable = element.as_table()) {
            fn(*elementTable);
        }
    }
}

/// @brief 数値のキーが value と等しければ消す。
void EraseIfNumber(toml::table& table, const char* key, double value)
{
    if (const auto number = table[key].value<double>(); number && *number == value) {
        table.erase(key);
    }
}

/// @brief 書き出し後の段階。既定値のままの任意キーと空のキー配列を省き、従来のファイル形式に揃える。
void PruneDefaults(toml::table& track)
{
    if (track["muted"].value<bool>() == false) {
        track.erase("muted");
    }
    if (track["restoreOnStop"].value<bool>() == true) {
        track.erase("restoreOnStop");
    }
    for (const char* key : { "floatKeys", "vector2Keys", "vector3Keys", "vector4Keys", "intKeys",
                             "boolKeys", "positions", "rotations", "scales" }) {
        if (const toml::array* array = track[key].as_array(); array != nullptr && array->empty()) {
            track.erase(key);
        }
    }

    const std::string type = track["type"].value_or(std::string{});
    if (type == "Animation") {
        ForEachElement(track, "clips", [](toml::table& clip) {
            if (const auto duration = clip["duration"].value<double>(); duration && *duration <= 0.0) {
                clip.erase("duration");
            }
            EraseIfNumber(clip, "speed", 1.0);
            if (clip["loop"].value<bool>() == false) {
                clip.erase("loop");
            }
            EraseIfNumber(clip, "clipIn", 0.0);
            EraseIfNumber(clip, "blendIn", 0.0);
            EraseIfNumber(clip, "blendOut", 0.0);
        });
    }
    else if (type == "Audio") {
        ForEachElement(track, "clips", [](toml::table& clip) {
            if (clip["loop"].value<bool>() == false) {
                clip.erase("loop");
                clip.erase("end");
            }
        });
    }
    else if (type == "Event") {
        ForEachElement(track, "keys", [](toml::table& key) {
            EraseIfNumber(key, "int", 0.0);
            EraseIfNumber(key, "float", 0.0);
        });
    }
    else if (type == "Property") {
        ForEachElement(track, "floatKeys", [](toml::table& key) {
            EraseIfNumber(key, "inTangent", 0.0);
            EraseIfNumber(key, "outTangent", 0.0);
        });
    }
}

template<typename Container, typename TimeOf>
double MaxTime(const Container& items, TimeOf timeOf, double current)
{
    for (const auto& item : items) {
        current = (std::max)(current, timeOf(item));
    }
    return current;
}

} // namespace

double SequenceAsset::GetDurationSeconds() const
{
    if (duration > 0.0) {
        return duration;
    }

    // 尺を書き忘れた .sequence が「再生した瞬間に終わる」形で壊れると、原因が
    // トラック側に見えて追いにくいため、最も遅いキーまでは必ず回して導出する。
    double derived = 0.0;
    for (const auto& track : tracks) {
        derived = MaxTime(track.animationClips,
                          [](const SequenceAnimationClip& c) { return c.start + c.duration; },
                          derived);
        derived = MaxTime(track.positions, [](const VectorKey& k) { return k.time; }, derived);
        derived = MaxTime(track.rotations, [](const QuaternionKey& k) { return k.time; }, derived);
        derived = MaxTime(track.scales, [](const VectorKey& k) { return k.time; }, derived);
        derived = MaxTime(track.ranges, [](const SequenceRange& r) { return r.end; }, derived);
        derived = MaxTime(track.audioClips,
                          [](const SequenceAudioClip& c) { return (std::max)(c.start, c.end); },
                          derived);
        derived = MaxTime(track.vfxClips,
                          [](const SequenceVfxClip& c) { return (std::max)(c.start, c.end); },
                          derived);
        derived = MaxTime(track.eventKeys, [](const SequenceEventKey& k) { return k.time; }, derived);
        derived = MaxTime(track.property.floatKeys, [](const FloatKey& k) { return k.time; }, derived);
        derived = MaxTime(track.property.vector2Keys, [](const Vector2Key& k) { return k.time; }, derived);
        derived = MaxTime(track.property.vector3Keys, [](const VectorKey& k) { return k.time; }, derived);
        derived = MaxTime(track.property.vector4Keys, [](const Vector4Key& k) { return k.time; }, derived);
        derived = MaxTime(track.property.intKeys, [](const IntKey& k) { return k.time; }, derived);
        derived = MaxTime(track.property.boolKeys, [](const BoolKey& k) { return k.time; }, derived);
    }
    return derived;
}

const char* SequenceTrackTypeName(SequenceTrackType type)
{
    return EnumToName(static_cast<int>(type), kTrackTypes, "Event");
}

bool LoadSequenceAsset(const std::string& path, SequenceAsset& outAsset)
{
    std::string text;
    if (!util::file_io::ReadText(AssetManager::ResolveAssetPath(path), text)) {
        return false;
    }
    return LoadSequenceAssetFromToml(text, outAsset);
}

bool LoadSequenceAssetFromToml(std::string_view text, SequenceAsset& outAsset)
{
    toml::parse_result result = toml::parse(text);
    if (!result) {
        return false;
    }

    DecodeGuidRefs(result.table());

    SequenceAsset loaded;
    int version = static_cast<int>(kSequenceFormatVersion);
    util::TomlReadReflector reader(result.table());
    ReflectSequenceAsset(reader, loaded, version);
    for (SequenceTrack& track : loaded.tracks) {
        FinishLoadedTrack(track);
    }

    if (!std::isfinite(loaded.duration)) {
        return false;
    }
    outAsset = std::move(loaded);
    return true;
}

bool SaveSequenceAsset(const std::string& path, const SequenceAsset& asset)
{
    std::string text;
    return SerializeSequenceAsset(asset, text)
        && util::file_io::WriteTextAtomic(AssetManager::ResolveAssetPath(path), text);
}

bool SerializeSequenceAsset(const SequenceAsset& asset, std::string& text)
{
    // 不正な浮動小数点の編集値は出力先を開く前に拒否し、最後に正常だった内容を保持する。
    if (!std::isfinite(asset.duration)) {
        return false;
    }
    for (const auto& track : asset.tracks)
        for (const auto& key : track.property.floatKeys)
            if (!std::isfinite(key.time) || !std::isfinite(key.value)
                || !std::isfinite(key.inTangent) || !std::isfinite(key.outTangent)) {
                return false;
            }
    // Reflect は読み込みと共用で非 const のため、複製を渡す。
    SequenceAsset copy = asset;
    int version = static_cast<int>(kSequenceFormatVersion);
    toml::table root;
    util::TomlWriteReflector writer(root);
    ReflectSequenceAsset(writer, copy, version);
    ForEachElement(root, "tracks", PruneDefaults);

    // クリップ・音源の参照を guid: へ寄せる (リネーム・移動耐性)。
    EncodeGuidRefs(root);

    std::ostringstream stream;
    stream << root;
    text = stream.str();
    return true;
}

} // namespace fbzz::asset
