/// @file    VolumetricCloudComponent.hpp
/// @brief   レイマーチ雲の描画パラメータを Scene に保持する Component。
/// @author  Hasegawa Jin
/// @date    2026-07-01
///
/// @note 雲は Scene ごとに高さ・厚み・密度が大きく変わる環境要素のため、RenderSettings ではなく
/// @note Component として保存し Inspector / SceneSerializer から調整できるようにする。
#pragma once

#include <Engine/Reflection/FieldSpec.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>

namespace fbzz::scene {

/// @note VolumetricCloudComponent — 画面空間レイマーチで描く大域的な雲レイヤー。
struct VolumetricCloudComponent {
    bool enabled = true; ///< 雲を描くか。

    /// @name 雲層
    /// @{
    float bottomHeight = 650.0f; ///< 雲底高度 [world unit]
    float thickness    = 420.0f; ///< 雲層の厚み [world unit]
    float coverage     = 0.58f; ///< 雲量 [0,1]
    float density      = 0.72f; ///< 密度スケール
    /// @}

    /// @name 形状
    /// @{
    /// @note すべて「ワールド単位の大きさ [m]」で持つ。シェーダーへ渡すときに逆数へ変換する。
    /// @note noise UV のスケール (0.0009 等) ではなくメートルで持つのは、値と雲の見た目の大きさを直接結びつけるため。
    /// @note cloudSize は Shape ボリューム (タイラブルな 3D テクスチャ) の周期そのもの。
    /// @note 小さくすると雲は細かくなるが視界内の繰り返しが目立つ。
    float cloudSize   = 1100.0f; ///< 雲塊 1 周期の大きさ [m]
    float detailSize  = 220.0f; ///< 縁を侵食する細部ノイズの大きさ [m]
    float detailStrength = 0.35f; ///< detail による縁の侵食量。上げるとちぎれた綿状になる。
    /// @note 雲量の大域的なムラ。cloudSize より 1 桁大きくすることで、
    /// @note Shape ボリュームのタイリング (同じ雲が格子状に並ぶ) を視覚的に解く。
    float weatherSize   = 8500.0f; ///< 晴れ間と厚い塊が入れ替わる周期 [m]
    float weatherAmount = 0.85f; ///< 0 = 一様な雲量 (旧挙動), 1 = 晴れ間と厚い塊の差が最大
    float bottomSoftness = 0.18f; ///< 雲底の丸み [0,0.9]
    float topSoftness    = 0.45f; ///< 雲頂の散り方 [0,0.9]
    float evolutionSpeed = 2.0f; ///< 流れとは別に形そのものが変化する速さ
    /// @}

    /// @name 風
    /// @{
    /// @note シーンの環境流 (SceneEnvironment) が有効なときは windResponse だけが効き、
    /// @note 向きと速さは環境流から来る。無効なときだけこの 2 つが雲固有の風になる。
    float windSpeed    = 18.0f; ///< 雲の流速 [m/s]
    math::Vector2 windDirection = { 1.0f, 0.25f }; ///< 雲が流れる水平の向き (ワールド XZ)。環境流が無効なときだけ使う。
    /// @note 環境流にどれだけ乗るか [0,1]。1 で環境流の速さそのまま、0 で雲が止まる。
    /// @note 倍率ではなく «乗り具合»。雲は高いところに居るので、地表の風と同じ速さで
    /// @note 流れる必然は無い ─ そこを 1 本の数字で決められるようにする。
    float windResponse = 1.0f;
    /// @}

