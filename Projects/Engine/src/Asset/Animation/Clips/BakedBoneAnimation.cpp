/// @file    BakedBoneAnimation.cpp
/// @brief   骨格のベイク生成、サンプリング、境界計算、および派生キャッシュの読み書き。
/// @author  Hasegawa Jin
/// @date    2026-10-12
#include <Engine/Asset/Animation/Clips/BakedBoneAnimation.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Engine/Asset/Animation/Clips/AnimationSampling.hpp>
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace fbzz::asset {
namespace {
constexpr uint32_t BONE_BAKE_MAX_NODES = 1024;
constexpr uint32_t BONE_BAKE_MAX_FRAMES = 65536;
constexpr uint64_t BONE_BAKE_MAX_BYTES = 256ull * 1024ull * 1024ull;
constexpr uint32_t BONE_BAKE_MAGIC = 0x31414242u;
constexpr uint64_t BONE_BAKE_FNV_OFFSET = ::fbzz::util::FNV1A_64_OFFSET_BASIS;
constexpr uint64_t BONE_BAKE_FNV_PRIME = ::fbzz::util::FNV1A_64_PRIME;

struct BoneBakeHash {
    uint64_t value = BONE_BAKE_FNV_OFFSET; ///< FNV-1a のハッシュ値。
    void Byte(uint8_t b) { value = (value ^ b) * BONE_BAKE_FNV_PRIME; }
    void Integer(uint64_t v)
    {
        for (int i = 0; i < 8; ++i) {
            Byte(static_cast<uint8_t>(v));
            v >>= 8;
        }
    }
    void Float(float v) { Integer(std::bit_cast<uint32_t>(v)); }
    void Double(double v) { Integer(std::bit_cast<uint64_t>(v)); }
    void String(std::string_view v)
    {
        Integer(v.size());
        for (unsigned char c : v) {
            Byte(c);
        }
    }
    void Vector(const math::Vector3& v)
    {
        Float(v.x);
        Float(v.y);
        Float(v.z);
    }
    void Quaternion(const math::Quaternion& v)
    {
        Float(v.x);
        Float(v.y);
        Float(v.z);
        Float(v.w);
    }
    void Matrix(const math::Matrix4& v)
    {
        for (const auto& row : v.m) {
            for (float x : row) {
                Float(x);
            }
        }
    }
};

bool BoneBakeUnit(const math::Quaternion& q)
{
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w)
        && std::abs(math::Quaternion::Dot(q, q) - 1.0f) <= 0.001f;
}
math::Vector3 BoneBakeVec(const math::Vector4& v) { return {v.x, v.y, v.z}; }
math::Quaternion BoneBakeQuat(const math::Vector4& v) { return {v.x, v.y, v.z, v.w}; }
math::Vector4 BoneBakePacked(const math::Vector3& v) { return {v.x, v.y, v.z, 0.0f}; }
math::Vector4 BoneBakePacked(const math::Quaternion& v) { return {v.x, v.y, v.z, v.w}; }
bool BoneBakeValidTransform(const BakedBoneTransform& v)
{
    return math::IsFinite(v.translation) && math::IsFinite(v.scale) && BoneBakeUnit(BoneBakeQuat(v.rotation))
        && v.translation.w == 0.0f && v.scale.w == 0.0f;
}
bool BoneBakeAffine(const math::Matrix4& m)
{
    for (const auto& row : m.m) for (float v : row) if (!std::isfinite(v)) return false;
    return m.m[3][0] == 0.0f && m.m[3][1] == 0.0f && m.m[3][2] == 0.0f && m.m[3][3] == 1.0f;
}
bool BoneBakeNearMatrix(const math::Matrix4& a, const math::Matrix4& b)
{
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c)
        if (std::abs(a.m[r][c] - b.m[r][c]) > 0.0001f * (1.0f + std::abs(b.m[r][c]))) {
            return false;
        }
    return true;
}

bool BoneBakeOrder(const BakedBoneAnimation& b, std::vector<uint32_t>& order, std::vector<uint8_t>* visited = nullptr)
{
    if (b.nodes.empty() || b.nodes.size() > BONE_BAKE_MAX_NODES || b.root >= b.nodes.size()) {
        return false;
    }
    order.clear();
    order.reserve(b.nodes.size());
    std::vector<uint8_t> temporary;
    auto& done = visited ? *visited : temporary;
    done.assign(b.nodes.size(), 0);
    for (size_t pass = 0; pass < b.nodes.size(); ++pass) {
        const size_t before = order.size();
        for (uint32_t i = 0; i < b.nodes.size(); ++i) {
            if (done[i]) {
                continue;
            }
            const int32_t parent = b.nodes[i].parent;
            if (parent < -1 || parent >= static_cast<int32_t>(b.nodes.size()) || parent == static_cast<int32_t>(i)) {
                return false;
            }
            if ((parent == -1) != (i == b.root)) {
                return false;
            }
            if (parent >= 0 && !done[static_cast<size_t>(parent)]) {
                continue;
            }
            done[i] = 1;
            order.push_back(i);
        }
        if (order.size() == b.nodes.size()) {
            return true;
        }
        if (order.size() == before) {
            return false;
        }
    }
    return false;
}

