/// @file    EnvironmentResources.cpp
/// @brief   空連動 IBL の状態オブジェクト — dirty 判定の実装。
/// @author  Hasegawa Jin
/// @date    2026-07-01
/// @note 空に連動した IBL (image-based lighting: 空の見た目から作る環境光) を、いつ作り直すか (dirty 判定) を決める実装。
/// @note 空 (太陽・大気・雲) の状態を SkySignature にまとめ、前回作り直したときと比べて変わったときだけ再生成 (ベイク) する。
/// @note ベイクは空を立方体テクスチャに描いて環境光に変換する重い処理なので、毎フレームは行わない。
#include <Graphics/Frame/Resources/EnvironmentResources.hpp>
#include <cmath>
#include <cstdlib>
#include <string_view>

namespace fbzz::renderer {


bool EnvironmentResources::SkySignature::AtmosphereApproxEquals(const SkySignature& o, float eps) const
{
    // 大気のパラメーターが前回と (誤差 eps の範囲で) 同じかを返す。

    // 太陽方向を除く駆動パラメータが許容誤差内なら「(方向以外は) 同じ空」とみなす。太陽方向は連続的に動くため ConsumeDirty の角度閾値で別途扱う。
    // 引数名に near/far を使わない (`windows.h` が near/far を空マクロとして定義するため)。
    // 浮動小数点は完全一致を期待せず、差が eps 以下なら同じとみなす。
    auto approx = [eps](float a, float b) { return std::fabs(a - b) <= eps; };
    auto approxVec = [&](const math::Vector3& a, const math::Vector3& b) {
        return approx(a.x, b.x) && approx(a.y, b.y) && approx(a.z, b.z);
    };

    // 散乱・半径・光の色・空の暗さの全部と、空シェーダーのバージョンが一致していれば同じ空。
    return approxVec(rayleigh, o.rayleigh)
        && approx(mieScattering, o.mieScattering)
        && approx(skyScatterIntensity, o.skyScatterIntensity)
        && approx(mieG, o.mieG)
        && approx(planetRadius, o.planetRadius)
        && approx(atmosphereRadius, o.atmosphereRadius)
        && approxVec(lightColor, o.lightColor)
        && approxVec(ambientColor, o.ambientColor)
        && approx(skyDimmer, o.skyDimmer)
        && shaderVersion == o.shaderVersion;
}

bool EnvironmentResources::SkySignature::CloudApproxEquals(const SkySignature& o, float eps) const
{
    // 雲のパラメーターが前回と (誤差 eps の範囲で) 同じかを返す。

    // 雲の有効/無効が変わっていれば別物。両方とも無効なら中身は見る必要がない。
    if (cloudEnabled != o.cloudEnabled) {
        return false;
    }
    if (!cloudEnabled) {
        return true;
    }
    // 誤差付きの比較 (大気の比較と同じ考え方)。
    auto approx = [eps](float a, float b) { return std::fabs(a - b) <= eps; };
    auto approxVec = [&](const math::Vector4& a, const math::Vector4& b) {
        return approx(a.x, b.x) && approx(a.y, b.y) && approx(a.z, b.z) && approx(a.w, b.w);
    };
    // cloudNoise.z は時刻であり設定ではない。風・形の進化が動く場合だけ 2 Hz で更新する。
    return approxVec(cloud.cloudLayer, o.cloud.cloudLayer)
        && approx(cloud.cloudNoise.x, o.cloud.cloudNoise.x)
        && approx(cloud.cloudNoise.y, o.cloud.cloudNoise.y)
        && approx(cloud.cloudNoise.w, o.cloud.cloudNoise.w)
        && approxVec(cloud.cloudWind, o.cloud.cloudWind)
        && approxVec(cloud.cloudLighting, o.cloud.cloudLighting)
        && approxVec(cloud.cloudAlbedo, o.cloud.cloudAlbedo)
        && approxVec(cloud.cloudWeather, o.cloud.cloudWeather)
        && approxVec(cloud.cloudShading, o.cloud.cloudShading)
        && approxVec(cloud.cloudProfile, o.cloud.cloudProfile)
        && approxVec(cloud.cloudRange, o.cloud.cloudRange)
        && approxVec(cloud.cloudSunTint, o.cloud.cloudSunTint)
        && approxVec(cloud.cloudAmbTint, o.cloud.cloudAmbTint);
}

bool EnvironmentResources::ConsumeDirty(const SkySignature& current, float currentTimeSeconds,
    uint64_t frameStamp, bool animateCloudSettings)
{
    // 毎フレーム呼ばれ、「今フレーム、空から環境光を作り直すべきか」を返す。true を返したら、その時点の状態を「ベイク済み」として記録する。
    // 判定の順: 同じフレームで済んでいないか → 強制要求 → 雲の設定変更 → 空 (太陽・大気・雲の動き) の変化。
    // 変化があっても、細かい連続変化で毎フレーム重いベイクをしないよう最低間隔を空ける。

    // Scene/Game が同じ環境を使う。後のビューが違うカメラ位置でも同一フレームに捕捉し直さない。
    // frameStamp はフレーム番号。同じフレームですでに作り直していれば、別ビューからの 2 回目は何もしない。
    if (frameStamp != 0 && frameStamp == m_lastCaptureFrame) {
        return false;
    }
    // 「作り直す」と決めたときの記録更新 (今の状態・時刻・フレームを覚え、強制フラグを下ろす)。
    auto consume = [&] {
        m_lastSignature = current;
        m_hasSignature = true;
        m_forceDirty = false;
        m_lastBakeTime = currentTimeSeconds;
        m_lastCaptureFrame = frameStamp;
        return true;
    };
    // 強制 dirty (初回 / MarkDirty / 解像度変更) は間引かず即座にベイクする。
    if (m_forceDirty || !m_hasSignature) {
        return consume();
    }

    // last frame でなく last "baked" signature と比較する。微小変化の累積を取りこぼさず、ゆっくりした太陽移動でも閾値超過時点で必ず焼き直せる。
    // 太陽方向は角度閾値、大気パラメータは eps 比較で変化を判定する。
    // cos(約1.5°): これ以上動いたら再ベイク対象
    constexpr float kSunAngleCosThreshold = 0.99966f;
    // 変化とみなす閾値と、再ベイクの最低間隔。kParamEps はパラメーター比較の許容誤差。
    // 雲は動きが遅く見た目の変化も小さいため、空より長い 0.5 秒 (2 Hz) 間隔にしている。kCloudCaptureMove は雲を撮り直す撮影位置の移動距離。
    constexpr float kParamEps             = 1.0e-4f;
    // 秒: 時間帯アニメ中の最大ベイク頻度 (約30Hz)
    constexpr float kMinRebakeInterval    = 0.033f;
    constexpr float kCloudRebakeInterval = 0.5f;
    constexpr float kCloudCaptureMove = 50.0f;

    // A/B 計測でプロセス起動時に 0 を指定すると、再生中も雲設定の変更を即時反映する。
    static const bool throttleCloudAnimation = [] {
#if defined(_MSC_VER)
        char* value = nullptr;
        size_t size = 0;
        const auto result = _dupenv_s(&value, &size, "FBZZ_IBL_THROTTLE_CLOUD_ANIMATION");
        const bool enabled = result != 0 || !value || std::string_view{value} != "0";
        std::free(value);
        return enabled;
#else
        const char* value = std::getenv("FBZZ_IBL_THROTTLE_CLOUD_ANIMATION");
        return !value || std::string_view{value} != "0";
#endif
    }();
    // 雲の設定が動いているとき、間引き (kCloudRebakeInterval) を適用するか。
    const bool throttleCloudSettings = animateCloudSettings && throttleCloudAnimation;
    const bool cloudSettingsChanged = !m_lastSignature.CloudApproxEquals(current, kParamEps);
    // 雲の有効切り替えと Edit の設定変更は間引かない。
    if (m_lastSignature.cloudEnabled != current.cloudEnabled || (!throttleCloudSettings && cloudSettingsChanged)) {
        return consume();
    }

    // 空の変化を調べる。太陽方向は、2 つのベクトルの内積 (= 角度の cos) が閾値を下回ったら一定角度以上動いたと判断する。
    const float sunCos  = math::Vector3::Dot(m_lastSignature.sunDirection, current.sunDirection);
    const bool atmosphereChanged = (sunCos < kSunAngleCosThreshold)
                                || !m_lastSignature.AtmosphereApproxEquals(current, kParamEps);
    // 雲が風で流れている、または天候が変化している間は、設定が変わっていなくても見た目が変わるので時刻の変化を見る。
    const bool cloudMoving = current.cloudEnabled
        && (std::fabs(current.cloud.cloudWind.y) > kParamEps || std::fabs(current.cloud.cloudWeather.w) > kParamEps);
    const bool cloudTimeChanged = cloudMoving
        && std::fabs(current.cloud.cloudNoise.z - m_lastSignature.cloud.cloudNoise.z) > kParamEps;
    // 雲は撮影位置が大きく動くと見え方が変わるので、閾値を超えて動いたかを距離の 2 乗で判定する (平方根の計算を避ける)。
    const math::Vector3 captureMove = current.capturePosition - m_lastSignature.capturePosition;
    const bool cloudPositionChanged = current.cloudEnabled
        && math::Vector3::Dot(captureMove, captureMove) >= kCloudCaptureMove * kCloudCaptureMove;
    // どれも変わっていなければ、前回作った環境光をそのまま使う。
    const bool skySettingsChanged = atmosphereChanged || cloudSettingsChanged;
    if (!skySettingsChanged && !cloudTimeChanged && !cloudPositionChanged)
        // 空が実質変わっていない → キャッシュ済み IBL を再利用
        return false;

    // 変化はあるが、連続変化 (時間帯アニメ) を毎フレーム焼き直さないよう最低間隔で間引く。
    // 間隔未達なら signature を更新せずに変化を保持し、次の機会にまとめて焼き直す。
    const float interval = skySettingsChanged ? kMinRebakeInterval : kCloudRebakeInterval;
    if (currentTimeSeconds - m_lastBakeTime < interval) {
        return false;
    }

    // 最低間隔を過ぎていれば、作り直しを実行すると決めて状態を記録する。
    return consume();
}

} // namespace fbzz::renderer
