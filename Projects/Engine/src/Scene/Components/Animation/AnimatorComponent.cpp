/// @file    AnimatorComponent.cpp
/// @brief   AnimatorComponent のうち、ヘッダーへ置くと依存が重くなる診断だけを実装する。
/// @author  Hasegawa Jin
/// @date    2026-09-10
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>

#include <Core/Logger/Logger.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Model/Model.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <mutex>
#include <string>
#include <unordered_set>

namespace fbzz::scene {

namespace {

/// ReportedKeys() を守るミューテックス。
/// 守る理由: 警告の判定は Script (メインスレッド) と、ワーカーで並列に動く別のシステムの両方から呼ばれうる。unordered_set への insert は内部の表を書き換えるので、
/// 2 つのスレッドが同時に insert すると、データ競合 (同期なしに同じメモリを複数スレッドが触り、1 つ以上が書くこと) で表が壊れる。
/// 関数内 static にしているので、最初の呼び出しスレッドが作り、他のスレッドは作り終わるまで待つ (C++11 以降の保証)。ロックの範囲は insert の 1 回だけにして、他のスレッドをログ出力の間まで待たせない。
std::mutex& ReportedMutex()
{
    static std::mutex mutex;
    return mutex;
}

/// 既に警告した「API 名|レイヤー名」の集合。同じ名前の間違いを毎フレーム警告し続けないために覚える。触るときは必ず ReportedMutex() を取る。
std::unordered_set<std::string>& ReportedKeys()
{
    static std::unordered_set<std::string> keys;
    return keys;
}

} // namespace

const asset::AnimationClip& AnimatorComponent::ClipAt(std::size_t index) const
{
    // index 番目のクリップを返す。見つからなければ、空のクリップを返す (null を返さず、呼び出し側の分岐を減らすため)。
    // クリップの持ち方は 2 通り: このコンポーネントが直接持つ clips と、AssetManager が持つ共有クリップへの参照 (sharedClips)。clips があればそちらを優先する。
    // 呼ばれるスレッド: アニメーションを評価するシステム (メインまたはワーカー)。読み取りだけで、static の empty は初期化後に変わらないので、複数スレッドが同時に呼んでも安全。AssetManager::Get の同期は AssetManager 側が担う。
    // 関数内 static: 初回の呼び出しで作られ、同時に呼んだ他のスレッドはその完了を待つ。以後は読み取り専用。
    static const asset::AnimationClip empty;
    if (!clips.empty()) {
        return index < clips.size() ? clips[index] : empty;
    }
    if (index >= sharedClips.size()) {
        return empty;
    }
    // 共有クリップは、クリップ単体のアセットを優先して探し、無ければ、それを含むモデルの中のクリップ (modelClipIndex 番目) を探す。まだロード中で見つからなければ空を返す。
    const auto& reference = sharedClips[index];
    if (const auto* clip = asset::AssetManager::Get(reference.clip)) {
        return *clip;
    }
    const auto* model = asset::AssetManager::Get(reference.model);
    return model && reference.modelClipIndex < model->clips.size()
        ? model->clips[reference.modelClipIndex] : empty;
}

bool AnimatorComponent::SetUpdateLod(bool enabledValue, float nearDistance, float farDistance, float midInterval, float farInterval)
{
    // 遠くのアニメーションの姿勢評価を間引く設定 (LOD) を検証して適用する。呼ばれるスレッド: 設定を変える側 (エディター・スクリプト、メインスレッド)。
    // 値が不正なら何も変えずに false を返す。途中までの更新が残ると、近い距離 > 遠い距離のような矛盾した状態になるため、すべて検証してから一度に代入する。
    // 距離と間隔が有限であることを確認した後、それぞれの値域と順序を検証する。
    // NaN や無限大を弾く。以降の大小比較は NaN に対して常に false になり、検証をすり抜けてしまうため、先に確認する。
    if (!std::isfinite(nearDistance) || !std::isfinite(farDistance) || !std::isfinite(midInterval)
        || !std::isfinite(farInterval)) {
        return false;
    }
    if (nearDistance < 0 || farDistance < nearDistance) {
        return false;
    }
    if (midInterval < 0 || farInterval < midInterval || farInterval > 1.0f) {
        return false;
    }

    // 検証済みの値を代入する。poseUpdateElapsed を farInterval にするのは、設定直後の最初のフレームで必ず姿勢を評価させる (間隔が経過済みとみなす) ため。
    poseLodEnabled = enabledValue;
    poseLodNearDistance = nearDistance;
    poseLodFarDistance = farDistance;
    poseLodMidInterval = midInterval;
    poseLodFarInterval = farInterval;
    poseUpdateElapsed = farInterval;
    return true;
}

void AnimatorComponent::Reflect(IReflector& r)
{
    // シリアライズ・エディターのインスペクター用に、保存する項目を列挙する。enum は整数へ変換して読み書きし、戻すときに enum へ戻す (反映器は整数や文字列などの基本型しか扱えないため)。
    // 読み込み時にも同じ関数が使われ、r.Field が値を書き込む。呼ばれるスレッド: シーンの読み込み・保存、エディターの UI (メインスレッド)。
    r.Field("enabled",          enabled);
    r.Field("controllerPath",   controllerPath);
    r.Field("speed",            speed);
    r.Field("playing",          playing);
    r.Field("externalPose",     externalPose);
    r.Field("poseLodEnabled", poseLodEnabled);
    r.Field("boneBakeMode", boneBakeMode);
    r.Field("boneBakeSampleRate", boneBakeSampleRate);
    r.Field("boneBakeMinDistance", boneBakeMinDistance);
    r.Field("boneBakeRequireCpuBones", boneBakeRequireCpuBones);
    r.Field("poseLodNearDistance", poseLodNearDistance);
    r.Field("poseLodFarDistance", poseLodFarDistance);
    r.Field("poseLodMidInterval", poseLodMidInterval);
    r.Field("poseLodFarInterval", poseLodFarInterval);
    // ルートモーション (アニメーションに含まれる移動量でキャラクターを動かす機能) の設定。
    int mode = static_cast<int>(rootMotion.mode);
    int source = static_cast<int>(rootMotion.source);
    int poseMode = static_cast<int>(rootMotion.poseMode);
    r.Field("rootMotionMode", mode);
    r.Field("rootMotionSource", source);
    r.Field("rootMotionPoseMode", poseMode);
    rootMotion.mode = static_cast<RootMotionMode>(mode);
    rootMotion.source = static_cast<RootMotionSource>(source);
    rootMotion.poseMode = static_cast<RootMotionPoseMode>(poseMode);
    r.Field("rootMotionNodeName", rootMotion.nodeName);
    r.Field("rootMotionTarget",   rootMotion.targetPath);
    int applyXZ = static_cast<int>(rootMotion.applyXZ);
    int applyY = static_cast<int>(rootMotion.applyY);
    int applyRotation = static_cast<int>(rootMotion.applyRotation);
    r.Field("rootMotionApplyXZ", applyXZ);
    r.Field("rootMotionApplyY", applyY);
    r.Field("rootMotionApplyRotation", applyRotation);
    rootMotion.applyXZ = static_cast<RootMotionAxisOverride>(applyXZ);
    rootMotion.applyY = static_cast<RootMotionAxisOverride>(applyY);
    rootMotion.applyRotation = static_cast<RootMotionAxisOverride>(applyRotation);
    r.Field("rootMotionPositionScale", rootMotion.positionScale);
    r.Field("rootMotionRotationScale", rootMotion.rotationScale);
    r.Field("defaultStateName", defaultStateName);
}

void AnimatorComponent::SetFloat(std::string_view name, float v)
{
    // 以下の Set* / Get* は、名前と型が一致するパラメーターを線形に探して値を読み書きする。パラメーターは数個程度で、線形探索のほうが速く単純。
    // 型が違う同名パラメーターには触れない。見つからなければ何もしない (スクリプトの打ち間違いでクラッシュさせない)。
    // 呼ばれるスレッド: Script (メインスレッド) が Set* を呼び、アニメーションのシステムが Get* で読む。Script と AnimatorSystem は別の Phase で順に動くので、同時には触らない (同期はスケジューラーの Phase 順に任せ、ここにロックは無い)。
    for (auto& p : parameters)
        if (p.name == name && p.type == ParamType::Float) {
            p.floatValue = v;
            return;
        }
}

void AnimatorComponent::SetInt(std::string_view name, int v)
{
    for (auto& p : parameters)
        if (p.name == name && p.type == ParamType::Int) {
            p.intValue = v;
            return;
        }
}

void AnimatorComponent::SetBool(std::string_view name, bool v)
{
    for (auto& p : parameters)
        if (p.name == name && p.type == ParamType::Bool) {
            p.boolValue = v;
            return;
        }
}

void AnimatorComponent::SetTrigger(std::string_view name)
{
    // トリガーは、遷移が消費するまで true を保つ 1 回きりの合図。値は boolValue に持つ。
    for (auto& p : parameters)
        if (p.name == name && p.type == ParamType::Trigger) {
            p.boolValue = true;
            return;
        }
}

float AnimatorComponent::GetFloat(std::string_view name) const
{
    for (const auto& p : parameters)
        if (p.name == name && p.type == ParamType::Float) {
            return p.floatValue;
        }
    return 0.0f;
}

int AnimatorComponent::GetInt(std::string_view name) const
{
    for (const auto& p : parameters)
        if (p.name == name && p.type == ParamType::Int) {
            return p.intValue;
        }
    return 0;
}

bool AnimatorComponent::GetBool(std::string_view name) const
{
    // Bool とトリガーはどちらも boolValue に値を持つので、両方を読めるようにする。
    for (const auto& p : parameters)
        if (p.name == name &&
            (p.type == ParamType::Bool || p.type == ParamType::Trigger)) {
            return p.boolValue;
        }
    return false;
}

void AnimatorComponent::SetLayerWeight(std::string_view layerName, float w)
{
    // レイヤーの重み (他のレイヤーとブレンドする割合) を設定する。範囲外は MAX_LAYER_WEIGHT までに丸める。名前が無いレイヤーなら、警告を 1 回だけ出す。
    AnimationLayer* l = FindLayer(layerName);
    if (!l) {
        ReportUnknownAnimationLayer("SetLayerWeight", layerName, layers);
        return;
    }
    l->weight = std::clamp(w, 0.0f, MAX_LAYER_WEIGHT);
}

std::string AnimatorComponent::GetLayerState(std::string_view layerName) const
{
    // 指定したレイヤーが今再生している状態の名前を返す。レイヤーが無ければ空文字。
    const AnimationLayer* l = FindLayer(layerName);
    if (!l) {
        return {};
    }
    return l->runtime.currentStateName;
}

void AnimatorComponent::PlayLayerState(std::string_view layerName, std::string_view stateName)
{
    // 指定したレイヤーの状態を、名前で強制的に切り替える。実際の遷移の評価は AnimatorSystem が次のフレームで行う。
    AnimationLayer* l = FindLayer(layerName);
    if (!l) {
        ReportUnknownAnimationLayer("PlayLayerState", layerName, layers);
        return;
    }
    // Controller 初回ロード前でも要求をランタイム状態へ保持する。Script は
    // AnimatorSystem より先に実行されるため、states がまだ空だと無言で消えうる。
    // ApplyAnimatorControllerAsset が同名 Layer の runtime を引き継ぎ、ロード後に実行する。
    if (stateName.empty()) {
        return;
    }
    l->runtime.currentStateName = std::string(stateName);
    l->runtime.stateTime   = 0.0f;
    l->runtime.blendToState.clear();
    l->runtime.blendWeight = 0.0f;
}

void AnimatorComponent::PlaySlot(std::string_view layerName,
                                 std::string_view sourcePath,
                                 std::string_view clipName,
                                 const AnimationSlotPlayOptions& options)
{
    // レイヤーの「スロット」(状態機械とは別に、一時的に重ねて再生する単発のクリップ。攻撃の動作など) の再生を要求する。
    // フェード時間は負にならないよう 0 以上へ丸める。時間 (time) を 0 に戻し、stopping を解いて、最初から再生させる。
    AnimationLayer* l = FindLayer(layerName);
    if (!l) {
        ReportUnknownAnimationLayer("PlaySlot", layerName, layers);
        return;
    }
    l->slot.sourcePath      = std::string(sourcePath);
    l->slot.clipName        = std::string(clipName);
    l->slot.fadeInDuration  = (std::max)(options.fadeIn, 0.0f);
    l->slot.fadeOutDuration = (std::max)(options.fadeOut, 0.0f);
    l->slot.speed           = options.speed;
    l->slot.loop            = options.loop;
    l->slot.time            = 0.0f;
    l->slot.stopping        = false;
    l->slot.active          = true;
}

void AnimatorComponent::StopSlot(std::string_view layerName, float fadeOut)
{
    // スロットを止める要求。すぐ消さず stopping を立て、fadeOut 秒かけて重みを下げてから止める (動きが突然切れないように)。fadeOut が負なら、PlaySlot で指定した値のまま使う。
    AnimationLayer* l = FindLayer(layerName);
    if (!l) {
        ReportUnknownAnimationLayer("StopSlot", layerName, layers);
        return;
    }
    // 鳴っていない Slot を止めるのは通常の使い方であり、報告対象の異常ではない。
    if (!l->slot.active) {
        return;
    }
    if (fadeOut >= 0.0f) {
        l->slot.fadeOutDuration = fadeOut;
    }
    l->slot.stopping = true;
}

float AnimatorComponent::GetNormalizedTime() const
{
    // 現在の状態の再生位置を 0〜1 に正規化して返す (1 でクリップの終わり)。
    return NormalizedTimeForState(currentStateName, stateTime);
}

float AnimatorComponent::GetBlendToNormalizedTime() const
{
    // 遷移先の状態の、同じ正規化した再生位置。
    return NormalizedTimeForState(blendToState, blendToTime);
}

const asset::AnimationClip* AnimatorComponent::FindClipForState(const AnimationState& st) const
{
    // 状態が再生するクリップを探す。見つからなければ nullptr。
    // 再生側と同じく、名前の完全一致 → 大文字小文字無視部分一致 → index で解決する。
    const asset::AnimationClip* clip = nullptr;
    if (!st.sourcePath.empty()) {
        for (size_t i = 0; i < ClipCount(); ++i) {
            if (i >= clipSourcePaths.size() ||
                clipSourcePaths[i] != st.sourcePath) {
                continue;
            }
            if (!clip) {
                clip = &ClipAt(i);
            }
            if (!st.clipName.empty() && ClipAt(i).name == st.clipName) {
                clip = &ClipAt(i);
                break;
            }
        }
    }
    // 名前が完全一致するクリップを探す (クリップ単位の読み込み元が分からない場合)。
    if (!clip && !st.clipName.empty()) {
        for (const auto& c : Clips())
            if (c.name == st.clipName) {
                clip = &c;
                break;
            }
    }
    // それでも無ければ、大文字小文字を無視した部分一致で探す。FBX の書き出しでクリップ名に接頭辞が付くことがあるため。
    if (!clip && !st.clipName.empty()) {
        auto toLower = [](std::string value) {
            for (char& ch : value) {
                ch = static_cast<char>(
                    std::tolower(static_cast<unsigned char>(ch)));
            }
            return value;
        };
        const std::string target = toLower(st.clipName);
        for (const auto& c : Clips())
            if (toLower(c.name).find(target) != std::string::npos) {
                clip = &c;
                break;
            }
    }
    if (!clip && st.clipIndex >= 0 &&
        st.clipIndex < static_cast<int>(ClipCount())) {
        clip = &ClipAt(static_cast<size_t>(st.clipIndex));
    }
    return clip;
}

float AnimatorComponent::NormalizedTimeForState(const std::string& stateName, float time) const
{
    // 状態名と経過時間から、クリップの長さに対する割合 (0〜1) を求める。クリップを持たない状態 (ブレンドツリーなど) は、ブレンドの長さに対する割合で代用する。
    if (stateName.empty()) {
        return 0.0f;
    }
    const AnimationState* st = nullptr;
    for (const auto& s : states)
        if (s.name == stateName) {
            st = &s;
            break;
        }
    if (!st) {
        return 0.0f;
    }
    if (st->mode != AnimationStateMode::Clip) {
        return currentBlendDuration > 0.0f
            ? std::clamp(time / currentBlendDuration, 0.0f, 1.0f)
            : 0.0f;
    }
    const asset::AnimationClip* clip = FindClipForState(*st);
    if (!clip) {
        return 0.0f;
    }
    const float dur = static_cast<float>(clip->GetDurationSeconds());
    return dur > 0.0f ? std::clamp(time / dur, 0.0f, 1.0f) : 0.0f;
}

void ReportUnknownAnimationLayer(const char* api,
                                 std::string_view layerName,
                                 const std::vector<AnimationLayer>& available)
{
    // 存在しないレイヤー名で API を呼んだことを、同じ (API, 名前) につき 1 回だけ警告する。呼ばれるスレッド: 任意 (Script はメインスレッド、他のシステムはワーカーでも呼びうる)。
    // 共有するのは、警告済みの集合 ReportedKeys() だけ。ミューテックスで守り、「insert して、新規かを見る」までを 1 つの臨界区間 (ロックを持つ間) にする。
    // こうしないと、2 つのスレッドが同時に同じキーを新規と判定し、同じ警告が 2 回出る。ロックを取る順序が問題になる他のロックは、この関数では取らない (ロックは 1 つだけで、デッドロックしない)。
    // レイヤーが 1 本も無いのは «名前の間違い» ではなく «まだ何も入っていない» で、
    // Controller の読み込みが済む前に Script が先に走った瞬間に起きる (Script は
    // AnimatorSystem より前に動く)。ここで鳴らすと、正しい名前を書いていても
    // 起動直後に必ず警告が出る。名前の取り違えは «候補があるのに一致しない» ときだけ
    // 判定できるので、空のときは黙る。
    if (available.empty()) {
        return;
    }

    const char* apiName = api ? api : "?";
    // string_view は終端されているとは限らないので、書式へ渡す前に必ず std::string にする。
    const std::string requested(layerName);

    {
        // ロックの範囲は insert の 1 回だけ。ログ出力や文字列の組み立ては、ロックの外で行い、他のスレッドを待たせない。insert は重複していれば .second が false で、すでに報告済みなので何もせず戻る。
        std::scoped_lock lock(ReportedMutex());
        if (!ReportedKeys().insert(std::string(apiName) + '|' + requested).second) {
            return;
        }
    }

    // 打ち間違いは «そのレイヤーが無い» ではなく «正しい名前が何か» を出さないと直せない。
    // 打ち間違いを直せるよう、そのアニメーターが持つレイヤー名をすべて並べて出す。
    std::string names;
    for (const auto& layer : available) {
        if (!names.empty()) {
            names += ", ";
        }
        names += layer.name;
    }
    if (names.empty()) {
        names = "(none)";
    }

    FBZZ_LOG_WARN(
        "AnimatorComponent::%s: no layer named '%s' - the call did nothing. "
        "Layers on this Animator: %s",
        apiName, requested.c_str(), names.c_str());
}

} // namespace fbzz::scene
