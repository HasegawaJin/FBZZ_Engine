/// @file    ParticleRuntime.hpp
/// @brief   パーティクルエミッターの実行時状態 (GPU 資源・粒子列・材質キャッシュ)。シーンにも .particle にも保存しない。
/// @author  Hasegawa Jin
/// @date    2026-12-06

#pragma once
#include <Engine/Asset/AssetCacheStamp.hpp>
#include <Engine/Asset/AssetHandle.hpp>
#include <Engine/Scene/Components/Rendering/TransientGpuState.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleDrawTypes.hpp>
#include <Engine/Asset/VFX/Particles/ParticleMaterialSettings.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Engine/Asset/VFX/Particles/ParticleColorSpace.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleCurve.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

namespace fbzz::renderer { class ResourceManager; }
namespace fbzz::asset { struct MaterialAsset; }

namespace fbzz::scene {

using renderer::GpuParticle;
using renderer::GpuSpawnEntry;
using renderer::kMaxParticleTrailPoints;
using renderer::Particle;
/// @brief 発火元から注入されたスポーン 1 件。SubEmitter が «どこで・どう動いていたか» を渡す口。
/// @note burstPending は «何個出すか» しか運べず、サブエミッターは自分の emitPosition からしか
/// @note 湧けなかった。«斬った位置で火花» のような発火位置依存の演出はこれが無いと作れない。
struct ParticleInjectedSpawn {
    math::Vector3 position; ///< 発火元のワールド位置。発生原点として据える (Shape のばらつきはこの点を中心に乗る)。
    math::Vector3 velocity; ///< 発火元のワールド速度 [m/s]。継ぐ割合は受け側の subEmitterInheritVelocity が決める。
    int           count = 1; ///< この発火元の位置から生成する粒子数。
    float         lifetime = 0.0f; ///< CPU で生成する際の実行時専用の寿命上書き。0 では設定済みの寿命分布を使う。
};

/// @brief MeshShapeVertex — MeshSurface が静的頂点とスキンウェイトを共通形式で保持する。
/// @note AssetManager 所有の Model を参照し続けず、スポーン時は必要な頂点情報だけを高速に抽選する。
struct MeshShapeVertex {
    math::Vector3 position; ///< 発生位置として標本化するモデルローカルの頂点座標。
    math::Vector3 normal; ///< 表面方向の初速を求めるためのモデルローカルの頂点法線。
    uint32_t boneIndices[4] = {}; ///< スキニング時に参照する Animator のボーン行列の添字。
    float boneWeights[4] = {}; ///< boneIndices と同じ順に格納する各ボーンの変形ウェイト。
    bool skinned = false; ///< この発生頂点をボーン行列で変形する場合に true。
};

/// @brief MeshShapeTriangle — MeshSurface の面積重み抽選 1 枚ぶん。頂点は meshShapeVertices への添字。
/// @brief 頂点を一様抽選すると «頂点密度» に比例して湧き、細かい部位からしか粒が出ない。
/// @brief 面積に比例させ、三角形内部を重心座標で取れば低ポリでも表面が埋まる。
/// @brief 重みはバインドポーズ面積で足りる (スキニングで伸縮しても抽選の比率はほぼ変わらない)。
struct MeshShapeTriangle {
    uint32_t indices[3] = {}; ///< この三角形の頂点を参照する meshShapeVertices の添字。
    float    cumulativeArea = 0.0f; ///< 先頭からこの三角形までの面積の総和。1 回の乱数を二分探索で引くための累積分布。
};

/// @brief 粒子の材質 (.mat) への参照と、それを解決した結果の控え。
/// @note 参照の解決はファイルの有無まで調べるので、参照先が変わり得るときだけやり直す。中身は控えず、使うたびに handle から読む。
struct ParticleMaterialReference {
    std::string path; ///< 解決した参照。設定の材質が空なら既定の粒子材質。
    asset::AssetCacheStamp stamp; ///< 解決した時点の、アセットの中身と GUID の対応表の版。
    asset::AssetHandle<asset::MaterialAsset> handle; ///< 解決した材質。読めなければ無効。
};

/// @brief ParticleEmitter のランタイム状態。シーンに保存しない一切をここへ集める。
/// @note オーサリング設定 (ParticleEmitterSettings) と分けるのは、GameObject 複製時に
/// @note GPU バッファ・粒子列などのハンドルを新旧で共有させないため。
/// @note コピー代入は常に初期状態を作る (複製のたびにリセットを書かなくて済む規則)。
/// @note GPU 所有権と再確保用キャッシュは Component の値コピーへ含めない。
struct ParticleRuntimeGpuState {
    renderer::ResourceHandle<renderer::TextureTag> texture; ///< 解決した粒子のアルベドテクスチャのハンドル。
    std::string           loadedTexturePath; ///< 現在のアルベドテクスチャと照合する読み込み元のパス。
    renderer::ResourceHandle<renderer::TextureTag> motionVectorTexture; ///< フリップブックのフレーム補間で使うモーションベクトルテクスチャ。
    std::string           loadedMotionVectorTexturePath; ///< 現在のモーションベクトルテクスチャに対応する参照パス。
    renderer::ResourceHandle<renderer::TextureTag> distortionTexture; ///< 粒子による画面歪みに使うテクスチャのハンドル。
    std::string           loadedDistortionTexturePath; ///< 現在の歪みテクスチャに対応する参照パス。
    renderer::ResourceHandle<renderer::TextureTag> sixWayNegativeTexture; ///< 6 方向ライトマップの Negative 側 (.mat の emissive スロット)。Positive は albedo。
    std::string           loadedSixWayNegativeTexturePath; ///< 6 方向ライトマップの負軸面を読み込んだ参照パス。
    renderer::ResourceHandle<renderer::TextureTag> sixWayAlbedoColorTexture; ///< 6 方向ライティングで色を与えるアルベドカラーテクスチャ。
    std::string           loadedSixWayAlbedoColorTexturePath; ///< 現在の 6 方向用アルベドカラーテクスチャに対応する参照パス。
    renderer::ResourceHandle<renderer::TextureTag> sixWayEmissionColorTexture; ///< 6 方向ライティングで発光色を与えるテクスチャ。
    std::string           loadedSixWayEmissionColorTexturePath; ///< 現在の 6 方向用発光色テクスチャに対応する参照パス。
    std::string           loadedMaterialPath; ///< materialPath の変更検出用。シーン保存対象外。