bool BoneBakeShape(const BakedBoneAnimation& b)
{
    // フレーム番号から姿勢を参照する前に、骨格とサンプル配列の寸法を照合する。
    if (b.nodes.empty() || b.nodes.size() > BONE_BAKE_MAX_NODES || b.root >= b.nodes.size()) {
        return false;
    }
    if (b.bones.empty() || b.bones.size() > static_cast<size_t>(MAX_SKINNING_BONES)) {
        return false;
    }
    if (b.frameCount < 2 || b.frameCount > BONE_BAKE_MAX_FRAMES) {
        return false;
    }
    const uint64_t expectedSampleCount = static_cast<uint64_t>(b.frameCount) * b.nodes.size();
    if (b.samples.size() != expectedSampleCount || b.samples.size() > BONE_BAKE_MAX_BYTES / sizeof(BakedBoneTransform)) {
        return false;
    }

    return std::isfinite(b.durationSeconds) && b.durationSeconds > 0.0
        && std::isfinite(b.sampleRate) && b.sampleRate >= 1.0f && b.sampleRate <= 1000.0f
        && std::isfinite(b.sourceMeshRadius) && b.sourceMeshRadius >= 0.0f
        && std::isfinite(b.conservativeRadius) && b.conservativeRadius >= 0.0f
        && BoneBakeAffine(b.rootInverse);
}

/// @note sqrt(||A||1 * ||A||inf) はせん断や非一様スケールを含む場合もスペクトルノルムの上界になる。
double BoneBakeLinearNorm(const math::Matrix4& m)
{
    double one = 0.0, infinity = 0.0;
    for (int i = 0; i < 3; ++i) {
        double row = 0.0, column = 0.0;
        for (int j = 0; j < 3; ++j) {
            row += std::abs(m.m[i][j]);
            column += std::abs(m.m[j][i]);
        }
        one = (std::max)(one, column);
        infinity = (std::max)(infinity, row);
    }
    return std::sqrt(one * infinity);
}
double BoneBakeTranslationNorm(const math::Matrix4& m)
{
    return std::hypot(static_cast<double>(m.m[0][3]), static_cast<double>(m.m[1][3]), static_cast<double>(m.m[2][3]));
}

float BoneBakeRadius(const BakedBoneAnimation& b, const std::vector<uint32_t>& order,
             const BakedBoneAnimation* target = nullptr)
{
    std::vector<double> localT(b.nodes.size()), localS(b.nodes.size()), globalT(b.nodes.size()), globalS(b.nodes.size());
    const auto add = [&](const BakedBoneAnimation& clip) {
        for (size_t k = 0; k < clip.samples.size(); ++k) {
            const auto& v = clip.samples[k];
            const size_t n = k % b.nodes.size();
            localT[n] = (std::max)(localT[n], std::hypot(static_cast<double>(v.translation.x), static_cast<double>(v.translation.y), static_cast<double>(v.translation.z)));
            localS[n] = (std::max)(localS[n], static_cast<double>((std::max)({std::abs(v.scale.x), std::abs(v.scale.y), std::abs(v.scale.z)})));
        }
    };
    add(b);
    if (target) {
        add(*target);
    }
    for (uint32_t i : order) {
        const int32_t p = b.nodes[i].parent;
        const double pt = p < 0 ? 0.0 : globalT[static_cast<size_t>(p)];
        const double ps = p < 0 ? 1.0 : globalS[static_cast<size_t>(p)];
        globalT[i] = pt + ps * localT[i];
        globalS[i] = ps * localS[i];
    }
    double radius = 0.0;
    const double meshRadius = target ? (std::max)(b.sourceMeshRadius, target->sourceMeshRadius) : b.sourceMeshRadius;
    for (const auto& bone : b.bones) {
        const double r = globalT[bone.node] + globalS[bone.node]
            * (BoneBakeTranslationNorm(bone.offset) + BoneBakeLinearNorm(bone.offset) * meshRadius);
        radius = (std::max)(radius, BoneBakeTranslationNorm(b.rootInverse) + BoneBakeLinearNorm(b.rootInverse) * r);
    }
    // 浮動小数点への変換と行列の累積で、保守的に算出した半径を下方向に丸めないようにする。
    radius = radius * 1.00001 + 0.00001;
    if (!std::isfinite(radius) || radius > (std::numeric_limits<float>::max)()) {
        return -1.0f;
    }
    return std::nextafter(static_cast<float>(radius), (std::numeric_limits<float>::infinity)());
}

template<class Key, class Valid>
bool BoneBakeKeys(const std::vector<Key>& keys, double duration, Valid valid)
{
    double previous = -(std::numeric_limits<double>::infinity)();
    for (const auto& k : keys) {
        if (!std::isfinite(k.time) || k.time < 0.0 || k.time > duration || k.time <= previous || !valid(k.value)) {
            return false;
        }
        previous = k.time;
    }
    return true;
}

