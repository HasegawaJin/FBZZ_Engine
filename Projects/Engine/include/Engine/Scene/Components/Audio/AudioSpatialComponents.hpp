/// @file    AudioSpatialComponents.hpp
/// @brief   Reverb Zone、遮蔽、Mixer Sendの空間Audio制御Component。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#pragma once

#include <Engine/Reflection/References/EntityRef.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <string>

namespace fbzz::scene {

/// @brief 受聴点がこの範囲にいるとき、距離に応じてリバーブを掛ける領域。
struct AudioReverbZoneComponent {
    bool enabled = true; ///< false なら領域として扱わない。
    float innerRadius = 2.0f; ///< この半径 [m] 以内ではリバーブが最大 (wetLevel) になる。
    float outerRadius = 10.0f; ///< この半径 [m] 以遠ではリバーブが掛からない。inner との間は線形に弱める。
    float wetLevel = 0.5f; ///< 領域内でのリバーブ量の最大値 (0..1)。
    float decayTime = 1.5f; ///< リバーブの減衰時間 [s]。
    float highFrequencyRatio = 0.7f; ///< 高域の減衰割合 (0..1)。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Audio Reverb Zone"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("innerRadius", innerRadius);
        r.Field("outerRadius", outerRadius);
        r.FloatRange("wetLevel", wetLevel, 0.0f, 1.0f);
        r.Field("decayTime", decayTime);
        r.FloatRange("highFrequencyRatio", highFrequencyRatio, 0.0f, 1.0f);
    }
};

/// @brief 音源と受聴点の間の遮蔽物を調べ、音量と音色を下げる。
struct AudioOcclusionComponent {
    bool enabled = true; ///< false なら遮蔽を判定しない。
    int obstacleLayerMask = -1; ///< 遮蔽物として扱うレイヤーのマスク。-1 は全レイヤー。
    float volumeAttenuation = 0.45f; ///< 完全に遮蔽されたときに下げる音量の割合 (0..1)。
    float lowPass = 0.35f; ///< 完全に遮蔽されたときに low-pass を絞る割合 (0..1)。
    float updateInterval = 0.1f; ///< レイキャストの間隔 (秒)。毎フレーム撃つ必要はない。
    /// @note 遮蔽の有無が切り替わったあと、実際の効きがそこへ届くまでの秒数。
    /// @note レイキャストの結果は 0/1 の二値なので、そのまま当てると物陰を横切るたびに音が跳ぶ。
    float transitionTime = 0.15f;
    float currentOcclusion = 0.0f; ///< 現在の遮蔽の効き (0..1)。m_targetOcclusion へ transitionTime で近づく。
    float m_targetOcclusion = 0.0f; ///< レイキャストが最後に返した二値。currentOcclusion はここへ向かって動く。
    float updateTimer = 0.0f; ///< 次のレイキャストまでの経過時間 [s]。非永続。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Audio Occlusion"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("obstacleLayerMask", obstacleLayerMask);
        r.FloatRange("volumeAttenuation", volumeAttenuation, 0.0f, 1.0f);
        r.FloatRange("lowPass", lowPass, 0.0f, 1.0f);
        r.Field("updateInterval", updateInterval);
        r.BeginField("transitionTime", "transitionTime");
        r.FloatRange("transitionTime", transitionTime, 0.0f, 1.0f);
        r.Tooltip("Seconds over which occlusion changes are smoothed (0 = instant)");
        r.EndField();
        r.Readonly("currentOcclusion", currentOcclusion);
    }
};

/// @brief 音源の信号を補助バスへも送る。
struct AudioMixerSendComponent {
    bool enabled = true; ///< false なら送信しない。
    std::string busName = "Master"; ///< 主出力とは別の補助バス。未知の名前は送信しない。
    float sendLevel = 1.0f; ///< 音源の音量・距離減衰・フェード適用後の信号に掛ける。主出力の音量は変えない。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Audio Mixer Send"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.BeginField("busName", "busName");
        r.SetFieldHint(IReflector::FieldHint::AudioBus);
        r.Field("busName", busName);
        r.EndField();
        r.FloatRange("sendLevel", sendLevel, 0.0f, 1.0f);
    }
};

}
