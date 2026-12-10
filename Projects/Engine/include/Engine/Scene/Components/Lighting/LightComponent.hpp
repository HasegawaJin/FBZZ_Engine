/// @file    LightComponent.hpp
/// @brief   ライトの発光設定を持つコンポーネント (方向と位置は Transform から取る)
/// @author  Hasegawa Jin
/// @date    2025-06-12
#pragma once
#include <Graphics/Frame/RenderData/Effects/ParticleCurve.hpp>
#include <Engine/Reflection/FieldSpec.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <span>
#include <string>

namespace fbzz::scene {

/// @brief 光源のコンポーネント。種類・色・強さ・影・明滅の設定を持つ。
struct LightComponent {
    enum class Type { Directional, Point, Spot, Area, Sphere, Tube };
    enum class ShadowMode : std::uint8_t { REALTIME, AUTO_BAKE, CACHED_FAR_CASCADE, STENCIL_VOLUME, CACHED_STATIC };

    Type          type      = Type::Directional; ///< 光源の種類。
    math::Vector3 color     = { 1.0f, 1.0f, 1.0f }; ///< 光の色 (線形 RGB)。
    /// @note 色を色温度から作る。true のとき color は無視され、colorTemperature が正本になる。
    /// @note 温度で決めた色を Inspector の color 欄へ焼き戻すと温度を動かすたびに
    /// @note オーサリング値が失われるため、どちらが正本かをフラグで分離する。
    bool          useColorTemperature = false;
    /// @note 色温度 [K]。1900=ろうそく, 2700=白熱電球, 4000=白色蛍光灯,
    /// @note 5500=昼光, 6500=D65, 7500=曇天, 10000=晴天の日陰。
    float         colorTemperature    = 6500.0f;
    /// @note intensity の単位 (Lighting.hlsli の LIGHT_UNIT_SCALE を参照)。
    /// @note タイプで意味が違い、同じ数値を入れ替えても同じ明るさにならない。Directional は
    /// @note 放射照度そのまま。Point/Spot/Sphere/Tube は 1m 地点の明るさで 1/d² 減衰
    /// @note (LightAttenuation)。Area は面の輝度で形態係数のみが減衰を担い 1/d² は掛からず、
    /// @note Point の 10〜30 に対し 100〜200 が目安になる (タイプを変えたら数値も入れ直す)。
    /// @note 既定 3.0 は空由来 IBL 環境光 (albedo×1.5 相当) を明確に上回る Directional 基準値。
    float         intensity = 3.0f;
    float         range     = 10.0f; ///< Directional 以外。Area では打ち切り距離のみ
    float         innerCone = 15.0f; ///< Spot のみ (degrees)
    float         outerCone = 30.0f; ///< Spot のみ (degrees)
    bool          enabled   = true; ///< このライトを使うか。

    /// @name 発光体の大きさ
    /// @{
    /// @note 点ではなく大きさを持つ光源として扱う半径 [m]。0 で厳密な点光源。
    /// @note Sphere : この半径の球
    /// @note Tube   : この半径 × sourceLength の長さを持つカプセル
    /// @note Point / Spot : 影のにじみ幅とハイライトの広がりだけに効く (形状は点のまま)
    /// @note 現実の光源は必ず大きさを持ち、それが半影の幅とハイライトの大きさを決める。
    float         sourceRadius = 0.0f;
    float         sourceLength = 1.0f; ///< Tube の長さ [m]。両端に半球が付くカプセルとして扱う。
    /// @}

    /// @name 面光源 (Type::Area)
    /// @{
    /// @note 面の向きは Transform::Forward()、面内の軸は Right() / Up() を使う。
    /// @note Inspector には「窓の幅 2m」のように全寸法で入れたい。半分にするのは
    /// @note GPU へ渡す直前で行う。
    float         areaWidth  = 1.0f;    ///< @note [m]
    float         areaHeight = 1.0f;    ///< @note [m]
    bool          areaTwoSided = false; ///< 面の裏側を照らさない。板の裏に光が回り込むのを防ぐ。
    /// @}