BakedBoneTransform BoneBakeInterpolate(const BakedBoneTransform& a, const BakedBoneTransform& b, float t)
{
    return {BoneBakePacked(math::Vector3::Lerp(BoneBakeVec(a.translation), BoneBakeVec(b.translation), t)),
        BoneBakePacked(math::Quaternion::Slerp(BoneBakeQuat(a.rotation), BoneBakeQuat(b.rotation), t).Normalized()),
        BoneBakePacked(math::Vector3::Lerp(BoneBakeVec(a.scale), BoneBakeVec(b.scale), t))};
}
bool BoneBakeFrameValid(const BakedBoneAnimation& b, const BakedBoneFrame& f)
{
    return BoneBakeShape(b) && f.first < b.frameCount && f.second < b.frameCount
        && std::isfinite(f.alpha) && f.alpha >= 0.0f && f.alpha <= 1.0f && f.padding == 0;
}
bool BoneBakeCompatible(const BakedBoneAnimation& a, const BakedBoneAnimation& b)
{
    if (a.skeletonFingerprint != b.skeletonFingerprint || a.root != b.root
        || a.nodes.size() != b.nodes.size() || a.bones.size() != b.bones.size()) {
        return false;
    }
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c)
        if (a.rootInverse.m[r][c] != b.rootInverse.m[r][c]) {
            return false;
        }
    for (size_t i = 0; i < a.nodes.size(); ++i)
        if (a.nodes[i].parent != b.nodes[i].parent || a.nodes[i].bone != b.nodes[i].bone) {
            return false;
        }
    for (size_t i = 0; i < a.bones.size(); ++i) {
        if (a.bones[i].node != b.bones[i].node) {
            return false;
        }
        for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c)
            if (a.bones[i].offset.m[r][c] != b.bones[i].offset.m[r][c]) {
                return false;
            }
    }
    return true;
}

struct BoneBakeWriter {
    std::vector<std::byte> bytes; ///< 書き出したバイト列。
    void U32(uint32_t v)
    {
        for (int i = 0; i < 4; ++i) {
            bytes.push_back(static_cast<std::byte>(v & 255));
            v >>= 8;
        }
    }
    void U64(uint64_t v)
    {
        U32(static_cast<uint32_t>(v));
        U32(static_cast<uint32_t>(v >> 32));
    }
    void Float(float v) { U32(std::bit_cast<uint32_t>(v)); }
    void Double(double v) { U64(std::bit_cast<uint64_t>(v)); }
    void Matrix(const math::Matrix4& m)
    {
        for (const auto& row : m.m) {
            for (float v : row) {
                Float(v);
            }
        }
    }
    void Vector(const math::Vector4& v)
    {
        Float(v.x);
        Float(v.y);
        Float(v.z);
        Float(v.w);
    }
};
struct BoneBakeReader {
    std::span<const std::byte> bytes; ///< この読み取りで参照できるバイト範囲。
    size_t cursor = 0; ///< bytes の先頭から次に読む位置までのバイト数。
    bool valid = true; ///< 一度でも読み取りが範囲外になれば false。
    uint32_t U32() {
        // 残りサイズの減算がアンダーフローしないよう、先にカーソルを検証する。
        if (cursor > bytes.size() || bytes.size() - cursor < sizeof(uint32_t)) {
            valid = false;
            return 0;
        }

        uint32_t value = 0;
        for (size_t byteIndex = 0; byteIndex < sizeof(value); ++byteIndex) {
            value |= std::to_integer<uint32_t>(bytes[cursor++]) << (byteIndex * 8);
        }
        return value;
    }
    uint64_t U64()
    {
        const uint64_t low = U32();
        return low | (static_cast<uint64_t>(U32()) << 32);
    }
    float Float() { return std::bit_cast<float>(U32()); }
    double Double() { return std::bit_cast<double>(U64()); }
    math::Matrix4 Matrix()
    {
        math::Matrix4 m;
        for (auto& row : m.m) {
            for (float& v : row) {
                v = Float();
            }
        }
        return m;
    }
    math::Vector4 Vector()
    {
        const float x = Float(), y = Float(), z = Float(), w = Float();
        return {x, y, z, w};
    }
};
uint64_t BoneBakeChecksum(std::span<const std::byte> bytes)
{
    BoneBakeHash h; for (const auto b : bytes) h.Byte(std::to_integer<uint8_t>(b)); return h.value;
}
}

