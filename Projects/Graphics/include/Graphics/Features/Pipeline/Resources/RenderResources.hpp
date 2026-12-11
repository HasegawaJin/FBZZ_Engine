/// @file    RenderResources.hpp
/// @brief   ビュー別の履歴・中間ターゲットの寿命管理と、機能ごとの持ち主を揃える入口。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Resources/OwnedResource.hpp>
#include <array>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>
#include <Graphics/Features/Pipeline/View/ResolvedRenderPlan.hpp>
#include <Graphics/Frame/Resources/EnvironmentResources.hpp>
#include <Graphics/Frame/Resources/RenderExtensionState.hpp>
#include <Graphics/Frame/Resources/WaterMediumViewData.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/Textures/SizedRenderTarget.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/RHI/IRendererInfo.hpp>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace fbzz::renderer {
/// @note GPU のボーンパレット契約。Engine の Skeleton と静的検証する。
inline constexpr int RENDER_SKINNING_BONES = 128;
/// @note RGBA16F: albedo / roughness、normal / metallic、線形 HDR emission / typed glass marker。
inline constexpr uint32_t GBUFFER_COLOR_COUNT = 3;

/// @note 照明・反射合成方式と実記録・連続フレームを追跡する。画素別の反射 motion 履歴ではない。
struct TaaProviderHistory {
    RenderMode mode = RenderMode::RASTER; ///< 履歴の生成時に使用した描画モード。
    bool reflectionActive = false; ///< 履歴の生成時にレイ反射を使用したか。
    bool reflectionResolveActive = false; ///< 履歴の生成時に反射を解決するパスを使ったか。
    bool screenReflectionActive = false; ///< 履歴の生成時に画面空間の反射を使用したか。
    bool valid = false; ///< 前回フレームの方式と連続性を比較できるか。
    uint64_t frameStamp = 0; ///< 履歴の生成元の描画フレーム番号。
    uint64_t epoch = 0; ///< 履歴が属する資源世代。
};

/// @brief ビューごとに TAA の履歴を所有し、パスには非所有のハンドルだけを渡す。
struct TaaHistoryResources {
    /// @brief 現在の解像度で履歴を用意する。位相履歴の確保に失敗した場合は基本の色・深度履歴を使う。
    /// @param[in,out] resources 作成先の資源管理者。
    /// @param[in] width 内部描画の幅（ピクセル）。
    /// @param[in] height 内部描画の高さ（ピクセル）。
    FBZZ_GRAPHICS_API void Prepare(ResourceManager& resources, uint32_t width, uint32_t height);
    /// @brief TAA 無効化時に GPU 資源を返却し、再有効化時に確保を再試行できるようにする。
    FBZZ_GRAPHICS_API void Disable();
    /// @brief 既存の履歴内容と照明方式の連続性を失効させる。
    void Invalidate()
    {
        valid = false;
        provider.valid = false;
    }
    ResourceHandle<RenderTargetTag> ColorA() const { return m_colorA.Get(); }
    ResourceHandle<RenderTargetTag> ColorB() const { return m_colorB.Get(); }
    /// @return 位相 phase の未蓄積の色の履歴。確保していなければ無効なハンドル。
    /// @param[in] phase 位相の番号。TaaCycleCB::PHASE_COUNT 未満。
    ResourceHandle<RenderTargetTag> PhaseHistory(size_t phase) const { return m_phases[phase].Get(); }
    /// @return シェーダーに位相を渡す定数バッファ。確保していなければ無効なハンドル。
    ResourceHandle<ConstantBufferTag> CycleCB() const { return m_cycle.Get(); }
    /// @return 今フレームの描画が書く側の履歴 (flip が false なら B、true なら A)。読む側は反対の履歴。
    ResourceHandle<RenderTargetTag> WriteTarget() const { return flip ? ColorA() : ColorB(); }
    /// @return 今フレームの描画が読む側 (前フレームの出力) の履歴。
    ResourceHandle<RenderTargetTag> ReadTarget() const { return flip ? ColorB() : ColorA(); }