    /// @name 影
    /// @{
    /// @note Directional はカスケードシャドウ (CSM)、それ以外は専用アトラス (4x4 = 16 タイル)。
    /// @note タイル消費: Spot/Area は 1 枚 (Area は法線方向 75 度の錐台)、Point/Sphere/Tube は
    /// @note キューブ 6 面で 6 枚 (上限は ShadowSettings::maxShadowedPointLights)。割り当ては
    /// @note カメラに近い順で、あふれたライトは黙って影を落とさなくなる。sourceRadius は
    /// @note 深度ではなく半影の広さとして効く。
    bool  castShadows    = true; ///< false のとき影を無効化 (shadowStrength=0 と等価)
    ShadowMode shadowMode = ShadowMode::REALTIME; ///< 影の更新方法。
    math::Vector3 shadowBakeDayDirection{}; ///< ワールド空間の光線方向。ゼロの場合は Sequence またはライトの初期姿勢から解決する。
    math::Vector3 shadowBakeEveningDirection{}; ///< 夕方の影を焼くときのワールド空間の光線方向。ゼロなら昼の方向を使う。
    float shadowBias     = 1.0f; ///< 基本バイアスへのスケール係数 (大きいほど Peter Panning が出やすい)
    float shadowStrength = 1.0f; ///< 影の濃さ: 0=影なし, 1=完全な影
    /// @note Directional はカメラ前方の最大距離 [m]。局所ライトは照射範囲の外側で影を描く距離の個別上限 [m]。
    float shadowDistance = 0.0f; ///< 0 は描画設定の距離を使う。
    /// @note Directional 以外の透視投影 near 面 [m]。
    /// @note near が小さいほど深度分解能が near 側へ寄り遠い側でアクネが出る。大きくすると
    /// @note 手前の caster が near で切り取られ影が抜ける。壁・天井埋め込みだと既定では
    /// @note 詰められないケースがあるため露出する。
    float shadowNearPlane = 0.1f;
    /// @}

    /// @name Cookie (投影テクスチャ)
    /// @{
    /// @note Spot のみ。ライトの円錐へ被せる白黒/カラーのマスクで、木漏れ日・窓枠・
    /// @note ロゴのゴボを作る。空文字で無効。
    /// @note Point / Directional は未対応 (前者はキューブマップ、後者はワールド空間の
    /// @note タイリングという別の仕組みが要る)。
    std::string cookiePath;
    /// @note Cookie の見かけの回転 [degrees]。ライト自身を回すと影の向きまで変わってしまうため、
    /// @note 模様だけを回す軸を別に持つ。
    float cookieRotation = 0.0f;
    /// @}