uint64_t BoneBakeSkeletonFingerprint(const Skeleton& skeleton)
{
    BoneBakeHash h;
    h.Integer(BakedBoneAnimation::FORMAT_VERSION);
    h.Integer(static_cast<uint64_t>(skeleton.rootNodeIndex));
    h.Matrix(skeleton.rootInverseTransform);
    h.Integer(skeleton.nodes.size());
    h.Integer(skeleton.bones.size());
    for (const auto& n : skeleton.nodes) {
        h.String(n.name);
        h.Integer(static_cast<uint64_t>(n.parentIndex));
        h.Integer(static_cast<uint64_t>(n.boneIndex));
        h.Vector(n.bindTranslation);
        h.Quaternion(n.bindRotation);
        h.Vector(n.bindScale);
        h.Matrix(n.localBindTransform);
        h.Integer(n.children.size()); for (int c : n.children) h.Integer(static_cast<uint64_t>(c));
    }
    for (const auto& b : skeleton.bones) {
        h.String(b.name);
        h.Integer(static_cast<uint64_t>(b.nodeIndex));
        h.Matrix(b.offsetMatrix);
    }
    return h.value;
}
uint64_t BoneBakeClipFingerprint(const AnimationClip& clip)
{
    BoneBakeHash h;
    h.Integer(BakedBoneAnimation::FORMAT_VERSION);
    h.String(clip.name);
    h.Double(clip.durationSeconds);
    h.Double(clip.durationTicks);
    h.Double(clip.ticksPerSecond);
    h.Float(clip.frameRate);
    h.Integer(clip.loop);
    h.Integer(clip.hasRootMotion);
    h.Integer(clip.propertyTracks.size());
    h.Integer(clip.tracks.size());
    for (const auto& t : clip.tracks) {
        h.String(t.nodeName);
        h.String(t.targetPath);
        h.Integer(static_cast<uint8_t>(t.interp));
        h.Integer(t.positions.size());
        for (const auto& k : t.positions) {
            h.Double(k.time);
            h.Vector(k.value);
        }
        h.Integer(t.rotations.size());
        for (const auto& k : t.rotations) {
            h.Double(k.time);
            h.Quaternion(k.value);
        }
        h.Integer(t.scales.size());
        for (const auto& k : t.scales) {
            h.Double(k.time);
            h.Vector(k.value);
        }
    }
    return h.value;
}

BoneBakeStatus ValidateBakedBoneAnimation(const BakedBoneAnimation& bake)
{
    if (!BoneBakeShape(bake)) {
        return BoneBakeStatus::INVALID_DATA;
    }
    std::vector<uint32_t> order;
    if (!BoneBakeOrder(bake, order)) {
        return BoneBakeStatus::INVALID_SKELETON;
    }
    for (size_t i = 0; i < bake.nodes.size(); ++i) {
        const int32_t bone = bake.nodes[i].bone;
        if (bone < -1 || bone >= static_cast<int32_t>(bake.bones.size())) {
            return BoneBakeStatus::INVALID_SKELETON;
        }
        if (bone >= 0 && bake.bones[static_cast<size_t>(bone)].node != i) {
            return BoneBakeStatus::INVALID_SKELETON;
        }
        if (bake.nodes[i].padding[0] || bake.nodes[i].padding[1]) {
            return BoneBakeStatus::INVALID_DATA;
        }
    }
    for (size_t i = 0; i < bake.bones.size(); ++i) {
        const auto& bone = bake.bones[i];
        if (bone.node >= bake.nodes.size() || bake.nodes[bone.node].bone != static_cast<int32_t>(i) || !BoneBakeAffine(bone.offset)) {
            return BoneBakeStatus::INVALID_SKELETON;
        }
        for (uint32_t p : bone.padding) if (p) return BoneBakeStatus::INVALID_DATA;
    }
    for (const auto& v : bake.samples) if (!BoneBakeValidTransform(v)) return BoneBakeStatus::INVALID_DATA;
    const float minimumRadius = BoneBakeRadius(bake, order);
    if (minimumRadius < 0.0f || bake.conservativeRadius < minimumRadius) {
        return BoneBakeStatus::INVALID_DATA;
    }
    return BoneBakeStatus::OK;
}