    /// @name ライティング
    /// @{
    float lightAbsorption = 1.35f; ///< 雲内部の減衰。大きいほど暗い雲になる。
    float extinction      = 0.03f; ///< 密度 → 消散係数のスケール。上げるほど不透明で締まった雲。
    float sunIntensity    = 1.5f; ///< 太陽散乱の倍率。雲が暗くて見えないときはここを上げる。
    float ambientStrength = 0.45f; ///< 影側の明度 (空からの間接光)
    float ambientGradient = 0.35f; ///< 雲底に届く間接光の割合。0 で底が真っ黒になる。
    float silverLining    = 0.42f; ///< 太陽方向の縁取り強度
    float multiScatter    = 0.5f; ///< 多重散乱オクターブの寄与 [0,1]。0 で単散乱のみ (内部が暗い)
    float powderStrength  = 0.7f; ///< Beer-Powder。太陽側の縁を暗く落として立体感を出す
    float anisotropy      = 0.35f; ///< 位相関数の前方散乱の鋭さ [0,0.95]
    math::Vector3 albedo      = { 1.0f, 0.96f, 0.88f }; ///< 雲そのものの色
    math::Vector3 sunTint     = { 1.0f, 1.0f, 1.0f }; ///< 太陽に照らされた側へ掛ける色
    math::Vector3 ambientTint = { 1.0f, 1.0f, 1.0f }; ///< 影側 (空からの間接光) へ掛ける色

    /// @note 体積光 (ゴッドレイ) をこの雲で遮る強さ [0,1]。0 で雲の切れ間の光芒を出さない。
    /// @note シャドウマップに雲は入らないため、雲間の光線は体積光パスが密度場を直接引いて作る。
    /// @note 負荷が乗るためシーン単位で切れるようにする。
    float lightShaftStrength = 1.0f;
    /// @}

    /// @name 描画範囲
    /// @{
    /// @note カメラからこの距離までは雲を出さず、そこから fadeDistance かけて濃くしていく。
    /// @note 雲層の高さまでカメラを上げると視線が雲の内部から始まり、1 ステップ目で透過率が
    /// @note 飽和して画面が真っ白になる。手前を抜くことで内部を通り抜けられる。
    float minDistance  = 0.0f;
    float fadeDistance = 250.0f; ///< 手前から雲を濃くしていく距離の幅 [m]。
    /// @note 水平線ぎわのフェード幅。maxDistance に対する割合 [0,1]。0 で無効。
    /// @note 視線を水平へ倒すと雲層に入る距離が伸び、maxDistance を越えた瞬間に雲が消え、
    /// @note 地平線に沿って硬い切れ目が出るため。
    float horizonFade  = 0.25f;
    float maxDistance  = 6000.0f; ///< 雲を描く最大距離 [m]。
    /// @}

    /// @name 品質 / 負荷
    /// @{
    int   stepCount      = 48; ///< 視線レイマーチのステップ数
    int   lightStepCount = 4; ///< 太陽方向ライトマーチ (セルフシャドウ) のステップ数
    bool  halfResolution = false; ///< 半解像度でレイマーチしてから拡大合成する。描画ピクセルが 1/4 になる代わりに輪郭が甘くなる。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Volumetric Cloud"; }