    /// @brief .mat が shader を指定していたときの描画シェーダー。無効なら組み込み Particle.hlsl。
    /// @brief 組み込みは「テクスチャを貼ったビルボード」しか出せないので、放電のように手続きで
    /// @brief 形を作る素材は差し替える。
    /// @brief 差し替えたシェーダーは Material/Effects/ParticleMaterial.hlsli を include し、
    /// @brief .mat には render_path = "particle" を書くこと。フリップブック・歪み・煙は自前で書く。
    renderer::ResourceHandle<renderer::ShaderTag> customShader; ///< 材質が指定した粒子シェーダーのハンドル。無効なら組み込みシェーダーを使う。
    std::string           loadedShaderPath; ///< customShader の変更検出用。シーン保存対象外。
    /// @brief カスタムシェーダーが宣言した MaterialConstants (b2) へ流す .mat の [params]。
    /// @brief 組み込みシェーダーは MaterialConstants を宣言しないので無効ハンドルのまま。
    /// @note 所有しない: 実体は ParticlePass が .mat 単位で 1 本だけ持ち、エミッターは借りて回す。
    /// @note ここで返すと他のエミッターの b2 まで道連れに落ちる。
    renderer::ResourceHandle<renderer::ConstantBufferTag> materialParamsCB; ///< 材質ごとに共有される、シェーダーの b2 へ渡す非所有の定数バッファ。