    /// @name 明滅 (Flicker)
    /// @{
    /// @note たいまつのゆらぎ・破断面の放電・目の脈動。既定は Off で、既存シーンの絵は変わらない。
    /// @note 駆動は LightFlickerSystem。intensity を «オーサリング値 × 倍率» で毎フレーム
    /// @note 書き換え、Play を抜けるとオーサリング値へ戻す (保存へ焼き付かない)。
    /// @warning 同じ GameObject に VFXLightEnvelope を付けないこと。どちらも intensity を
    /// @note «捕まえて掛け直す» 作りなので、片方が書いた値をもう片方が基準として掴む。
    enum class FlickerMode : std::uint8_t {
        Off = 0,   ///< @note 無効
        Sine,      ///< @note 正弦。呼吸するような滑らかな脈動
        Noise,     ///< @note value noise。たいまつ・不安定な蛍光灯
        Curve,     ///< @note flickerCurve を 1 周期として繰り返す。作り込んだ放電の形
    };
    FlickerMode flickerMode = FlickerMode::Off; ///< 明滅の方式。
    /// @note 倍率の振れ幅。倍率 = 1 - flickerAmplitude * (1 - wave)、wave は [0, 1]。
    /// @note 0 で «常に 1 倍» = 無効、1 で消灯まで振れる。
    /// @note 上へ振ると白飛びの閾値を越えた瞬間から Bloom が別物になり、オーサリングした
    /// @note intensity がピークを表さなくなるため、減る側だけを作る。
    float    flickerAmplitude = 0.0f;
    float    flickerFrequency = 6.0f; ///< [Hz]。Curve では 1 周の速さ
    float    flickerNoise     = 0.0f; ///< Sine / Curve の上へ混ぜるノイズの量 [0, 1]。1 で完全にノイズ。
    float    flickerPhase     = 0.0f; ///< 位相オフセット [0, 1)。同じ設定のライトを並べたときに揃って光らないようずらす。
    std::uint32_t flickerSeed = 0; ///< ノイズ列の種。同じ seed と同じ位相なら、いつ何回走らせても同じ揺れになる。
    /// @note Curve モードの波形。横軸は 1 周期の正規化時間、縦軸は倍率 [0, 1] 想定。
    renderer::ParticleCurve flickerCurve{
        {{ {0.0f, 1.0f}, {0.5f, 0.25f}, {1.0f, 1.0f}, {1.0f, 1.0f},
           {1.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 1.0f} }},
        3, renderer::ParticleCurveInterpolation::Smooth };
    /// @}

    /// @name 明滅のランタイム状態 (シリアライズしない)
    /// @{
    /// @note 適用は intensity の «書き換え» なので元の値をどこかが覚えている必要がある。
    /// @note System 側の別テーブルで持つと GameObject の破棄と寿命が合わず、使い回した
    /// @note ID で前の値が蘇るためコンポーネント側に持つ。
    float flickerBaseIntensity = 0.0f;
    float flickerTime          = 0.0f; ///< 明滅の経過時間 [s]。
    bool  flickerCaptured      = false; ///< 明滅の基準の強さを取得済みか。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Light"; }
    /// @brief 光源の種類から決めた Inspector の表示条件。
    struct KindFlags {
        bool isDirectional = false; ///< 平行光源か。
        bool isSpot = false; ///< スポットか。
        bool isArea = false; ///< 矩形の面光源か。
        bool isTube = false; ///< チューブか。
        bool isCube = false; ///< キューブの影を使う種類 (点・球・チューブ) か。
    };

    /// @brief 今の type から表示条件を作る。
    /// @return 種類ごとの表示条件。
    KindFlags MakeKindFlags() const
    {
        KindFlags flags;
        flags.isDirectional = type == Type::Directional;
        flags.isSpot = type == Type::Spot;
        flags.isArea = type == Type::Area;
        flags.isTube = type == Type::Tube;
        flags.isCube = type == Type::Point || type == Type::Sphere || flags.isTube;
        return flags;
    }

