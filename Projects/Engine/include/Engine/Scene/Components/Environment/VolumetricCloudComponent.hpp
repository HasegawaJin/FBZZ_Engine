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
    bool enabled = true;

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
    math::Vector2 windDirection = { 1.0f, 0.25f };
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
    float fadeDistance = 250.0f;
    /// @note 水平線ぎわのフェード幅。maxDistance に対する割合 [0,1]。0 で無効。
    /// @note 視線を水平へ倒すと雲層に入る距離が伸び、maxDistance を越えた瞬間に雲が消え、
    /// @note 地平線に沿って硬い切れ目が出るため。
    float horizonFade  = 0.25f;
    float maxDistance  = 6000.0f;
    /// @}

    /// @name 品質 / 負荷
    /// @{
    int   stepCount      = 48; ///< 視線レイマーチのステップ数
    int   lightStepCount = 4; ///< 太陽方向ライトマーチ (セルフシャドウ) のステップ数
    bool  halfResolution = false; ///< 半解像度でレイマーチしてから拡大合成する。描画ピクセルが 1/4 になる代わりに輪郭が甘くなる。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Volumetric Cloud"; }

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

        r.Section("Shape");
        // world-to-noise の逆数をワールド寸法 [m] として編集する。
        SpecField(r, "cloudSize", cloudSize,
            FieldSpec{}.Label("Cloud Size").Step(5.0f).Range(50.0f, 100000.0f).Decimals(0).Unit(" m")
                .Tip("雲塊 1 周期の大きさ。大きいほど雄大な雲になります。\n"
                     "Shape ノイズはタイラブルな 3D テクスチャなので、\n"
                     "この距離ごとにまったく同じ雲が並びます。小さくすると\n"
                     "雲は細かくなりますが、繰り返しが視界内で目立ちます。"));
        SpecField(r, "weatherSize", weatherSize,
            FieldSpec{}.Label("Weather Size").Step(25.0f).Range(100.0f, 1000000.0f).Decimals(0).Unit(" m")
                .Tip("晴れ間と厚い塊が入れ替わる周期。Cloud Size の 5〜10 倍にしてください。\n"
                     "Shape のタイル周期と十分ずらすことで、同じ雲が格子状に\n"
                     "並んで見える繰り返しを視覚的に解きます。"));
        SpecField(r, "weatherAmount", weatherAmount,
            FieldSpec{}.Label("Weather Amount").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("雲量ムラの強さ。0 で空一面が同じ雲量になり (旧挙動)、\n"
                     "タイリングがそのまま見えます。上げるほど晴れ間と\n"
                     "厚い塊の差が大きくなります。"));
        SpecField(r, "detailSize", detailSize,
            FieldSpec{}.Label("Detail Size").Step(1.0f).Range(1.0f, cloudSize).Decimals(0).Unit(" m")
                .Tip("雲の縁を侵食する細部ノイズの大きさ。Cloud Size より小さくします。"));
        SpecField(r, "detailStrength", detailStrength,
            FieldSpec{}.Label("Detail Strength").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("高周波ノイズで雲の縁を侵食する量。上げるとちぎれた綿状になります。"));
        SpecField(r, "bottomSoftness", bottomSoftness,
            FieldSpec{}.Label("Bottom Softness").Gauge(0.01f, 0.9f).Decimals(2)
                .Tip("雲底の丸み。小さいほど平らな底になります。"));
        SpecField(r, "topSoftness", topSoftness,
            FieldSpec{}.Label("Top Softness").Gauge(0.01f, 0.9f).Decimals(2)
                .Tip("雲頂の散り方。大きいほど上へふわりと消えます。"));
        SpecField(r, "evolutionSpeed", evolutionSpeed,
            FieldSpec{}.Label("Evolution Speed").Step(0.05f).Range(0.0f, 20.0f)
                .Tip("流れとは別に、雲の形そのものが変化する速さ。0 で形が固定されます。"));

        r.Section("Wind");
        SpecField(r, "windSpeed", windSpeed, FieldSpec{}.Label("Wind Speed").Step(0.5f).Range(0.0f, 300.0f));
        SpecField(r, "windDirection", windDirection, FieldSpec{}.Label("Wind Direction").Step(0.01f).Range(-1.0f, 1.0f));
        // 環境流への追従率は Inspector に出していなかった。保存と AI バスだけが扱う。
        SpecField(r, "windResponse", windResponse, FieldSpec{}.VisibleIf(false));

        r.Section("Lighting");
        SpecField(r, "sunIntensity", sunIntensity,
            FieldSpec{}.Label("Sun Intensity").Step(0.05f).Range(0.0f, 20.0f)
                .Tip("太陽散乱の倍率。雲が暗くて見えないときはまずここを上げます。\n"
                     "空の明るさ (Sky Renderer の Sky Day Brightness) に対する相対値です。"));
        SpecField(r, "extinction", extinction,
            FieldSpec{}.Label("Extinction").Step(0.001f).Range(0.001f, 0.5f).Decimals(4)
                .Tip("密度 → 消散係数のスケール。上げるほど不透明で締まった雲、\n"
                     "下げるほど薄く光を通す雲になります。Density と合わせて詰めます。"));
        SpecField(r, "lightAbsorption", lightAbsorption,
            FieldSpec{}.Label("Light Absorption").Step(0.01f).Range(0.0f, 8.0f)
                .Tip("雲内部のセルフシャドウの濃さ。大きいほど陰影が強く暗い雲になります。"));
        SpecField(r, "ambientStrength", ambientStrength,
            FieldSpec{}.Label("Ambient Strength").Step(0.01f).Range(0.0f, 4.0f)
                .Tip("空から回り込む間接光の強さ。影側が黒く潰れるときに上げます。"));
        SpecField(r, "ambientGradient", ambientGradient,
            FieldSpec{}.Label("Ambient Gradient").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("雲底に届く間接光の割合。間接光は雲の天面から入るので、\n"
                     "0 にすると底が真っ黒に、1 にすると上下均一になります。"));
        SpecField(r, "multiScatter", multiScatter,
            FieldSpec{}.Label("Multi Scatter").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("多重散乱オクターブの寄与。0 だと単散乱のみで雲の内側が\n"
                     "真っ黒に落ちます。上げるほど内部まで光が回ります。"));
        SpecField(r, "powderStrength", powderStrength,
            FieldSpec{}.Label("Powder Strength").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("Beer-Powder。太陽側の縁を暗く落として立体感を出します。"));
        SpecField(r, "anisotropy", anisotropy,
            FieldSpec{}.Label("Anisotropy").Gauge(0.0f, 0.95f).Decimals(2)
                .Tip("位相関数の前方散乱の鋭さ。上げるほど太陽の周りだけが強く光ります。"));
        SpecField(r, "silverLining", silverLining, FieldSpec{}.Label("Silver Lining").Step(0.01f).Range(0.0f, 4.0f));

        r.Section("Color");
        SpecField(r, "albedo", albedo,
            FieldSpec{}.Label("Albedo").AsColor().Tip("雲そのものの色。ふつうは白のままにします。"));
        SpecField(r, "sunTint", sunTint,
            FieldSpec{}.Label("Sun Tint").AsColor()
                .Tip("太陽に照らされた側へ掛ける色。夕焼けの雲を暖色へ寄せるときに使います。"));
        SpecField(r, "ambientTint", ambientTint,
            FieldSpec{}.Label("Ambient Tint").AsColor()
                .Tip("影側 (空からの間接光) へ掛ける色。空の色に合わせると雲が空になじみます。"));

        r.Section("Range");
        SpecField(r, "minDistance", minDistance,
            FieldSpec{}.Label("Min Distance").Step(1.0f).Range(0.0f, maxDistance).Decimals(0).Unit(" m")
                .Tip("この距離までは雲を出しません。"));
        SpecField(r, "fadeDistance", fadeDistance,
            FieldSpec{}.Label("Fade Distance").Step(1.0f).Range(1.0f, 5000.0f).Decimals(0).Unit(" m")
                .Tip("Min Distance からこの距離をかけて雲を濃くしていきます。\n"
                     "カメラが雲層の高さまで上がると視線が雲の内部から始まり、\n"
                     "手前が濃すぎて画面が真っ白になります。ここを広げると\n"
                     "雲の中を通り抜けられるようになります。"));
        SpecField(r, "horizonFade", horizonFade,
            FieldSpec{}.Label("Horizon Fade").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("水平線ぎわのフェード幅 (Max Distance に対する割合)。\n"
                     "視線を水平へ倒すと雲層に入る距離が伸び、Max Distance を\n"
                     "越えた瞬間に雲が消えます。その直前まで不透明なので、\n"
                     "地平線に硬い切れ目が出ます。ここを広げると溶けます。"));
        SpecField(r, "maxDistance", maxDistance,
            FieldSpec{}.Label("Max Distance").Step(50.0f).Range(100.0f, 50000.0f).Decimals(0).Unit(" m"));

        r.Section("Light Shafts");
        SpecField(r, "lightShaftStrength", lightShaftStrength,
            FieldSpec{}.Label("Light Shaft Strength").Gauge(0.0f, 1.0f).Decimals(2)
                .Tip("雲の切れ間から差す光の線 (ゴッドレイ) の濃さ。\n"
                     "体積光パスがこの雲の密度を直接引いて光芒を遮ります。\n"
                     "Post Process Volume の Volumetric Light を有効にし、\n"
                     "Max Distance を光芒を伸ばしたい距離まで上げてください。\n"
                     "0 で遮蔽をやめ、光芒は一様な靄に戻ります。"));

        r.Section("Quality");
        SpecField(r, "stepCount", stepCount, FieldSpec{}.Label("Step Count").Slider(8.0f, 96.0f));
        SpecField(r, "lightStepCount", lightStepCount,
            FieldSpec{}.Label("Light Step Count").Slider(1.0f, 8.0f)
                .Tip("太陽方向セルフシャドウのステップ数。上げると陰影が正確になりますが重くなります。"));
        SpecField(r, "halfResolution", halfResolution,
            FieldSpec{}.Label("Half Resolution")
                .Tip("半解像度でレイマーチしてから拡大合成します。\n"
                     "描画ピクセルが 1/4 になる代わりに輪郭が甘くなります。"));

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
    /// @}
};

}