    /// @brief 形状の節 (雲塊・天候・細部・形の変化) を登録する。
    /// @param[in,out] r 項目を登録する Reflector。
    void ReflectShape(IReflector& r)
    {
        r.Section("Shape");
        // world-to-noise の逆数をワールド寸法 [m] として編集する。
        SpecField(r, "cloudSize", cloudSize,
            FieldSpec{}.Label("Cloud Size").Step(5.0f).Range(50.0f, 100000.0f).Decimals(0).Unit(" m")
                .Tip("Size of one cycle of the cloud mass. Larger values give grander clouds.\n"
                     "The Shape noise is a tileable 3D texture,\n"
                     "so the exact same cloud repeats at this distance. Smaller values\n"
                     "make clouds finer, but the repetition becomes noticeable within view."));
        SpecField(r, "weatherSize", weatherSize,
            FieldSpec{}.Label("Weather Size").Step(25.0f).Range(100.0f, 1000000.0f).Decimals(0).Unit(" m")
                .Tip("Cycle at which clear gaps and thick masses swap. Set it to 5 to 10 times Cloud Size.\n"
                     "Offsetting it enough from the Shape tile cycle visually breaks up\n"
                     "the repetition in which the same clouds appear in a grid."));
        SpecField(r, "weatherAmount", weatherAmount,
            FieldSpec{}.Label("Weather Amount").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("Strength of the coverage variation. At 0 the whole sky has the same coverage (old behavior),\n"
                     "so the tiling is plainly visible. Raising it increases the difference between\n"
                     "clear gaps and thick masses."));
        SpecField(r, "detailSize", detailSize,
            FieldSpec{}.Label("Detail Size").Step(1.0f).Range(1.0f, cloudSize).Decimals(0).Unit(" m")
                .Tip("Size of the detail noise that erodes cloud edges. Make it smaller than Cloud Size."));
        SpecField(r, "detailStrength", detailStrength,
            FieldSpec{}.Label("Detail Strength").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("Amount by which high-frequency noise erodes cloud edges. Raising it makes clouds ragged and wispy."));
        SpecField(r, "bottomSoftness", bottomSoftness,
            FieldSpec{}.Label("Bottom Softness").Gauge(0.01f, 0.9f).Decimals(2)
                .Tip("Roundness of the cloud base. Smaller values give a flatter base."));
        SpecField(r, "topSoftness", topSoftness,
            FieldSpec{}.Label("Top Softness").Gauge(0.01f, 0.9f).Decimals(2)
                .Tip("How the cloud top disperses. Larger values fade softly upward."));
        SpecField(r, "evolutionSpeed", evolutionSpeed,
            FieldSpec{}.Label("Evolution Speed").Step(0.05f).Range(0.0f, 20.0f)
                .Tip("Speed at which the cloud shape itself changes, separate from the drift. 0 freezes the shape."));
    }

    /// @brief 風と光の節 (風・太陽・消散・多重散乱) を登録する。
    /// @param[in,out] r 項目を登録する Reflector。
    void ReflectWindAndLighting(IReflector& r)
    {
        r.Section("Wind");
        SpecField(r, "windSpeed", windSpeed, FieldSpec{}.Label("Wind Speed").Step(0.5f).Range(0.0f, 300.0f));
        SpecField(r, "windDirection", windDirection, FieldSpec{}.Label("Wind Direction").Step(0.01f).Range(-1.0f, 1.0f));
        // 環境流への追従率は Inspector に出していなかった。保存と AI バスだけが扱う。
        SpecField(r, "windResponse", windResponse, FieldSpec{}.VisibleIf(false));

        r.Section("Lighting");
        SpecField(r, "sunIntensity", sunIntensity,
            FieldSpec{}.Label("Sun Intensity").Step(0.05f).Range(0.0f, 20.0f)
                .Tip("Multiplier for sun scattering. Raise this first when clouds look too dark.\n"
                     "Relative to the sky brightness (Sky Day Brightness of the Sky Renderer)."));
        SpecField(r, "extinction", extinction,
            FieldSpec{}.Label("Extinction").Step(0.001f).Range(0.001f, 0.5f).Decimals(4)
                .Tip("Scale from density to extinction coefficient. Higher values give opaque, dense clouds,\n"
                     "lower values give thin clouds that let light through. Tune it together with Density."));
        SpecField(r, "lightAbsorption", lightAbsorption,
            FieldSpec{}.Label("Light Absorption").Step(0.01f).Range(0.0f, 8.0f)
                .Tip("Strength of the self-shadowing inside the cloud. Larger values give stronger shading and darker clouds."));
        SpecField(r, "ambientStrength", ambientStrength,
            FieldSpec{}.Label("Ambient Strength").Step(0.01f).Range(0.0f, 4.0f)
                .Tip("Strength of the indirect light wrapping in from the sky. Raise it when the shadow side crushes to black."));
        SpecField(r, "ambientGradient", ambientGradient,
            FieldSpec{}.Label("Ambient Gradient").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("Fraction of indirect light that reaches the cloud base. Indirect light enters from the top of the cloud,\n"
                     "so 0 makes the base pitch black and 1 makes top and bottom uniform."));
        SpecField(r, "multiScatter", multiScatter,
            FieldSpec{}.Label("Multi Scatter").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("Contribution of the multiple-scattering octaves. At 0 only single scattering is used and the inside of the cloud\n"
                     "goes pitch black. Raising it lets light reach deeper inside."));
        SpecField(r, "powderStrength", powderStrength,
            FieldSpec{}.Label("Powder Strength").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("Beer-Powder. Darkens the sun-facing edge to add depth."));
        SpecField(r, "anisotropy", anisotropy,
            FieldSpec{}.Label("Anisotropy").Gauge(0.0f, 0.95f).Decimals(2)
                .Tip("Sharpness of the forward scattering of the phase function. Raising it makes only the area around the sun glow strongly."));
        SpecField(r, "silverLining", silverLining, FieldSpec{}.Label("Silver Lining").Step(0.01f).Range(0.0f, 4.0f));
    }