    /// @brief 色・強さ・発光体の大きさ・範囲・円錐・面光源の寸法を登録する。
    /// @param[in,out] r 項目を登録する Reflector。
    /// @param[in] flags 種類から決めた表示条件。
    void ReflectColorAndSource(IReflector& r, const KindFlags& flags)
    {
        const bool isDirectional = flags.isDirectional;
        const bool isSpot = flags.isSpot;
        const bool isArea = flags.isArea;
        const bool isTube = flags.isTube;
        SpecField(r, "color", color, FieldSpec{}.Label("Color").AsColor().VisibleIf(!useColorTemperature));
        SpecField(r, "useColorTemperature", useColorTemperature, FieldSpec{}.Label("Use Color Temperature"));
        SpecField(r, "colorTemperature", colorTemperature,
            FieldSpec{}.Label("Temperature").Step(25.0f).Range(1000.0f, 15000.0f).Decimals(0).Unit(" K")
                .VisibleIf(useColorTemperature));
        // Area は上限 200 では足りない。単位が「面の輝度」で、小さなパネルほど大きな値が要るため (intensity の説明を参照)。
        SpecField(r, "intensity", intensity,
            FieldSpec{}.Label("Intensity").Step(isArea ? 1.0f : 0.05f).Range(0.0f, isArea ? 2000.0f : 200.0f));
        // 発光体の大きさ。Area は幅と高さがその役割なので出さない。
        SpecField(r, "sourceRadius", sourceRadius,
            FieldSpec{}.Label("Source Radius").Step(0.005f).Range(0.0f, 10.0f).Decimals(3).Unit(" m")
                .VisibleIf(!isDirectional && !isArea));
        SpecField(r, "sourceLength", sourceLength,
            FieldSpec{}.Label("Source Length").Step(0.05f).Range(0.0f, 50.0f).Decimals(2).Unit(" m")
                .VisibleIf(isTube));
        SpecField(r, "range", range,
            FieldSpec{}.Label("Range").Step(0.1f).Range(0.0f, 500.0f).VisibleIf(!isDirectional));
        SpecField(r, "innerCone", innerCone,
            FieldSpec{}.Label("Inner Cone").Step(0.5f).Range(0.0f, 89.0f).VisibleIf(isSpot));
        SpecField(r, "outerCone", outerCone,
            FieldSpec{}.Label("Outer Cone").Step(0.5f).Range(0.0f, 89.0f).VisibleIf(isSpot));
        SpecField(r, "areaWidth", areaWidth,
            FieldSpec{}.Label("Width").Step(0.05f).Range(0.01f, 100.0f).Decimals(2).Unit(" m").VisibleIf(isArea));
        SpecField(r, "areaHeight", areaHeight,
            FieldSpec{}.Label("Height").Step(0.05f).Range(0.01f, 100.0f).Decimals(2).Unit(" m").VisibleIf(isArea));
        SpecField(r, "areaTwoSided", areaTwoSided, FieldSpec{}.Label("Two Sided").VisibleIf(isArea));
        if (isArea) {
            r.Remark("The surface faces along the Transform's Forward. The back of the panel is lit with Two Sided");
        }
    }

    /// @brief 影の節 (影の有無・モード・バイアス・強さ・距離・注記) を登録する。
    /// @param[in,out] r 項目を登録する Reflector。
    /// @param[in] flags 種類から決めた表示条件。
    void ReflectShadow(IReflector& r, const KindFlags& flags)
    {
        const bool isDirectional = flags.isDirectional;
        const bool isArea = flags.isArea;
        const bool isTube = flags.isTube;
        const bool isCube = flags.isCube;
        r.Section("Shadow");
        SpecField(r, "castShadows", castShadows, FieldSpec{}.Label("Cast Shadows"));
        const bool shadowed = castShadows;
        {
            static constexpr const char* kShadowModes[]{"Realtime", "Auto Bake", "Cached Far Cascade", "Stencil Volume", "Cached Static"};
            int mode = static_cast<int>(shadowMode);
            r.BeginField("shadowMode", "Shadow Mode");
            r.Enum("Shadow Mode", mode, kShadowModes);
            r.EndField();
            shadowMode = mode >= 0 && mode <= static_cast<int>(ShadowMode::CACHED_STATIC)
                ? static_cast<ShadowMode>(mode) : ShadowMode::REALTIME;
        }
        r.Field("shadowBakeDayDirection", shadowBakeDayDirection);
        r.Field("shadowBakeEveningDirection", shadowBakeEveningDirection);
        SpecField(r, "shadowBias", shadowBias,
            FieldSpec{}.Label("Shadow Bias").Step(0.05f).Range(0.1f, 10.0f).VisibleIf(shadowed));
        SpecField(r, "shadowStrength", shadowStrength,
            FieldSpec{}.Label("Shadow Strength").Step(0.01f).Range(0.0f, 1.0f).VisibleIf(shadowed));
        // 0 以下は描画設定の距離を使うので、数字ではなく文字で見せる (数値の変換指定を含まない書式は許される)。
        SpecField(r, "shadowDistance", shadowDistance,
            FieldSpec{}.Label("Shadow Distance Override").Step(5.0f).Range(0.0f, 2000.0f)
                .Format(shadowDistance <= 0.0f ? "Render Settings" : "%.1f m")
                .Tip("Maximum shadow distance ahead of the camera [m]. A positive value takes precedence over the render settings.\n"
                     "At 0, the Shadow Distance of the render settings is used.")
                .VisibleIf(shadowed && isDirectional));
        SpecField(r, "shadowNearPlane", shadowNearPlane,
            FieldSpec{}.Label("Shadow Near Plane").Step(0.01f).Range(0.01f, 10.0f).Decimals(2).Unit(" m")
                .VisibleIf(shadowed && !isDirectional));
        if (shadowed && !isDirectional) {
            // タイルの取り合いは «置いたのに影が出ない» の唯一の原因なので、この型が何枚使うかをその場で出す。
            r.Remark(isCube ? "The atlas has 16 tiles. This type is omnidirectional, so a cube uses 6 faces = 6 tiles"
                            : "The atlas has 16 tiles. This type uses 1 tile");
            r.Remark("Assigned in order of closeness to the camera. Lights that overflow cast no shadows");
            if (isArea) {
                r.Remark("Area covers only 75 degrees around the normal. No shadow appears directly sideways");
            }
            if (isTube) {
                r.Remark("The tube length does not affect the shadow shape (baked from the center). The blur width is Source Radius");
            }
        }
    }