    bool flip = false; ///< 次の描画で履歴 B を読み取るか。
    bool valid = false; ///< 前フレームの色・深度にフィードバックを適用できるか。
    TaaProviderHistory provider; ///< 照明・反射の方式と前フレームとの連続性。
    std::vector<uint64_t> previousDepthInputs; ///< 直前の不透明深度入力との比較に使う記録。
    std::vector<uint64_t> currentDepthInputs; ///< 今回の不透明深度入力を集める作業領域。

private:
    bool PrepareColorHistory(ResourceManager& resources, uint32_t width, uint32_t height);
    bool TryCreatePhases(ResourceManager& resources, uint32_t width, uint32_t height);

    OwnedResource<RenderTargetTag> m_colorA; ///< 交互に読み書きする色・深度の組の一方。
    OwnedResource<RenderTargetTag> m_colorB; ///< 交互に読み書きする色・深度の組のもう一方。
    std::array<OwnedResource<RenderTargetTag>, TaaCycleCB::PHASE_COUNT> m_phases; ///< 全位相を確保できた場合に公開する履歴。
    OwnedResource<ConstantBufferTag> m_cycle; ///< シェーダーに位相を渡す定数バッファ。
    bool m_phaseAllocationFailed = false; ///< 無効化またはリサイズまで位相履歴の再確保を抑える。
};

struct FarShadowCacheKey {
    uint64_t sceneGeneration = 0; ///< 深度の生成元のシーンを識別する世代。
    uint64_t hierarchyRevision = 0; ///< 静的キャスターの階層変更を検出する版番号。
    uint64_t terrainRevision = 0; ///< 深度を生成したときの地形の版番号。
    uint64_t light = 0; ///< ベイク・描画条件の比較に使うライトの識別値。
    uint32_t cullingMask = 0; ///< 影に含めた描画レイヤーのビットマスク。
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const FarShadowCacheKey&) const = default;
};

/// @note 静的深度とその投影は同じビューに属し、描画完了時にまとめて有効化する。
struct ShadowCascadeCache {
    ShadowCascade cascade{}; ///< 再利用する深度と一対になる前回の投影・描画領域。
    FarShadowCacheKey key; ///< 深度の生成元となったシーンと光源の識別情報。
    math::Vector3 cameraForward; ///< キャッシュを作成したときのカメラの前方ベクトル。
    math::Vector3 lightDirection; ///< キャッシュを作成したときの平行光源の向き。
    uint64_t updateFrame = 0; ///< カスケードの深度を最後に更新した描画フレーム。
    uint64_t previousFrame = 0; ///< 前回キャッシュが評価された描画フレーム。
    float precedingSplit = 0.0f; ///< このカスケードの手前側を区切る分割距離。
    bool valid = false; ///< 再利用できる深度と投影の組があるか。
    uint64_t contentKey = 0; ///< 公開する深度内容の一致を照合するキー。
};

/// @brief カスタムポストプロセスの段別個数ログを、内訳が変わったときだけ出すための前回値。
/// @note 毎フレーム出すとログが埋まって本当のエラーが見えなくなる。ビューごとに持ち、ビューが消えれば初期値へ戻る。
struct CustomPostProcessLogState {
    size_t afterOpaque = SIZE_MAX; ///< 前回ログした AfterOpaque 段の個数。SIZE_MAX は未出力。
    size_t sceneHdr = SIZE_MAX; ///< 前回ログした SceneHDR 段の個数。
    size_t postProcess = SIZE_MAX; ///< 前回ログした PostProcess 段の個数。
};