    /// @brief 色と範囲の節 (色・距離・ライトシャフト・品質) を登録する。
    /// @param[in,out] r 項目を登録する Reflector。
    void ReflectColorAndRange(IReflector& r)
    {
        r.Section("Color");
        SpecField(r, "albedo", albedo,
            FieldSpec{}.Label("Albedo").AsColor().Tip("Color of the cloud itself. Usually left white."));
        SpecField(r, "sunTint", sunTint,
            FieldSpec{}.Label("Sun Tint").AsColor()
                .Tip("Color multiplied on the sunlit side. Use it to push sunset clouds toward warm tones."));
        SpecField(r, "ambientTint", ambientTint,
            FieldSpec{}.Label("Ambient Tint").AsColor()
                .Tip("Color multiplied on the shadow side (indirect light from the sky). Matching the sky color blends the clouds into the sky."));

        r.Section("Range");
        SpecField(r, "minDistance", minDistance,
            FieldSpec{}.Label("Min Distance").Step(1.0f).Range(0.0f, maxDistance).Decimals(0).Unit(" m")
                .Tip("No clouds are drawn up to this distance."));
        SpecField(r, "fadeDistance", fadeDistance,
            FieldSpec{}.Label("Fade Distance").Step(1.0f).Range(1.0f, 5000.0f).Decimals(0).Unit(" m")
                .Tip("Clouds thicken over this distance starting from Min Distance.\n"
                     "When the camera rises to the height of the cloud layer, the view ray starts inside the cloud,\n"
                     "the foreground is too dense, and the screen turns pure white. Widening this\n"
                     "lets you pass through the clouds."));
        SpecField(r, "horizonFade", horizonFade,
            FieldSpec{}.Label("Horizon Fade").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("Fade width near the horizon (as a fraction of Max Distance).\n"
                     "Tilting the view toward the horizon lengthens the distance through the cloud layer, and the clouds vanish\n"
                     "the moment Max Distance is exceeded. They stay opaque until just before that,\n"
                     "so a hard seam appears on the horizon. Widening this melts it."));
        SpecField(r, "maxDistance", maxDistance,
            FieldSpec{}.Label("Max Distance").Step(50.0f).Range(100.0f, 50000.0f).Decimals(0).Unit(" m"));

        r.Section("Light Shafts");
        SpecField(r, "lightShaftStrength", lightShaftStrength,
            FieldSpec{}.Label("Light Shaft Strength").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("Density of the light shafts (god rays) through gaps in the clouds.\n"
                     "The volumetric light pass reads this cloud's density directly to block the shafts.\n"
                     "Enable Volumetric Light in the Post Process Volume and raise\n"
                     "Max Distance to the distance you want the shafts to reach.\n"
                     "At 0 the occlusion stops and the shafts return to a uniform haze."));

        r.Section("Quality");
        SpecField(r, "stepCount", stepCount, FieldSpec{}.Label("Step Count").Slider(8.0f, 96.0f));
        SpecField(r, "lightStepCount", lightStepCount,
            FieldSpec{}.Label("Light Step Count").Slider(1.0f, 8.0f)
                .Tip("Number of steps for sun-direction self-shadowing. Raising it makes shading more accurate but heavier."));
        SpecField(r, "halfResolution", halfResolution,
            FieldSpec{}.Label("Half Resolution")
                .Tip("Ray-marches at half resolution and then upscales and composites.\n"
                     "Drawn pixels drop to 1/4, at the cost of softer outlines."));
    }