BoneBakeStatus BakeBoneAnimation(const Skeleton& skeleton, const AnimationClip& clip,
                                const BoneBakeSettings& settings, BakedBoneAnimation& output)
{
    if (!std::isfinite(settings.sampleRate) || settings.sampleRate < 1.0f || settings.sampleRate > 1000.0f
        || !std::isfinite(settings.meshRadius) || settings.meshRadius < 0.0f || settings.maxFrames < 2
        || settings.maxFrames > BONE_BAKE_MAX_FRAMES || settings.maxSampleBytes > BONE_BAKE_MAX_BYTES || settings.maxSampleBytes < 48) {
        return BoneBakeStatus::INVALID_SETTINGS;
    }
    if (!std::isfinite(clip.durationSeconds) || clip.durationSeconds <= 0.0 || !std::isfinite(clip.durationTicks)
        || clip.durationTicks <= 0.0 || !std::isfinite(clip.ticksPerSecond) || clip.ticksPerSecond <= 0.0
        || std::abs(clip.durationSeconds * clip.ticksPerSecond - clip.durationTicks) > 0.0001 * (1.0 + clip.durationTicks)) {
        return BoneBakeStatus::INVALID_CLIP;
    }
    if (clip.hasRootMotion || !clip.propertyTracks.empty()) {
        return BoneBakeStatus::UNSUPPORTED_SIDE_EFFECT;
    }
    if (skeleton.nodes.empty() || skeleton.nodes.size() > BONE_BAKE_MAX_NODES || skeleton.bones.empty() || skeleton.bones.size() > MAX_SKINNING_BONES
        || skeleton.rootNodeIndex < 0 || static_cast<size_t>(skeleton.rootNodeIndex) >= skeleton.nodes.size() || !BoneBakeAffine(skeleton.rootInverseTransform)) {
        return BoneBakeStatus::INVALID_SKELETON;
    }
    // 区間数が有効なことを確認し、両端を含むフレーム数でサンプル容量を見積もる。
    const double intervals = std::ceil(clip.durationSeconds * settings.sampleRate);
    if (!std::isfinite(intervals) || intervals >= settings.maxFrames || intervals < 1.0) {
        return BoneBakeStatus::CAPACITY_EXCEEDED;
    }
    const double sampleCount = (intervals + 1.0) * skeleton.nodes.size();
    if (sampleCount > settings.maxSampleBytes / sizeof(BakedBoneTransform)) {
        return BoneBakeStatus::CAPACITY_EXCEEDED;
    }

    BakedBoneAnimation b;
    b.skeletonFingerprint = BoneBakeSkeletonFingerprint(skeleton);
    b.clipFingerprint = BoneBakeClipFingerprint(clip);
    b.durationSeconds = clip.durationSeconds;
    b.sampleRate = settings.sampleRate;
    b.sourceMeshRadius = settings.meshRadius;
    b.frameCount = static_cast<uint32_t>(intervals) + 1u;
    b.root = static_cast<uint32_t>(skeleton.rootNodeIndex);
    b.loop = clip.loop;
    b.rootInverse = skeleton.rootInverseTransform;
    std::unordered_map<std::string, uint32_t> names;
    for (uint32_t i = 0; i < skeleton.nodes.size(); ++i) {
        // トラック名が一意のノードを指すことを確認してから、バインド姿勢を検証する。
        const auto& node = skeleton.nodes[i];
        if (node.name.empty() || !names.emplace(node.name, i).second) {
            return BoneBakeStatus::INVALID_SKELETON;
        }
        if (!math::IsFinite(node.bindTranslation) || !math::IsFinite(node.bindScale) || !BoneBakeUnit(node.bindRotation)) {
            return BoneBakeStatus::INVALID_SKELETON;
        }
        if (!BoneBakeAffine(node.localBindTransform)) {
            return BoneBakeStatus::INVALID_SKELETON;
        }
        const auto bindFromTrs = math::Matrix4::TRS(node.bindTranslation, node.bindRotation, node.bindScale);
        if (!BoneBakeNearMatrix(bindFromTrs, node.localBindTransform)) {
            return BoneBakeStatus::INVALID_SKELETON;
        }
        b.nodes.push_back({node.parentIndex, node.boneIndex, {}});
    }
    for (const auto& bone : skeleton.bones) {
        if (bone.nodeIndex < 0 || static_cast<size_t>(bone.nodeIndex) >= skeleton.nodes.size() || !BoneBakeAffine(bone.offsetMatrix)) {
            return BoneBakeStatus::INVALID_SKELETON;
        }
        b.bones.push_back({bone.offsetMatrix, static_cast<uint32_t>(bone.nodeIndex), {}});
    }
    std::vector<uint32_t> order;
    if (!BoneBakeOrder(b, order)) {
        return BoneBakeStatus::INVALID_SKELETON;
    }
    std::vector<uint32_t> childCount(skeleton.nodes.size());
    for (size_t i = 0; i < skeleton.nodes.size(); ++i) {
        std::unordered_set<int> children;
        for (int child : skeleton.nodes[i].children) {
            if (child < 0 || static_cast<size_t>(child) >= skeleton.nodes.size() || !children.insert(child).second
                || skeleton.nodes[static_cast<size_t>(child)].parentIndex != static_cast<int>(i)) {
                return BoneBakeStatus::INVALID_SKELETON;
            }
            ++childCount[static_cast<size_t>(child)];
        }
    }
    for (size_t i = 0; i < skeleton.nodes.size(); ++i)
        if (childCount[i] != (i == b.root ? 0u : 1u)) {
            return BoneBakeStatus::INVALID_SKELETON;
        }
    std::vector<const NodeAnimationTrack*> tracks(skeleton.nodes.size());
    for (const auto& t : clip.tracks) {
        const auto it = names.find(t.nodeName);
        if (it == names.end() || tracks[it->second] || t.interp != AnimInterp::Linear) {
            return BoneBakeStatus::UNSUPPORTED_TRACK;
        }
        if (!BoneBakeKeys(t.positions, clip.durationTicks, [](const auto& v) { return math::IsFinite(v); })
            || !BoneBakeKeys(t.scales, clip.durationTicks, [](const auto& v) { return math::IsFinite(v); })
            || !BoneBakeKeys(t.rotations, clip.durationTicks, [](const auto& v) { return BoneBakeUnit(v); })) {
            return BoneBakeStatus::INVALID_CLIP;
        }
        tracks[it->second] = &t;
    }
    b.samples.reserve(static_cast<size_t>(b.frameCount) * b.nodes.size());
    for (uint32_t frame = 0; frame < b.frameCount; ++frame) {
        const double ticks = clip.durationTicks * (static_cast<double>(frame) / (b.frameCount - 1u));
        for (size_t i = 0; i < skeleton.nodes.size(); ++i) {
            const auto& n = skeleton.nodes[i];
            const auto* t = tracks[i];
            b.samples.push_back({
                BoneBakePacked(t ? SampleVectorKeys(t->positions, ticks, n.bindTranslation) : n.bindTranslation),
                BoneBakePacked(t ? SampleQuaternionKeys(t->rotations, ticks, n.bindRotation) : n.bindRotation),
                BoneBakePacked(t ? SampleVectorKeys(t->scales, ticks, n.bindScale) : n.bindScale)});
        }
    }
    b.conservativeRadius = BoneBakeRadius(b, order);
    if (const auto status = ValidateBakedBoneAnimation(b); status != BoneBakeStatus::OK) {
        return status;
    }
    output = std::move(b);
    return BoneBakeStatus::OK;
}