/// @note Viewport ごとに解像度依存の中間リソースを保持する。
/// @note static で共有すると SceneView と GameView が 1 フレーム内でリサイズし合う。
struct RenderViewResources {
    /// @note View ごとの RenderGraph 計画と transient RT をフレーム間で保持する。
    /// @note スタック生成だと DX12 の descriptor heap を毎フレーム作り直し、CPU が詰まる。
    RenderPipeline pipeline;
    /// @note このビューのデバッグ線・面の記録器。バッチの容量をフレーム間で保つため、文脈ではなくここに置く。
    /// @note 文脈 (RenderViewInputs::debugDraw) はこれを借りる。
    DebugDraw debugDraw;
    CustomPostProcessLogState customPostProcessLog; ///< カスタム効果の個数ログの前回値。
    SizedRenderTarget staticShadowAtlas;  ///< 固定シャドウの静的深度アトラス。
    std::array<ShadowCascadeCache, kMaxShadowCascades> shadowCascadeCaches;  ///< カスケードごとのシャドウキャッシュ。
    SizedRenderTarget staticPunctualShadowAtlas; ///< 固定 Spot の静的深度のみを所有するビュー別アトラス。
    PunctualShadowTileHistory punctualShadowTiles; ///< このビューの固定 Spot と物理タイルの対応。
    std::array<uint64_t, kMaxPunctualShadows> staticPunctualShadowKeys{}; ///< 最後に公開したタイルの内容キー。
    uint32_t staticPunctualShadowReady = 0; ///< 前回の描画で公開したタイルのビット集合。
    uint32_t nativeWidth = 0;  ///< スケール前の描画解像度の幅 [px]。
    uint32_t nativeHeight = 0;  ///< スケール前の描画解像度の高さ [px]。
    bool needsUpscale = false;  ///< 出力先へ拡大する必要があるか。
    ResourceHandle<RenderTargetTag> output;  ///< このビューの出力先。
    renderer::ResourceHandle<renderer::RenderTargetTag> hdr;  ///< HDR のシーンカラー。
    renderer::ResourceHandle<renderer::RenderTargetTag> ldr;  ///< LDR のシーンカラー。
    renderer::ResourceHandle<renderer::RenderTargetTag> selectionMask;  ///< 選択マスク。
    renderer::ResourceHandle<renderer::RenderTargetTag> outline;  ///< 選択アウトライン。
    /// @note ランタイム輪郭のシルエット (RGB=色 / A=太さ)。エディタ選択のマスクとは別物。
    renderer::ResourceHandle<renderer::RenderTargetTag> objectMask;
    renderer::ResourceHandle<renderer::RenderTargetTag> customPostProcess[2];  ///< カスタムポストプロセス用の ping-pong 描画先。
    /// @note カスタムポストプロセスのシェーダー。効果 (設定の customEffects) と同じ添字で並ぶ。PrepareCustomPostProcessing が毎フレーム読み込み直し、Engine の抽出も読む。
    std::vector<ResourceHandle<ShaderTag>> customPostProcessShaders;
    /// @note ポストプロセスチェーンの終着点。描画スケールが等倍でないフレームだけ持ち、
    /// @note UpscalePass がここから出力先の実寸へ解像する。等倍なら確保しない。
    renderer::ResourceHandle<renderer::RenderTargetTag> upscaleSrc;
    renderer::ResourceHandle<renderer::RenderTargetTag> gbuffer;  ///< G-Buffer。
    /// @note モーションベクター (RG=速度, B=書き込み済みフラグ)。TAA / MotionBlur が有効な
    /// @note フレームだけ描く。深度は自前で持つので、本描画の深度バッファとは共有しない。
    renderer::ResourceHandle<renderer::RenderTargetTag> velocity;
    SizedRenderTarget occluderDepth;  ///< オクルージョン用の深度。
    renderer::ResourceHandle<renderer::RenderTargetTag> decalDepth;  ///< デカール用の深度コピー。
    renderer::ResourceHandle<renderer::RenderTargetTag> decalMask;  ///< デカールのマスク。
    /// @note Bloom のミップ連鎖。bloomChain[0] が半解像度で、以降 1/2 ずつ。
    /// @note bloomHalf は bloomChain[0] の別名 (Composite 側の参照名)。
    /// @note 1 枚のミップ付きにしないのは CreateComputeTexture がミップを持たないため。
    renderer::ResourceHandle<renderer::TextureTag> bloomChain[kBloomMipCount];
    renderer::ResourceHandle<renderer::TextureTag> bloomUpChain[kBloomMipCount];  ///< ブルームの足し戻し用ミップ連鎖。
    renderer::ResourceHandle<renderer::TextureTag> bloomHalf;  ///< 半解像度のブルーム。
    renderer::ResourceHandle<renderer::TextureTag> bloomFull;  ///< フル解像度のブルーム。
    renderer::ResourceHandle<renderer::TextureTag> ssaoRaw;  ///< ノイズ除去前の SSAO。
    renderer::ResourceHandle<renderer::TextureTag> ssaoBlur;  ///< ぼかし後の SSAO。
    /// @note Advanced Graphics (解像度依存・ビュー単位)
    /// @note 解像度非依存の LUT 等は機能ごとの持ち主 (ShadowResources など) が保持する。
    renderer::ResourceHandle<renderer::TextureTag>        ssrResult;           ///< SSR CS 出力
    renderer::ResourceHandle<renderer::TextureTag>        volumetricRaw;       ///< 半解像度の散乱 RGB / 正規化した視空間深度 A (空は -1)
    renderer::ResourceHandle<renderer::TextureTag>        volumetricResult;    ///< Volumetric CS 出力
    TaaHistoryResources taa; ///< このビューだけが所有する色・深度と位相別の履歴。
    renderer::ResourceHandle<renderer::TextureTag>        motionBlurResult;    ///< Motion Blur CS 出力
    renderer::ResourceHandle<renderer::TextureTag>        gtaoRaw;             ///< GTAO RAW CS 出力
    renderer::ResourceHandle<renderer::TextureTag>        gtaoBlur;            ///< GTAO Blur CS 出力
    renderer::ResourceHandle<renderer::TextureTag>        contactShadowResult; ///< Contact Shadow CS 出力
    /// @note ビュー別定数バッファ / 再投影行列
    /// @note static で共有すると SceneView と GameView が互いのカメラ行列を引き、
    /// @note MotionBlur / TAA の再投影が常に壊れる。
    renderer::ResourceHandle<renderer::ConstantBufferTag> advancedGraphicsCB; ///< ビュー単位の描画効果の設定に使う定数バッファのハンドル。
    /// @note TAA 直前の feedback 更新は typed CPU snapshot から行い、別の照明定数を失わない。
    AdvancedGraphicsCB advancedGraphicsSnapshot{};
    bool advancedGraphicsSnapshotValid = false;  ///< advancedGraphicsSnapshot が有効か。
    /// @note 自動露出 (ビュー単位・解像度非依存)
    /// @note exposureResult は「順応済みの平均輝度」でフレームをまたぐ状態。static で共有すると
    /// @note SceneView と GameView が交互に順応を進め、互いの明るさへ引きずられて露出が振れる。
    renderer::ResourceHandle<renderer::StructuredBufferTag> exposureHistogram;
    renderer::ResourceHandle<renderer::StructuredBufferTag> exposureResult;  ///< 自動露出の結果 (順応済みの平均輝度)。
    uint32_t exposureResetGeneration = 0;  ///< 自動露出をリセットした世代。
    /// @note 体積雲の作業 RT (ビュー単位・解像度依存)
    renderer::SizedRenderTarget cloudRT; ///< 雲の体積散乱の評価に使う描画ターゲットとその寸法。
    renderer::SizedRenderTarget cloudDepthRT; ///< 雲の描画で参照する深度の記録に使う描画ターゲットとその寸法。
    /// @note 水面の屈折用コピー (ビュー単位・解像度依存)
    renderer::SizedRenderTarget waterSceneColorRT; ///< 水面の屈折で参照するシーン色の保持に使う描画ターゲットとその寸法。
    renderer::SizedRenderTarget waterSceneDepthRT; ///< 水面の下にあるシーン深度の保持に使う描画ターゲットとその寸法。
    /// @note ビュー単位の水中アトラスと、最前面の可視水面のマスク。ライティングと水面合成が共有する。
    renderer::SizedRenderTarget waterMediumAtlasRT; ///< 水中の媒体情報のアトラスへの記録に使う描画ターゲットとその寸法。
    renderer::SizedRenderTarget waterInterfaceRT; ///< 水面境界の記録に使う描画ターゲットとその寸法。
    /// @note ビューごとに再利用する行データ。プールのフレーム別レーンが、記録済みビューを後の更新から守る。
    renderer::DynamicStructuredBufferPool waterMediumTablePool{ 16 };
    /// @note このフレームの水中媒質の表・水域の一覧・無効にした水域の印。ViewPipeline が組み立てのたびに空へ戻し、PrepareWaterMediumResources が埋める。
    /// @note 水のパスは `ReadPart<RenderViewResources>(ctx).waterMedium` で読む 。
    WaterMediumViewData waterMedium;
    /// @note 歪みパーティクルの背景退避 / 重なり計数 / コースティクスの深度コピー
    /// @note 水面と同じくビュー単位。共有すると 2 ビューで寸法を取り合い、毎フレーム作り直す。
    renderer::SizedRenderTarget particleSceneColorRT; ///< 粒子の屈折で参照するシーン色の保持に使う描画ターゲットとその寸法。
    renderer::SizedRenderTarget particleOverdrawRT; ///< 粒子の重なりの診断表示に使う描画ターゲットとその寸法。
    renderer::SizedRenderTarget particleReactiveRT; ///< 粒子が時間方向の合成に与える影響の記録に使う描画ターゲットとその寸法。
    renderer::SizedRenderTarget causticsDepthRT; ///< 集光模様を受ける面の深度記録に使う描画ターゲットとその寸法。
    /// @note フロクセル霧 (ビュー単位・解像度非依存)
    /// @note グリッドは視錐台に貼り付くので、共有すると互いの履歴を上書きして霧が明滅する。
    /// @note 寸法は設定値 (既定 160x90x64) で画面サイズと無関係なので、リサイズでは作り直さない。
    renderer::ResourceHandle<renderer::TextureTag> froxelScatter;
    renderer::ResourceHandle<renderer::TextureTag> froxelScatterHistory;  ///< froxelScatter の前フレーム履歴。
    renderer::ResourceHandle<renderer::TextureTag> froxelIntegrated;  ///< Z 方向へ積分した後のフロクセル霧。
    uint32_t                     froxelGrid[3] = { 0u, 0u, 0u };  ///< フロクセルのグリッド寸法 (X, Y, Z)。
    FroxelFogViewState           froxelState;  ///< フロクセル霧のビュー別の状態。
    /// @return 今フレームの Inject が書く側の散乱ボリューム。froxelScatter と froxelScatterHistory の役割は froxelState.ping で毎フレーム入れ替わる。
    [[nodiscard]] ResourceHandle<TextureTag> FroxelScatter() const { return froxelState.ping ? froxelScatter : froxelScatterHistory; }
    /// @return 前フレームの履歴として Inject が読む側の散乱ボリューム。
    [[nodiscard]] ResourceHandle<TextureTag> FroxelScatterHistory() const { return froxelState.ping ? froxelScatterHistory : froxelScatter; }
    math::Matrix4 prevViewProjection    = math::Matrix4::Identity(); ///< 現フレームのワールド位置を履歴画像上の位置へ投影する前フレームの行列。
    math::Matrix4 invPrevViewProjection = math::Matrix4::Identity(); ///< 前フレームのクリップ座標をワールド座標に戻す逆変換。
    /// @note 前回の VP と同じ射影の深度復元条件。
    float previousNearZ = 0.1f, previousFarZ = 1000.0f;
    bool previousOrthographic = false;  ///< 前回の射影が正射影だったか。
    /// @note TAA ジッター列の現在位置。ビュー別に持たないと SceneView と GameView が
    /// @note 同じ番号を取り合って、どちらもサンプル点が飛び飛びになる。
    uint32_t taaFrameIndex = 0;
    uint32_t width = 0;  ///< ビューの幅 [px]。
    uint32_t height = 0;  ///< ビューの高さ [px]。
    /// @note 当該ビューで最後に準備した構成。PrepareView の開始時に無効へ戻す。
    ResolvedRenderPlan renderPlan;
    /// @note 描画拡張 (IRenderExtension) がビュー単位で預ける状態。通常経路は中身を読まず、準備の開始・解放の通知だけを伝える。
    RenderExtensionState extensionState;
    /// @note Canonical material bytes plus the typed glass marker. Survives resize, retires with this view and ResourceManager.
    ResourceHandle<ConstantBufferTag> gbufferMaterialCB; ///< G-buffer に格納する材質の指定に使う定数バッファのハンドル。
    /// @note ライト配列は CPU が書いて GPU が読むだけなので、1 枚を共有せず ClusterLightResources のプールから描くたびに借りる。
    /// @note ビューの準備 (PrepareViewResources) が毎フレーム借り直す。借りた 1 枚はそのフレームのこのビューだけが使う。
    ResourceHandle<StructuredBufferTag> punctualLightBuffer; ///< このフレームのこのビューが引く、局所光源 (点・スポット・エリア) の配列。
};