    /// @brief GPU パーティクル実行時状態 (シーン保存不要、デバイスリセット時に再生成)
    renderer::OwnedResource<renderer::StructuredBufferTag> gpuParticleBuffer; ///< RWStructuredBuffer: CS が更新
    /// @brief 今フレームのスポーンデータ。ParticlePass のプールから借りているだけで、持ち主はプール
    /// @brief (シミュレーションのたびに借り直す。Release しないこと)。
    renderer::ResourceHandle<renderer::StructuredBufferTag> gpuSpawnBuffer; ///< そのフレームの生成データを格納する、プールから借用した GPU バッファ。
    /// @brief このエミッターに効く力場一式 (内蔵 + シーン)。定数バッファではなく SRV なので
    /// @brief 本数に上限が無い。gpuSpawnBuffer と同じくプールから借りたもの。
    renderer::ResourceHandle<renderer::StructuredBufferTag> gpuForceBuffer; ///< 内蔵とシーン内の力場を列挙する、プールから借用した GPU バッファ。
    renderer::OwnedResource<renderer::ConstantBufferTag>   gpuEmitterCB; ///< CS 用エミッター定数バッファ
    renderer::OwnedResource<renderer::ConstantBufferTag>   renderCB; ///< VS/PS 描画モード・Soft Particle
    /// @brief GPU ソート。sortMode != None のときだけ確保する。並べ替えるのは (キー, 粒子 index)
    /// @brief の対だけ (プール自体を動かすとリングバッファ位置が変わってスポーンが壊れる)。
    /// @brief 連続リボン (trailRibbon)。帯の頂点は毎フレーム CPU で作り直す (GPU では履歴を持てない)。
    /// @brief 頂点バッファは描画側の DynamicVertexBufferPool から借りる。帯はビューごとに形が
    /// @brief 変わるので、エミッターに 1 本持たせると後のビューが先のビューの Draw を書き替える。
    renderer::OwnedResource<renderer::ConstantBufferTag>   trailRibbonCB; ///< このエミッターの連続リボンを描く際に使用する定数バッファ。
    renderer::OwnedResource<renderer::StructuredBufferTag> gpuSortBuffer;     ///< @brief 粒子ごとの値を持つ読み書き可能なバッファ `RWStructuredBuffer<uint2>`。
    renderer::OwnedResource<renderer::ConstantBufferTag>   gpuSortCB; ///< bitonic の (k, j) を段ごとに更新
    uint32_t gpuSortCapacity = 0; ///< gpuSortBuffer の要素数 (2 のべき乗、maxParticles 以上)
    uint32_t gpuWriteHead    = 0; ///< gpuSpawnBuffer の次書き込み位置 (リングバッファインデックス)
    uint32_t gpuSpawnCount   = 0; ///< 今フレームのスポーン数
    bool     gpuInitialized  = false; ///< GPU シミュレーション用バッファの初期化が済んでいる。
    uint32_t gpuCapacity = 0; ///< gpuParticleBuffer に確保した粒子スロットの数。
    bool     gpuClearPending = false; ///< 次の GPU シミュレーションで既存粒子を消去する必要がある。
    renderer::ResourceEpoch gpuEpoch; ///< GPU 資源を作った時点の ResourceManager の世代。
    uint64_t lastGpuSimulationFrame = UINT64_MAX; ///< GPU シミュレーションを最後に登録したリソースフレームの番号。未処理は UINT64_MAX。
};

/// @brief パーティクルの CPU・GPU 実行時状態。保存・複製の対象外。
struct ParticleRuntime : TransientGpuState<ParticleRuntimeGpuState> {
    std::vector<Particle> particles; ///< CPU シミュレーションで生存している粒子の状態。
    /// @brief emitRate * dt の累積値。1.0 を超えるたびに 1 粒子を発生させる。
    /// @brief こうすることで低フレームレートでも発生数が dt に比例して安定する。
    float                 emitAccum = 0.0f; ///< 前回までに積み残した時間あたりの発生量。1.0 につき 1 粒子を生成する。
    uint32_t              randomState = 1; ///< randomSeed から初期化されるランタイム状態。シーン保存対象ではない。
    float                 playTime = 0.0f; ///< 開始遅延の後に進めるエミッターの再生時刻（秒）。
    float                 delayTime = 0.0f; ///< 再生開始から startDelay を満たすまでに積んだ待機時間（秒）。
    int                   burstPending = 0; ///< バーストとして次の生成処理に渡す粒子数。
    /// @brief SubEmitter が積んだ «発火元つき» のスポーン。CPU スポーンがレート/バーストより先に
    /// @brief 消費し、消費したら空にする。積み手 (QueueSubEmitter) が maxParticles 相当で打ち切るので、
    /// @brief 受け側が一度も回らなくても (GPU / 非アクティブ) 無限には伸びない。
    std::vector<ParticleInjectedSpawn> injectedSpawns; ///< サブエミッターへの発火元位置・速度を伴う未消費の生成要求。
    /// @brief .mat から解決した «見た目» 一式。シミュレーションも描画もこちらだけを見る。
    /// @brief settings はシーン保存対象なので書き戻さない («触っていないのに保存内容が変わる» /
    /// @brief «Inspector で変えても次のフレームで戻る» が起きる)。
    asset::ParticleMaterialSettings material; ///< 材質アセットから解決した、シミュレーションと描画で参照する見た目設定。
    ParticleMaterialReference materialReference; ///< material の取り込み元。更新と描画の両方が毎フレーム引くので、解決の結果を控える。
    ParticleBlendMode resolvedBlend = ParticleBlendMode::Additive; ///< .mat の blend_mode から解決した実効ブレンド。PSO 選択はこれを見る。
    /// @brief albedo テクスチャが sRGB でエンコードされているか (.meta の srgb)。
    /// @note 手描き素材は sRGB、ProceduralVFXTextures が焼くものはリニア。一律にリニア化すると
    /// @note 後者が暗く沈むため、素材ごとの実際の値に従う。
    bool                  textureIsSrgb = true; ///< 読み込んだアルベドが sRGB で符号化されている場合に true。
    math::Vector4         materialTint = { 1.0f, 1.0f, 1.0f, 1.0f }; ///< .mat の [params] albedo。リニアへ変換済み。
    /// @brief 黒体放射を焼き込んだ後の実効グラデーション。blackbodyEnabled が false なら
    /// @brief colorGradient のコピー。シミュレーションと GPU 定数バッファはこちらだけを見る。
    renderer::ParticleGradient      runtimeGradient; ///< 黒体放射も反映してからシミュレーションと描画に渡す色のグラデーション。
    bool                                                       runtimeGradientValid = false; ///< RefreshRuntimeGradient の再計算判定に使う入力の写し。シーン保存対象外。
    bool                                                       runtimeGradientBlackbody = false; ///< グラデーション計算時に参照した黒体放射の有効状態。
    float                                                      runtimeGradientReference = 0.0f; ///< グラデーション計算時の基準色温度（K）。
    float                                                      runtimeGradientIntensity = 0.0f; ///< グラデーション計算時の黒体放射の明るさ倍率。
    std::array<renderer::ParticleGradientKey, renderer::kMaxParticleCurveKeys>     runtimeGradientSourceKeys{}; ///< 実効色の再計算を判定するために保存した元グラデーションのキー。
    uint32_t                                                   runtimeGradientSourceCount = 0; ///< runtimeGradientSourceKeys に格納された有効キーの数。
    std::array<renderer::ParticleCurveKey, renderer::kMaxParticleCurveKeys>        runtimeGradientTemperatureKeys{}; ///< 実効色の再計算を判定するために保存した色温度カーブのキー。
    uint32_t                                                   runtimeGradientTemperatureCount = 0; ///< runtimeGradientTemperatureKeys に格納された有効キーの数。
    renderer::ParticleCurveInterpolation runtimeGradientSourceInterpolation = renderer::ParticleCurveInterpolation::Linear; ///< キャッシュ作成時の元グラデーションの補間方式。
    renderer::ParticleCurveInterpolation runtimeGradientTemperatureInterpolation = renderer::ParticleCurveInterpolation::Linear; ///< キャッシュ作成時の色温度カーブの補間方式。
    ParticleColorSpace runtimeGradientSourceColorSpace = ParticleColorSpace::Gamma; ///< キャッシュ作成時の元グラデーションの色空間。