    /// @brief Spot だけのクッキー (投影テクスチャ) の項目を登録する。
    /// @param[in,out] r 項目を登録する Reflector。
    /// @param[in] flags 種類から決めた表示条件。
    void ReflectCookie(IReflector& r, const KindFlags& flags)
    {
        const bool isSpot = flags.isSpot;
        // Cookie は Spot だけ。節の見出しも Spot のときだけ出す (見出しは保存に影響しない)。
        if (isSpot) {
            r.Section("Cookie");
        }
        SpecField(r, "cookiePath", cookiePath,
            FieldSpec{}.Label("Cookie").Files(".png,.jpg,.dds,.tga").VisibleIf(isSpot));
        SpecField(r, "cookieRotation", cookieRotation,
            FieldSpec{}.Label("Cookie Rotation").Step(1.0f).Range(-180.0f, 180.0f).Decimals(0).Unit(" deg")
                .VisibleIf(isSpot && !cookiePath.empty()));
    }

    /// @brief 明滅の節 (種類・振幅・周波数・ノイズ・位相・シード・カーブ) を登録する。
    /// @param[in,out] r 項目を登録する Reflector。
    void ReflectFlicker(IReflector& r)
    {
        // 明滅。既定は Off なので、既存のライトでは «Flicker» の行 1 本しか増えない。
        // «Play 中だけ» と書き添えるのは、駆動する LightFlickerSystem が intensity という保存されるフィールドを書き換えるため、編集中は動かさないため。
        // 注記が無いと «設定したのに Scene ビューが揺れない = 壊れている» と読める。
        r.Section("Flicker");
        static constexpr const char* kFlickerModeNames[]{ "Off", "Sine", "Noise", "Curve" };
        SpecEnum(r, "flickerMode", flickerMode, std::span<const char* const>(kFlickerModeNames),
            FieldSpec{}.Label("Flicker Mode")
                .Tip("Off   : Disabled (default). intensity is used as is\n"
                     "Sine  : Smooth pulsing. A breathing light, a boss's eye\n"
                     "Noise : Irregular flicker. Torches, a broken fluorescent lamp\n"
                     "Curve : Repeats the curve below as one cycle. A crafted shape such as an electrical discharge"));
        const bool flickering = flickerMode != FlickerMode::Off;
        if (!flickering) {
            r.Remark("intensity does not flicker");
        }
        SpecField(r, "flickerAmplitude", flickerAmplitude,
            FieldSpec{}.Label("Flicker Amplitude").Gauge(0.0f, 1.0f).VisibleIf(flickering)
                .Tip("Depth of the flicker. Multiplier = 1 - Amplitude * (1 - waveform).\n"
                     "0 disables it (always 1x); 1 drops all the way to off.\n"
                     "The authored Intensity is treated as the 'peak' and never swings above it."));
        SpecField(r, "flickerFrequency", flickerFrequency,
            FieldSpec{}.Label("Flicker Frequency").Step(0.05f).Range(0.0f, 60.0f).Decimals(2).Unit(" Hz")
                .VisibleIf(flickering)
                .Tip("Cycles per second. In Curve mode, the speed of one pass of the curve."));
        SpecField(r, "flickerNoise", flickerNoise,
            FieldSpec{}.Label("Flicker Noise").Gauge(0.0f, 1.0f)
                .VisibleIf(flickering && flickerMode != FlickerMode::Noise)
                .Tip("Amount of noise mixed into the waveform. 0 is a pure waveform, 1 is pure noise.\n"
                     "Use it to add 'instability' to a clean pulse."));
        SpecField(r, "flickerPhase", flickerPhase,
            FieldSpec{}.Label("Flicker Phase").Gauge(0.0f, 1.0f).VisibleIf(flickering)
                .Tip("Phase offset. Staggers lights with identical settings so they do not glow in unison."));
        {
            // IReflector は uint32_t 非対応のため int 経由で往復させる。
            int seed = static_cast<int>(flickerSeed);
            SpecField(r, "flickerSeed", seed,
                FieldSpec{}.Label("Flicker Seed").Step(1.0f).Range(0.0f, 65535.0f).VisibleIf(flickering)
                    .Tip("Seed of the noise sequence. The same Seed and the same Phase give the same flicker on every run.\n"
                         "Change it only when you want a flicker 'different from' the neighboring torch."));
            flickerSeed = static_cast<std::uint32_t>(seed < 0 ? 0 : seed);
        }
        // 縦軸は倍率。1 を超えると増幅になるので、上限は 2 まで取る (Range の上限がカーブの縦軸になる)。
        SpecField(r, "flickerCurve", flickerCurve,
            FieldSpec{}.Label("Flicker Curve").Range(0.0f, 2.0f).VisibleIf(flickerMode == FlickerMode::Curve));
        if (flickering) {
            r.Remark("Flickers only during Play (the saved value stays at Intensity)");
        }
    
    }

    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        // 画面の並び (節・補足・種類ごとの表示条件と範囲) は Inspector が宣言から描く。保存キーと呼び出し順は変えない。
        // 画面の順が宣言順と違う行 (Color・Source Radius / Length・Shadow Bias・Shadow Mode) は、Inspector が selfDrawnKeys で飛ばして
        // 手書きの部品の隣へ置く (InspectorLighting.cpp)。
        static constexpr const char* kTypeNames[]{ "Directional", "Point", "Spot", "Area (Rect)", "Sphere", "Tube" };
        SpecEnum(r, "type", type, std::span<const char* const>(kTypeNames), FieldSpec{}.Label("Type"));
        // 以降の表示条件は、上のコンボが今のフレームで書き換えた値を読む。
        const KindFlags flags = MakeKindFlags();
        r.Field("enabled", enabled);
        ReflectColorAndSource(r, flags);
        ReflectShadow(r, flags);
        ReflectCookie(r, flags);
        ReflectFlicker(r);
    }
    /// @note Directional / Spot / Area の方向 → Transform::Forward()
    /// @note Point / Spot / Area の位置      → Transform::position
    /// @note Area の面内軸                   → Transform::Right() / Up()
    /// @}
};

}