/// @note 描画スレッド専用。返したビュー参照は ReleaseView・出力先の返却・Reset・終了のいずれかまで有効。
/// @note `resources.Lifetime().AcquireOwnedSystem<RenderResources>()` で引く、Manager ごとに 1 つの持ち主 (機能ごとの持ち主と同じ引き方)。
/// @note 持ち主の契約として寿命を受け持つ。ビューの解放は ReleaseView、出力先 (レンダーターゲット) の返却は OnRenderTargetReleased、
/// @note       Reset・終了は ReleaseResources で全ビューの描画ターゲット・借用プールを返す。実体は Manager の破棄まで同じ。
/// @note 機能ごとの共有資源は各持ち主が持つ。
/// @see Docs/design/graphics-library.md GPU 資源・終了順
class RenderResources final : public IGpuResourceOwner {
public:
    RenderResources() = default;
    ~RenderResources() override = default;
    RenderResources(const RenderResources&) = delete;
    RenderResources& operator=(const RenderResources&) = delete;

    /// @brief 作る資源は無い (ビューは使う時に作る)。以後のビュー操作に使う Manager を覚える。
    /// @param[in] resources この持ち主を登録した Manager。Manager の破棄まで有効で、非所有。
    FBZZ_GRAPHICS_API void CreateResources(ResourceManager& resources) override;
    /// @brief 全ビューの描画ターゲット・借用プールを返し、ビューの表を空にする。実験機能の許可も初期値へ戻す。
    /// @param[in] resources 返却先の Manager。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;
    /// @pre ビューの準備・記録開始前に呼ぶ。
    /// @note 許可を解除したら全ビューの実験 RT 専用資源を退役する。描画設定・Raster 資源は変更しない。
    /// @see Docs/design/developer-mode.md
    FBZZ_GRAPHICS_API void SetExperimentalFeaturesEnabled(bool enabled);
    /// @brief 機能ごとの共有資源の持ち主を引いて揃え、設定に依存する資源 (影のアトラス・LUT など) を用意する。
    /// @param[in] settings 解像度などを決める描画設定。
    /// @return 持ち主の作成または Reset による作り直しの後、最初の呼び出しなら true。呼び出し側はフレームをまたぐ他のキャッシュを捨てる。
    /// @pre フレームの先頭で、ビューの準備より前に呼ぶ。
    FBZZ_GRAPHICS_API bool PrepareFrame(const RenderSettings& settings);
    FBZZ_GRAPHICS_API RenderViewResources& View(uint32_t key);
    /// @return 未登録なら nullptr。診断の照会でビューや GPU 資源を生成しない。
    [[nodiscard]] const RenderViewResources* FindView(uint32_t key) const
    {
        const auto found = m_views.find(key);
        return found == m_views.end() ? nullptr : &found->second;
    }
    FBZZ_GRAPHICS_API bool PrepareView(RenderViewResources& view, const IRendererInfo& info,
                     ResourceHandle<RenderTargetTag> outputRT, const RenderSettings& settings, bool needsStencil = false);
    /// @note ビュー所有者の破棄時に呼ぶ。共有シェーダーや他ビューの履歴は解放しない。
    FBZZ_GRAPHICS_API void ReleaseView(uint32_t key);
    /// @brief 出力先のレンダーターゲットの返却に合わせて、それを出力先とするビューを解放する。
    /// @param[in] target 返却されるレンダーターゲットのハンドル。無効なら何もしない。
    FBZZ_GRAPHICS_API void OnRenderTargetReleased(ResourceHandle<RenderTargetTag> target) override;
    /// @brief ビューの描画の準備として、ビューごとの資源 (G バッファの材質 CB・局所光源バッファ・フロクセルの散乱ボリュームの向き) を毎フレーム整える。
    /// @param[in,out] view 整える対象のビューの資源。
    /// @note 共有の持ち主 (影・Deferred・反射プローブ・共通資源・空) もここで作っておく。ビューの描画計画は持ち主を作らずに引くため。
    FBZZ_GRAPHICS_API void PrepareViewResources(RenderViewResources& view);
private:
    /// @return CreateResources で覚えた Manager。持ち主として登録される前には呼ばない。
    [[nodiscard]] ResourceManager& Manager() const { return *m_resources; }

    ResourceManager* m_resources = nullptr; ///< 登録先の Manager。CreateResources で設定し、Manager の破棄まで有効。非所有。
    std::unordered_map<uint32_t, RenderViewResources> m_views;  ///< ビュー番号からビュー別資源への対応。
    bool m_experimentalFeaturesEnabled = false; ///< ホストが当該セッションで実験機能を許可したか。変わったときに拡張の準備を捨てる。
};
}