BoneBakeStatus ValidateBoneBakeSource(const BakedBoneAnimation& bake, const Skeleton& skeleton,
                                    const AnimationClip& clip, float lodMeshRadius)
{
    if (const auto status = ValidateBakedBoneAnimation(bake); status != BoneBakeStatus::OK) {
        return status;
    }
    if (BoneBakeSkeletonFingerprint(skeleton) != bake.skeletonFingerprint) {
        return BoneBakeStatus::INCOMPATIBLE_SKELETON;
    }
    if (BoneBakeClipFingerprint(clip) != bake.clipFingerprint) {
        return BoneBakeStatus::STALE_SOURCE;
    }
    if (!std::isfinite(lodMeshRadius) || lodMeshRadius < 0.0f || lodMeshRadius > bake.sourceMeshRadius) {
        return BoneBakeStatus::INCOMPATIBLE_LOD;
    }
    return BoneBakeStatus::OK;
}

BoneBakeStatus ResolveBakedBoneFrame(const BakedBoneAnimation& b, double elapsed, double speed,
                                   double phase, bool loop, BakedBoneFrame& output)
{
    if (!BoneBakeShape(b) || !std::isfinite(elapsed) || !std::isfinite(speed) || !std::isfinite(phase)) {
        return BoneBakeStatus::INVALID_DATA;
    }
    double time = elapsed * speed + phase;
    if (!std::isfinite(time)) {
        return BoneBakeStatus::INVALID_DATA;
    }
    if (loop) {
        time = std::fmod(time, b.durationSeconds);
        if (time < 0.0) {
            time += b.durationSeconds;
        }
    } else {
        time = std::clamp(time, 0.0, b.durationSeconds);
    }
    const double position = std::clamp(time / b.durationSeconds * (b.frameCount - 1u), 0.0, static_cast<double>(b.frameCount - 1u));
    const uint32_t first = static_cast<uint32_t>(std::floor(position));
    output = {first, (std::min)(first + 1u, b.frameCount - 1u), static_cast<float>(position - first), 0};
    return BoneBakeStatus::OK;
}

BoneBakeStatus BoneBakeBlendRadius(const BakedBoneAnimation& b, const BakedBoneAnimation& target, float& output)
{
    if (ValidateBakedBoneAnimation(b) != BoneBakeStatus::OK || ValidateBakedBoneAnimation(target) != BoneBakeStatus::OK) {
        return BoneBakeStatus::INVALID_DATA;
    }
    if (!BoneBakeCompatible(b, target)) {
        return BoneBakeStatus::INCOMPATIBLE_SKELETON;
    }
    std::vector<uint32_t> order;
    if (!BoneBakeOrder(b, order)) {
        return BoneBakeStatus::INVALID_SKELETON;
    }
    const float radius = BoneBakeRadius(b, order, &target);
    if (radius < 0.0f) {
        return BoneBakeStatus::INVALID_DATA;
    }
    output = radius;
    return BoneBakeStatus::OK;
}