    /// @brief Reflect の後で各値を有効な範囲へ収める。
    void ClampAfterReflect()
    {
        coverage = math::Clamp01(coverage);
        density = (std::max)(density, 0.0f);
        thickness = (std::max)(thickness, 1.0f);
        cloudSize = math::Clamp(cloudSize, 50.0f, 100000.0f);
        // 細部は必ず雲塊より小さくする (等倍以上だと侵食ではなく形そのものを潰す)。
        detailSize = math::Clamp(detailSize, 1.0f, cloudSize);
        detailStrength = math::Clamp01(detailStrength);
        weatherSize = math::Clamp(weatherSize, 100.0f, 1000000.0f);
        weatherAmount = math::Clamp01(weatherAmount);
        bottomSoftness = math::Clamp(bottomSoftness, 0.01f, 0.9f);
        topSoftness = math::Clamp(topSoftness, 0.01f, 0.9f);
        evolutionSpeed = (std::max)(evolutionSpeed, 0.0f);
        lightAbsorption = (std::max)(lightAbsorption, 0.0f);
        extinction = math::Clamp(extinction, 0.001f, 0.5f);
        sunIntensity = (std::max)(sunIntensity, 0.0f);
        ambientStrength = (std::max)(ambientStrength, 0.0f);
        ambientGradient = math::Clamp01(ambientGradient);
        silverLining = (std::max)(silverLining, 0.0f);
        multiScatter = math::Clamp01(multiScatter);
        powderStrength = math::Clamp01(powderStrength);
        anisotropy = math::Clamp(anisotropy, 0.0f, 0.95f);
        lightShaftStrength = math::Clamp01(lightShaftStrength);
        stepCount = stepCount < 8 ? 8 : (stepCount > 96 ? 96 : stepCount);
        lightStepCount = lightStepCount < 1 ? 1 : (lightStepCount > 8 ? 8 : lightStepCount);
        maxDistance = (std::max)(maxDistance, 100.0f);
        minDistance = math::Clamp(minDistance, 0.0f, maxDistance);
        fadeDistance = (std::max)(fadeDistance, 0.0f);
        horizonFade = math::Clamp01(horizonFade);
    
    }

    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        // 画面の並び (節・範囲・説明) は Inspector が Reflect の宣言順に描く。保存キーは変えない。
        r.Section("Layer");
        SpecField(r, "bottomHeight", bottomHeight, FieldSpec{}.Label("Bottom Height").Step(5.0f).Range(-10000.0f, 10000.0f));
        SpecField(r, "thickness", thickness, FieldSpec{}.Label("Thickness").Step(5.0f).Range(1.0f, 5000.0f));
        SpecField(r, "coverage", coverage, FieldSpec{}.Label("Coverage").Gauge(0.0f, 1.0f));
        SpecField(r, "density", density, FieldSpec{}.Label("Density").Step(0.01f).Range(0.0f, 8.0f));
        ReflectShape(r);
        ReflectWindAndLighting(r);
        ReflectColorAndRange(r);
        ClampAfterReflect();
    }
    /// @}
};

}