    uint64_t lastCpuSimulationFrame = UINT64_MAX; ///< CPU 粒子の更新を最後に行ったフレームの番号。未処理は UINT64_MAX。
    uint64_t lastPlaybackFrame = UINT64_MAX; ///< 再生時刻や発生量を最後に進めたフレームの番号。重複更新を避ける。
    bool emitThisFrame = false; ///< 現在のフレームで時間ベースの粒子発生を行う。
    bool prewarmed = false; ///< 現在の再生で開始時の粒子を先に生成する処理が済んでいる。
    math::Vector3 boundsCenter = {}; ///< 描画カリングに用いる包含球の中心（ワールド座標）。
    float boundsRadius = 0.0f; ///< 描画カリングに用いる包含球の半径（ワールド m）。
    math::Vector3 flowBoundsCenter = {}; ///< GPU 粒子の位置を包含する球と速さの上限。描画用の推定 Bounds では力場を落とさない。
    float flowBoundsRadius = 0.0f; ///< 力場の候補抽出に用いる GPU 粒子の保守的な包含半径（ワールド m）。
    float flowSpeedBound = 0.0f; ///< 力場抽出用の包含球を拡張するための GPU 粒子の速度上限（m/s）。
    float flowMinimumAge = 0.0f; ///< 最後に GPU 粒子が発生して以降の経過秒数。包含球の消滅判定に使う。
    float flowMaxLifetime = 0.0f; ///< 力場抽出用の包含球に加えた GPU 粒子の寿命の最大値（秒）。
    float lodRateScale = 1.0f; ///< 前回のビュー抽出で決めた、距離 LOD による発生レート・描画数の倍率。
    int visibleParticleCount = 0; ///< 直近の描画抽出で提出する粒子数。カリング時は 0。
    bool isCulledThisFrame = false; ///< 直近のビューで範囲または画面占有率のカリング対象になった。
    int prewarmSpawnPending = 0; ///< 通常生成とは異なる初期年齢を与えるウォームアップ粒子の残り数。
    bool hasLastEmitterPosition = false; ///< 速度と移動距離を求めるための前回位置を取得済み。
    math::Vector3 lastEmitterPosition = {}; ///< 速度と移動距離の算出に使う前回のエミッター発生中心（ワールド座標）。
    /// @brief エミッター自身のワールド速度 [m/s]。inheritVelocity がスポーン時に参照する。
    /// @brief ParticleSimulationSystem が lastEmitterPosition を更新するのと同じ場所で毎フレーム求める。
    math::Vector3 emitterVelocity = {}; ///< 前回の位置から求め、初速の継承に用いるエミッターのワールド速度（m/s）。
    float distanceEmitAccum = 0.0f; ///< 距離ベースの発生量の積み残し。1.0 につき 1 粒子を生成する。
    std::vector<int> burstCyclesFired; ///< settings.bursts の添字ごとに保持する、処理済みバーストの繰り返し回数。