BoneBakeStatus EvaluateBakedBoneAnimation(const BakedBoneAnimation& b, const BakedBoneFrame& f,
                                        std::vector<math::Matrix4>& palette, std::vector<math::Matrix4>& nodeGlobals,
                                        const BakedBoneAnimation* target, const BakedBoneFrame* tf, float weight,
                                        BakedBoneWorkspace* workspace)
{
    if (!BoneBakeFrameValid(b, f)) {
        return BoneBakeStatus::INVALID_DATA;
    }
    if (!std::isfinite(weight) || weight < 0.0f || weight > 1.0f) {
        return BoneBakeStatus::INVALID_DATA;
    }

    // ブレンド先のクリップとフレームは組で受け取る。両クリップの骨格を照合してからサンプルを参照する。
    const bool hasTarget = target != nullptr;
    const bool hasTargetFrame = tf != nullptr;
    if (hasTarget != hasTargetFrame) {
        return BoneBakeStatus::INVALID_DATA;
    }
    if (target && !BoneBakeCompatible(b, *target)) {
        return BoneBakeStatus::INCOMPATIBLE_SKELETON;
    }
    if (target && !BoneBakeFrameValid(*target, *tf)) {
        return BoneBakeStatus::INVALID_DATA;
    }
    // 行列は作業領域に構築し、全ノードと出力骨を評価してから公開する。
    BakedBoneWorkspace temporary;
    auto& scratch = workspace ? *workspace : temporary;
    auto& order = scratch.order;
    if (!BoneBakeOrder(b, order, &scratch.visited)) {
        return BoneBakeStatus::INVALID_SKELETON;
    }
    auto& globals = scratch.globals;
    auto& matrices = scratch.matrices;
    globals.resize(b.nodes.size());
    matrices.resize(b.bones.size());
    for (uint32_t i : order) {
        const auto& a = b.samples[static_cast<size_t>(f.first) * b.nodes.size() + i];
        const auto& z = b.samples[static_cast<size_t>(f.second) * b.nodes.size() + i];
        if (!BoneBakeValidTransform(a) || !BoneBakeValidTransform(z)) {
            return BoneBakeStatus::INVALID_DATA;
        }
        auto local = BoneBakeInterpolate(a, z, f.alpha);
        if (target) {
            const auto& ta = target->samples[static_cast<size_t>(tf->first) * b.nodes.size() + i];
            const auto& tz = target->samples[static_cast<size_t>(tf->second) * b.nodes.size() + i];
            if (!BoneBakeValidTransform(ta) || !BoneBakeValidTransform(tz)) {
                return BoneBakeStatus::INVALID_DATA;
            }
            local = BoneBakeInterpolate(local, BoneBakeInterpolate(ta, tz, tf->alpha), weight);
        }
        const auto m = math::Matrix4::TRS(BoneBakeVec(local.translation), BoneBakeQuat(local.rotation), BoneBakeVec(local.scale));
        globals[i] = b.nodes[i].parent < 0 ? m : globals[static_cast<size_t>(b.nodes[i].parent)] * m;
        if (!BoneBakeAffine(globals[i])) {
            return BoneBakeStatus::INVALID_DATA;
        }
    }
    for (size_t i = 0; i < b.bones.size(); ++i) {
        const auto& bone = b.bones[i];
        if (bone.node >= globals.size() || b.nodes[bone.node].bone != static_cast<int32_t>(i) || !BoneBakeAffine(bone.offset)) {
            return BoneBakeStatus::INVALID_SKELETON;
        }
        matrices[i] = b.rootInverse * globals[bone.node] * bone.offset;
        if (!BoneBakeAffine(matrices[i])) {
            return BoneBakeStatus::INVALID_DATA;
        }
    }
    palette.swap(matrices);
    nodeGlobals.swap(globals);
    return BoneBakeStatus::OK;
}

BoneBakeStatus EncodeBoneBake(const BakedBoneAnimation& bake, std::vector<std::byte>& output)
{
    if (const auto status = ValidateBakedBoneAnimation(bake); status != BoneBakeStatus::OK) {
        return status;
    }
    BoneBakeWriter w;
    w.U32(BONE_BAKE_MAGIC);
    w.U32(BakedBoneAnimation::FORMAT_VERSION);
    w.U64(bake.skeletonFingerprint);
    w.U64(bake.clipFingerprint);
    w.Double(bake.durationSeconds);
    w.Float(bake.sampleRate);
    w.Float(bake.sourceMeshRadius);
    w.Float(bake.conservativeRadius);
    w.U32(bake.frameCount);
    w.U32(bake.root);
    w.U32(bake.loop ? 1u : 0u);
    w.U32(static_cast<uint32_t>(bake.nodes.size()));
    w.U32(static_cast<uint32_t>(bake.bones.size()));
    w.Matrix(bake.rootInverse);
    for (const auto& n : bake.nodes) {
        w.U32(std::bit_cast<uint32_t>(n.parent));
        w.U32(std::bit_cast<uint32_t>(n.bone));
    }
    for (const auto& bone : bake.bones) {
        w.Matrix(bone.offset);
        w.U32(bone.node);
    }
    for (const auto& s : bake.samples) {
        w.Vector(s.translation);
        w.Vector(s.rotation);
        w.Vector(s.scale);
    }
    w.U64(BoneBakeChecksum(w.bytes));
    output = std::move(w.bytes);
    return BoneBakeStatus::OK;
}

BoneBakeStatus DecodeBoneBake(std::span<const std::byte> bytes, BakedBoneAnimation& output)
{
    constexpr size_t HEADER_BYTES = 128;
    constexpr size_t CHECKSUM_BYTES = 8;
    constexpr uint64_t NODE_BYTES = 8;
    constexpr uint64_t BINDING_BYTES = 68;
    constexpr uint64_t TRANSFORM_BYTES = 48;
    constexpr uint64_t MAX_FILE_BYTES = HEADER_BYTES + CHECKSUM_BYTES + BONE_BAKE_MAX_BYTES
        + BONE_BAKE_MAX_NODES * NODE_BYTES + MAX_SKINNING_BONES * BINDING_BYTES;

    // ヘッダーを読む前に、ファイル全体のサイズと末尾のチェックサムを確認する。
    if (bytes.size() < HEADER_BYTES + CHECKSUM_BYTES || bytes.size() > MAX_FILE_BYTES) {
        return BoneBakeStatus::INVALID_DATA;
    }
    const auto payload = bytes.first(bytes.size() - CHECKSUM_BYTES);
    BoneBakeReader checksumReader{bytes.last(CHECKSUM_BYTES)};
    if (BoneBakeChecksum(payload) != checksumReader.U64()) {
        return BoneBakeStatus::INVALID_DATA;
    }

    BoneBakeReader reader{payload};
    if (reader.U32() != BONE_BAKE_MAGIC || reader.U32() != BakedBoneAnimation::FORMAT_VERSION) {
        return BoneBakeStatus::INVALID_DATA;
    }
    BakedBoneAnimation candidate;
    candidate.skeletonFingerprint = reader.U64();
    candidate.clipFingerprint = reader.U64();
    candidate.durationSeconds = reader.Double();
    candidate.sampleRate = reader.Float();
    candidate.sourceMeshRadius = reader.Float();
    candidate.conservativeRadius = reader.Float();
    candidate.frameCount = reader.U32();
    candidate.root = reader.U32();
    const uint32_t loop = reader.U32();
    candidate.loop = loop != 0;
    const uint32_t nodeCount = reader.U32();
    const uint32_t boneCount = reader.U32();
    candidate.rootInverse = reader.Matrix();
    if (!reader.valid || reader.cursor != HEADER_BYTES || loop > 1u) {
        return BoneBakeStatus::INVALID_DATA;
    }
    if (nodeCount == 0 || nodeCount > BONE_BAKE_MAX_NODES || boneCount == 0 || boneCount > MAX_SKINNING_BONES) {
        return BoneBakeStatus::INVALID_DATA;
    }
    if (candidate.frameCount < 2 || candidate.frameCount > BONE_BAKE_MAX_FRAMES) {
        return BoneBakeStatus::INVALID_DATA;
    }

    // ファイル上の各要素の長さで必要なバイト数を求め、配列を確保する前に照合する。
    const uint64_t sampleCount = static_cast<uint64_t>(nodeCount) * candidate.frameCount;
    if (sampleCount > BONE_BAKE_MAX_BYTES / sizeof(BakedBoneTransform)) {
        return BoneBakeStatus::INVALID_DATA;
    }
    const uint64_t expectedBytes = HEADER_BYTES + nodeCount * NODE_BYTES + boneCount * BINDING_BYTES
        + sampleCount * TRANSFORM_BYTES;
    if (expectedBytes != payload.size()) {
        return BoneBakeStatus::INVALID_DATA;
    }

    candidate.nodes.reserve(nodeCount);
    candidate.bones.reserve(boneCount);
    candidate.samples.reserve(static_cast<size_t>(sampleCount));
    for (uint32_t nodeIndex = 0; nodeIndex < nodeCount; ++nodeIndex) {
        const auto parent = std::bit_cast<int32_t>(reader.U32());
        const auto bone = std::bit_cast<int32_t>(reader.U32());
        candidate.nodes.push_back({parent, bone, {}});
    }
    for (uint32_t boneIndex = 0; boneIndex < boneCount; ++boneIndex) {
        const auto matrix = reader.Matrix();
        const auto node = reader.U32();
        candidate.bones.push_back({matrix, node, {}});
    }
    for (uint64_t sampleIndex = 0; sampleIndex < sampleCount; ++sampleIndex) {
        const auto translation = reader.Vector();
        const auto rotation = reader.Vector();
        const auto scale = reader.Vector();
        candidate.samples.push_back({translation, rotation, scale});
    }

    // デコードと骨格・サンプルの検証が完了するまで、既存の出力を保持する。
    if (!reader.valid || reader.cursor != payload.size()) {
        return BoneBakeStatus::INVALID_DATA;
    }
    if (const auto status = ValidateBakedBoneAnimation(candidate); status != BoneBakeStatus::OK) {
        return status;
    }
    output = std::move(candidate);
    return BoneBakeStatus::OK;
}
}