    std::vector<MeshShapeVertex>   meshShapeVertices; ///< MeshSurface Shapeのランタイムキャッシュ。位置・法線と4ボーンウェイトだけを複製する。
    /// @brief 面積の累積分布付き三角形列。インデックスを持たないメッシュでは空のままで、
    /// @brief その場合は頂点の一様抽選へ縮退する。
    std::vector<MeshShapeTriangle> meshShapeTriangles; ///< MeshSurface 発生で面積比例の抽選に使う三角形の累積分布。
    std::string loadedMeshShapePath; ///< 現在キャッシュしている MeshSurface のモデル参照。
    int         loadedMeshShapeIndex = -2; ///< キャッシュしたサブメッシュ選択の添字。-1 は全体、-2 はキャッシュなし。

    /// @name エディタープレビュー制御 (VFX Editor 用ランタイム状態。シーン保存対象外)
    /// @{
    /// @note VFX Editor の再生速度・一時停止をシミュレーション dt へ注入する口。パネルが毎フレーム
    /// @note 書き込み、途絶えたら自動で通常速度へ戻る (パネルを閉じても凍結が残らないフェイルセーフ)。
    float    editorTimeScale      = 1.0f; ///< エディタープレビューの粒子更新時間に掛ける倍率。0 で一時停止。
    uint64_t editorTimeScaleFrame = 0; ///< editorTimeScale を最後に書き込んだ Time::frameCount
    /// @brief タイムラインスクラブ要求 [秒]。>=0 のとき ParticleSimulationSystem が消費し、
    /// @brief randomSeed から決定論的にその時刻まで再シミュレートする。負値 = 要求なし。
    float    editorScrubTime      = -1.0f; ///< 決定論的に再シミュレーションするエディターの指定時刻（秒）。負値は要求なし。

    int collisionCountThisFrame = 0; ///< 当たり・死亡の「今フレームぶん」の計数。VFX Graph の OnCollision / OnDeath が消費する。
    int deathCountThisFrame = 0; ///< VFX GraphのOnDeath eventがフレーム単位で消費する。
    /// @brief 空の実行時状態を作る。
    ParticleRuntime() = default;
    /// @brief 実行時状態を引き取る。
    ParticleRuntime(ParticleRuntime&&) noexcept = default;
    /// @brief 実行時状態を引き取り、現在の内容を捨てる。
    ParticleRuntime& operator=(ParticleRuntime&&) noexcept = default;

    /// @brief コピーは「初期状態」を作る。GPU ハンドルや粒子列を引き継がせないための規則。
    ParticleRuntime(const ParticleRuntime&) {}
    /// @brief 初期状態へ戻す。コピー元の内容は引き継がない。
    /// @return 自身への参照。
    ParticleRuntime& operator=(const ParticleRuntime&)
    {
        // 一時からの move 代入。常に初期状態へ戻す
        *this = ParticleRuntime{};
        return *this;
    }
    /// @}
};

}
