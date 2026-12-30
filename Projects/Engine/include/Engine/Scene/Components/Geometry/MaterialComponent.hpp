/// @file    MaterialComponent.hpp
/// @brief   GameObject が参照する .mat マテリアルアセットと GPU Material キャッシュ。
/// @author  Hasegawa Jin
/// @date    2026-05-24
#pragma once

#include <Engine/Api.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/RHI/Commands/RenderLayer.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <algorithm>
#include <array>
#include <cassert>
#include <limits>
#include <utility>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::scene {

/// @brief 編集中の可変データを、公開済みの不変スロットスナップショットから独立して所有する。
struct MaterialSlotAuthoring {
    asset::AssetHandle<asset::MaterialAsset> materialAsset; ///< 明示的に割り当てた MaterialAsset。有効なら materialPath の解決結果より優先する。
    std::string materialPath; ///< 材質 (.mat) のパス。
    std::unordered_map<std::string, std::vector<float>> paramOverrides; ///< パラメーター名ごとの float 上書き値。共有の .mat は変えない。
    std::unordered_map<std::string, std::vector<int64_t>> integerParamOverrides; ///< パラメーター名ごとの整数の上書き値。
    std::unordered_map<std::string, std::string> textureOverrides; ///< テクスチャスロット名ごとの上書きパス。
    bool hasBlendModeOverride = false; ///< blendModeOverride を使うか。
    renderer::BlendMode blendModeOverride = renderer::BlendMode::OPAQUE_BLEND; ///< .mat のブレンドモードに代えて使う値。
    bool hasDoubleSidedOverride = false; ///< doubleSidedOverride を使うか。
    bool doubleSidedOverride = false; ///< .mat の両面描画に代えて使う値。
    bool hasRenderQueueOverride = false; ///< renderQueueOverride を使うか。
    int32_t renderQueueOverride = renderer::RenderQueue::GEOMETRY; ///< .mat のレンダーキューに代えて使う値。
    bool hasPresentationDefaults = false; ///< Sprite / Line などの描画用の既定値を持つか。
    bool hasPresentationMaterialOverride = false; ///< .mat を明示的に割り当て済みか。true の間は描画用の既定値の更新で materialPath を書き換えない。
    std::unordered_map<std::string, std::vector<float>> presentationParamDefaults; ///< 描画用に与える既定のパラメーター値。
    std::unordered_map<std::string, std::string> presentationTextureDefaults; ///< 描画用に与える既定のテクスチャパス。
    bool presentationDoubleSided = true; ///< 描画用の既定の両面描画。
    int32_t presentationRenderQueue = renderer::RenderQueue::TRANSPARENT_QUEUE; ///< 描画用の既定のレンダーキュー。
    /// @note = default にしない。float を持つ辞書は std::vector<float> の == ではなくビット単位の MaterialAuthoringFloatMapsEqual で比べ、ゼロの符号や NaN ペイロードも区別する。
    bool operator==(const MaterialSlotAuthoring& other) const
    {
        return materialAsset == other.materialAsset && materialPath == other.materialPath
            && asset::detail::MaterialAuthoringFloatMapsEqual(paramOverrides, other.paramOverrides)
            && integerParamOverrides == other.integerParamOverrides && textureOverrides == other.textureOverrides
            && hasBlendModeOverride == other.hasBlendModeOverride && blendModeOverride == other.blendModeOverride
            && hasDoubleSidedOverride == other.hasDoubleSidedOverride && doubleSidedOverride == other.doubleSidedOverride
            && hasRenderQueueOverride == other.hasRenderQueueOverride && renderQueueOverride == other.renderQueueOverride
            && hasPresentationDefaults == other.hasPresentationDefaults
            && hasPresentationMaterialOverride == other.hasPresentationMaterialOverride
            && asset::detail::MaterialAuthoringFloatMapsEqual(presentationParamDefaults, other.presentationParamDefaults)
            && presentationTextureDefaults == other.presentationTextureDefaults
            && presentationDoubleSided == other.presentationDoubleSided && presentationRenderQueue == other.presentationRenderQueue;
    }
};

namespace material_detail {
struct EffectiveMaterialTemplate;
struct SlotRenderCache;
class EffectiveMaterialCache;
}

/// @note 一時バインディングは設定スナップショットやシーンの複製に含めない。資源 ID でリセットとハンドル再利用を識別する。
struct RuntimeMaterialTexture {
    renderer::ResourceHandle<renderer::TextureTag> texture; ///< 割り当てた実行時テクスチャ。
    renderer::ResourceEpoch resourceEpoch; ///< 割り当て時の ResourceManager と世代。
    std::string propertyName; ///< 割り当て先のマテリアルプロパティ名。
};

/// @note スロット設定は非公開。実行時の Material は単独所有し、同期のたびに更新する。
struct MaterialSlot {
public:
    using AuthoringState = asset::detail::MaterialAuthoringState<MaterialSlotAuthoring>;
    using AuthoringSnapshot = AuthoringState::Snapshot;
    using AuthoringSnapshotPtr = AuthoringState::SnapshotPtr;
    using AuthoringEdit = AuthoringState::Edit;
    bool visible = true; ///< 現在の選択と有効条件は Sync や SlotAt ごとに評価するため、実効 CPU テンプレートには含めない。
    std::unique_ptr<renderer::Material> material; ///< 実行時の Material。スロットが単独で所有し、同期のたびに更新する。
    std::unordered_map<std::string, RuntimeMaterialTexture> runtimeTextureOverrides; ///< プロパティ名ごとの実行時テクスチャの上書き。設定スナップショットやシーンの複製に含めない。
    std::unordered_map<uint64_t, std::string> propertyNameCache; ///< プロパティ名のハッシュから名前を引くキャッシュ。
    std::unordered_map<uint64_t, uint8_t> propertyValidationCache; ///< プロパティ名のハッシュごとの検証結果のキャッシュ。
    const void* propertyValidationDescriptor = nullptr; ///< propertyValidationCache を作った時点のシェーダー記述子。変わると破棄する。非所有。

    /// @brief 既定の値で作る。
    MaterialSlot() = default;
    /// @brief スロットを破棄する。
    ~MaterialSlot() = default;
    /// @note コピーは設定値を引き継ぎ、編集とキャッシュ用の ID を新たに割り当てる。GPU 資源の所有権はコピーしない。
    MaterialSlot(const MaterialSlot& other)
        : visible(other.visible), material(other.material ? std::make_unique<renderer::Material>(other.material->CloneWithoutGpuResources()) : nullptr),
          propertyNameCache(other.propertyNameCache), m_authoring(other.m_authoring),
          m_resolvedAsset(other.GetMaterialAsset()), m_resolvedReferenceRevision(m_referenceRevision)
    {
        NotifyIfWaitingForAsset();
    }
    /// @brief 設定値をコピーする。編集とキャッシュ用の ID は新たに割り当て、GPU 資源は引き継がない。
    /// @param[in] other コピー元。
    /// @return 自身への参照。
    MaterialSlot& operator=(const MaterialSlot& other)
    {
        if (this != &other) {
            visible = other.visible;
            runtimeTextureOverrides.clear();
            m_effectiveTemplates = {};
            m_renderCache.reset();
            m_authoring = other.m_authoring;
            m_referenceRevision = m_referenceRevision == (std::numeric_limits<uint64_t>::max)() ? 1u : m_referenceRevision + 1u;
            m_resolvedAsset = other.GetMaterialAsset();
            m_resolvedReferenceRevision = m_referenceRevision;
            propertyNameCache = other.propertyNameCache;
            propertyValidationCache.clear();
            propertyValidationDescriptor = nullptr;
            material = other.material ? std::make_unique<renderer::Material>(other.material->CloneWithoutGpuResources()) : nullptr;
            NotifyIfWaitingForAsset();
        }
        return *this;
    }
    /// @brief 別のスロットの内容を引き取る。
    MaterialSlot(MaterialSlot&& other) noexcept
        : visible(other.visible), material(std::move(other.material)), runtimeTextureOverrides(std::move(other.runtimeTextureOverrides)), propertyNameCache(std::move(other.propertyNameCache)),
          propertyValidationCache(std::move(other.propertyValidationCache)),
          propertyValidationDescriptor(std::exchange(other.propertyValidationDescriptor, nullptr)),
          m_authoring(std::move(other.m_authoring)),
          m_resolvedAsset(std::exchange(other.m_resolvedAsset, {})),
          m_referenceRevision(std::exchange(other.m_referenceRevision, 1u)),
          m_resolvedReferenceRevision(std::exchange(other.m_resolvedReferenceRevision, 0u)),
          m_effectiveTemplates(std::move(other.m_effectiveTemplates)),
          m_renderCache(std::move(other.m_renderCache))
    {
        NotifyIfWaitingForAsset();
    }
    /// @brief 内容を引き取る。
    /// @param[in,out] other 引き取り元。
    /// @return 自身への参照。
    MaterialSlot& operator=(MaterialSlot&& other) noexcept
    {
        if (this != &other) {
            visible = other.visible;
            material = std::move(other.material);
            runtimeTextureOverrides = std::move(other.runtimeTextureOverrides);
            propertyNameCache = std::move(other.propertyNameCache);
            propertyValidationCache = std::move(other.propertyValidationCache);
            propertyValidationDescriptor = std::exchange(other.propertyValidationDescriptor, nullptr);
            m_authoring = std::move(other.m_authoring);
            m_resolvedAsset = std::exchange(other.m_resolvedAsset, {});
            m_referenceRevision = std::exchange(other.m_referenceRevision, 1u);
            m_resolvedReferenceRevision = std::exchange(other.m_resolvedReferenceRevision, 0u);
            m_effectiveTemplates = std::move(other.m_effectiveTemplates);
            m_renderCache = std::move(other.m_renderCache);
            NotifyIfWaitingForAsset();
        }
        return *this;
    }

    /// @brief 制作データの現在のスナップショットを返す。
    [[nodiscard]] AuthoringSnapshotPtr ReadAuthoring() const { return m_authoring.Read(); }
    /// @brief 制作データの現在のスナップショットの共有参照を、参照数を増やさずに見る。前に見たものと同じかを、毎フレーム比べる側が使う。
    /// @pre Authoring() と同じく、編集・再読込・コールバックをまたいで使わない。
    [[nodiscard]] const AuthoringSnapshotPtr& BorrowAuthoring() const { return m_authoring.Borrow(); }
    /// @pre 変更やコールバックをまたいで参照を使う場合は ReadAuthoring() の戻り値を保持すること。
    [[nodiscard]] const MaterialSlotAuthoring& Authoring() const
    {
        const auto* snapshot = m_authoring.View();
        static const MaterialSlotAuthoring empty;
        return snapshot ? snapshot->Data() : empty;
    }
    /// @brief 制作データの編集を始める。
    [[nodiscard]] AuthoringEdit BeginAuthoringEdit() { return m_authoring.BeginEdit(); }
    /// @brief 材質アセットのパスを返す。
    [[nodiscard]] const std::string& GetMaterialPath() const { return Authoring().materialPath; }
    /// @brief スロットが描画対象か返す。
    [[nodiscard]] bool IsVisible() const { return visible; }
    /// @brief 材質アセットのハンドルを返す。明示した指定が無ければパスから解決する。
    [[nodiscard]] asset::AssetHandle<asset::MaterialAsset> GetMaterialAsset() const
    {
        // 解決した結果はスロット自身が持ち、指定が変わると捨てる。持っている間は、制作データを読まずに返せる。
        if (m_resolvedReferenceRevision == m_referenceRevision && m_resolvedAsset.IsValid()) {
            return m_resolvedAsset;
        }
        return Authoring().materialAsset;
    }

    /// @brief 材質のパスがあるのに、まだ資産へ解決していないか。false なら SyncMaterialAsset は何もしない。
    /// @note 解決した結果はスロット自身が持つので、ほとんどの場合は制作データを読まずに答えられる。
    [[nodiscard]] bool NeedsMaterialAssetSync() const
    {
        if (m_resolvedReferenceRevision == m_referenceRevision && m_resolvedAsset.IsValid()) {
            return false;
        }
        const auto& values = Authoring();
        return !values.materialAsset.IsValid() && !values.materialPath.empty();
    }

    /// @brief 材質アセットの読み込みを待つスロットが生まれるたびに進む番号。全 Scene で共有する。
    /// @note 番号が同じ間は、前に調べたときに待っていなかったスロットは、いまも待っていない。
    [[nodiscard]] static FBZZ_ENGINE_API uint64_t WaitingReferenceRevision();

    /// @note エディターでの明示更新や再インポートでは、設定値を変更せず派生バインディングを無効化する。
    /// @pre 呼び出し中は所有者が生存すること。ネイティブ資源の解放は最後に行い、その後はメンバーに触れない。
    void InvalidateResolvedMaterialReference()
    {
        m_resolvedAsset = {};
        m_resolvedReferenceRevision = 0;
        m_referenceRevision = m_referenceRevision == (std::numeric_limits<uint64_t>::max)() ? 1u : m_referenceRevision + 1u;
        m_effectiveTemplates = {};
        m_renderCache.reset();
        propertyValidationCache.clear();
        propertyValidationDescriptor = nullptr;
        NotifyIfWaitingForAsset();
        material.reset();
    }

    /// @brief 材質パス (authoring の materialPath) の指す MaterialAsset を読み込み、解決済み参照として公開する。
    /// @return 解決済みの資産が使えるなら true。パスが空・読み込み失敗なら false。
    /// @note 作り直しの根拠: 明示の materialAsset が無く、解決済みの参照の版 (m_resolvedReferenceRevision) が現在の参照の版 (m_referenceRevision) と異なること。
    /// @note materialPath の変更 (SetMaterialPath) と InvalidateResolvedMaterialReference が版を進める。それ以外のフィールド変更では作り直さない。
    /// @note 呼び出しは更新の同期段 (RenderSystem の先頭の SyncRenderSceneState) と、書き込み・読み込みの直後に限る。描画抽出や取得関数の中からは呼ばない。
    /// @pre インポーターのコールバック中も、このスロットが生存しアドレスが変わらないこと。移動し得るスロットは MaterialComponent のインデックス指定で解決する。
    bool SyncMaterialAsset()
    {
        if (GetMaterialAsset().IsValid()) {
            return true;
        }
        const auto snapshot = ReadAuthoring();
        if (!snapshot || snapshot->Data().materialPath.empty()) {
            return false;
        }
        const auto revision = m_referenceRevision;
        const auto handle = asset::AssetManager::Load<asset::MaterialAsset>(snapshot->Data().materialPath);
        return PublishResolvedMaterialAsset(snapshot, revision, handle);
    }

    /// @note パスが変わった場合だけ、明示・遅延バインディングとネイティブ資源の検証状態を破棄する。
    void SetMaterialPath(std::string path)
    {
        if (GetMaterialPath() == path) {
            return;
        }
        auto edit = BeginAuthoringEdit();
        edit.Draft().materialPath = std::move(path);
        edit.Draft().materialAsset = {};
        CommitSetter(edit);
    }
    /// @brief スロットを描画するかを設定する。
    /// @param[in] visible false なら描画しない。
    void SetVisible(bool visible)
    {
        this->visible = visible;
    }

    /// @brief 演出用コンポーネントの既定のマテリアル値を設定する。ユーザーが上書き済みの項目は保つ。
    /// @param[in] path 既定のマテリアルのパス。
    /// @param[in] tint 既定の色 (RGBA)。
    /// @param[in] texture 既定のテクスチャのパス。
    /// @param[in] sortValue 既定の描画順の値。
    /// @param[in] receiveLighting 既定でライティングを受けるか。
    void SetPresentationDefaults(const std::string& path, const math::Vector4& tint,
        const std::string& texture, int64_t sortValue, bool receiveLighting)
    {
        auto edit = BeginAuthoringEdit();
        auto& values = edit.Draft();
        if (!values.hasPresentationDefaults && !values.materialPath.empty() && values.materialPath != path) {
            values.hasPresentationMaterialOverride = true;
        }
        if (!values.hasPresentationMaterialOverride && values.materialPath != path) {
            values.materialPath = path;
            values.materialAsset = {};
        }
        values.hasPresentationDefaults = true;
        values.presentationParamDefaults["albedo"] = {tint.x, tint.y, tint.z, tint.w};
        values.presentationParamDefaults["receiveLighting"] = {receiveLighting ? 1.0f : 0.0f};
        if (texture.empty()) {
            values.presentationTextureDefaults.erase("albedo");
        }
        else {
            values.presentationTextureDefaults["albedo"] = texture;
        }
        values.presentationDoubleSided = true;
        values.presentationRenderQueue = static_cast<int32_t>(std::clamp<int64_t>(
            static_cast<int64_t>(renderer::RenderQueue::TRANSPARENT_QUEUE) + sortValue, INT32_MIN, INT32_MAX));
        CommitSetter(edit);
    }

    /// @brief 有効なブレンドモードを返す。上書き、マテリアルアセットの順に採用する。
    renderer::BlendMode GetBlendMode() const
    {
        const auto& values = Authoring();
        if (values.hasBlendModeOverride) {
            return values.blendModeOverride;
        }
        const auto* source = asset::AssetManager::Get<asset::MaterialAsset>(GetMaterialAsset());
        return source ? source->Authoring().blendMode : renderer::BlendMode::OPAQUE_BLEND;
    }
    /// @brief 両面描画かを返す。上書き、演出の既定、マテリアルアセットの順に採用する。
    bool IsDoubleSided() const
    {
        const auto& values = Authoring();
        if (values.hasDoubleSidedOverride) {
            return values.doubleSidedOverride;
        }
        if (values.hasPresentationDefaults) {
            return values.presentationDoubleSided;
        }
        const auto* source = asset::AssetManager::Get<asset::MaterialAsset>(GetMaterialAsset());
        return source && source->Authoring().doubleSided;
    }
    /// @brief 有効な描画キューを返す。
    int32_t GetRenderQueue() const
    {
        const auto& values = Authoring();
        if (values.hasRenderQueueOverride) {
            return values.renderQueueOverride;
        }
        if (values.hasPresentationDefaults) {
            return values.presentationRenderQueue;
        }
        const auto* source = asset::AssetManager::Get<asset::MaterialAsset>(GetMaterialAsset());
        return source ? source->Authoring().renderQueue : renderer::RenderQueue::GEOMETRY;
    }
    /// @brief 有効なシェーダーのパスを返す。
    const std::string& GetShaderPath() const
    {
        static const std::string empty;
        const auto* source = asset::AssetManager::Get<asset::MaterialAsset>(GetMaterialAsset());
        return source ? source->Authoring().shaderPath : empty;
    }

private:
    /// @brief 材質アセットの読み込みを待つスロットが生まれたことを、同期段へ知らせる。
    static FBZZ_ENGINE_API void AdvanceWaitingReferenceRevision() noexcept;
    /// @brief 参照が入れ替わった直後に呼ぶ。読み込みを待つ状態なら同期段へ知らせる。
    void NotifyIfWaitingForAsset() const
    {
        if (NeedsMaterialAssetSync()) {
            AdvanceWaitingReferenceRevision();
        }
    }
    /// @note ここではインポーターやネイティブのコールバックを呼ばない。移動した所有者は取得し直した ID にだけ公開できる。
    bool PublishResolvedMaterialAsset(const AuthoringSnapshotPtr& expected, uint64_t referenceRevision,
        asset::AssetHandle<asset::MaterialAsset> handle)
    {
        const auto current = ReadAuthoring();
        if (!current || current->OwnerToken() != expected->OwnerToken() || referenceRevision != m_referenceRevision) {
            return false;
        }
        m_resolvedAsset = handle;
        m_resolvedReferenceRevision = referenceRevision;
        return handle.IsValid();
    }
    /// @brief 編集内容をコミットし、マテリアルの参照が変わったら実行時の上書きと解決結果を捨てる。
    /// @param[in,out] edit コミットする編集。
    /// @return コミットの結果。COMMITTED 以外なら何も変えない。
    asset::detail::MaterialAuthoringCommitResult CommitAuthoringEdit(AuthoringEdit& edit)
    {
        const auto previous = ReadAuthoring();
        const auto result = m_authoring.Commit(edit);
        if (result != asset::detail::MaterialAuthoringCommitResult::COMMITTED) {
            return result;
        }
        m_effectiveTemplates = {};
        const auto current = ReadAuthoring();
        if (!previous || previous->Data().materialPath != current->Data().materialPath
            || previous->Data().materialAsset != current->Data().materialAsset) {
            runtimeTextureOverrides.clear();
            InvalidateResolvedMaterialReference();
        }
        return result;
    }
    /// @note 即時設定は編集スレッドでコールバックなしに行う。競合は所有スレッドの契約違反を示す。
    void CommitSetter(AuthoringEdit& edit)
    {
        const auto result = edit.Commit(*this);
        assert(result != asset::detail::MaterialAuthoringCommitResult::CONFLICT);
        (void)result;
    }
    AuthoringState m_authoring; ///< 制作時の設定値の保持と、編集のコミットを行う状態。
    asset::AssetHandle<asset::MaterialAsset> m_resolvedAsset; ///< 解決済みのマテリアルアセット。参照が変わるまで使い回す。
    uint64_t m_referenceRevision = 1; ///< 参照を変えるたびに進む版番号。
    uint64_t m_resolvedReferenceRevision = 0; ///< m_resolvedAsset を解決したときの参照の版。m_referenceRevision と違えば再解決する。
    std::array<std::shared_ptr<const material_detail::EffectiveMaterialTemplate>, 2> m_effectiveTemplates; ///< 有効なマテリアルのテンプレートのキャッシュ。編集のたびに破棄する。
    std::shared_ptr<material_detail::SlotRenderCache> m_renderCache; ///< 描画の準備が次のフレームへ持ち越す結果。型の中身を公開しないためのポインターで、ほかのスロットとは共有しない。
    friend AuthoringEdit;
    friend class material_detail::EffectiveMaterialCache;
    friend struct MaterialComponent;
};

/// @note スロット 0 は基底の MaterialSlot。追加スロットには既存のサブメッシュ用フォールバックを適用する。
struct MaterialComponent : MaterialSlot {
public:
    /// @brief 既定の値で作る。
    MaterialComponent() = default;
    bool enabled = true; ///< 公開フラグは共通リフレクションとマネージド特性から直接読み取る。テンプレートのキャッシュ照合には使わない。
    std::vector<MaterialSlot> extraSlots; ///< 2 番目以降のスロット。スロット 0 は基底の MaterialSlot が担う。
    /// @brief コンポーネントが有効か返す。
    [[nodiscard]] bool IsEnabled() const { return enabled; }
    /// @brief コンポーネントの有効・無効を設定する。
    /// @param[in] enabled 有効にするなら true。
    void SetEnabled(bool enabled) { this->enabled = enabled; }
    /// @brief スロット数 (基本の 1 つと追加分) を返す。
    [[nodiscard]] size_t SlotCount() const { return 1u + extraSlots.size(); }
    /// @brief 添字のスロットを返す。0 は自身で、1 以上は追加スロット。
    /// @param[in] index スロットの添字。範囲外のときは自身を返す。
    /// @return スロットの参照。
    [[nodiscard]] MaterialSlot& RawSlotAt(size_t index)
    {
        if (index == 0 || index > extraSlots.size()) {
            return *this;
        }
        return extraSlots[index - 1u];
    }
    /// @brief 生の添字でスロットを返す。範囲外は基底のスロット。
    /// @param[in] index スロットの添字。
    [[nodiscard]] const MaterialSlot& RawSlotAt(size_t index) const
    {
        if (index == 0 || index > extraSlots.size()) {
            return *this;
        }
        return extraSlots[index - 1u];
    }
    /// @brief 描画に使うスロットを返す。マテリアルを持たない表示中のスロットは基底へ置き換える。
    /// @param[in] index スロットの添字。
    [[nodiscard]] MaterialSlot& SlotAt(size_t index)
    {
        MaterialSlot& slot = RawSlotAt(index);
        // 基底は置き換え先も自身なので、設定を読まずに返す。スロットが 1 つだけの物体が大半で、毎フレーム何度も引く。
        if (&slot == this) {
            return slot;
        }
        return !slot.IsVisible() || !slot.GetMaterialPath().empty() ? slot : *this;
    }
    /// @brief 描画に使うスロットを返す (const 版)。
    /// @param[in] index スロットの添字。
    [[nodiscard]] const MaterialSlot& SlotAt(size_t index) const
    {
        const MaterialSlot& slot = RawSlotAt(index);
        // 基底は置き換え先も自身なので、設定を読まずに返す。スロットが 1 つだけの物体が大半で、毎フレーム何度も引く。
        if (&slot == this) {
            return slot;
        }
        return !slot.IsVisible() || !slot.GetMaterialPath().empty() ? slot : *this;
    }
    /// @brief index 番のスロット (SlotAt の選択規則) の材質資産を同期する。根拠・呼び出し位置は MaterialSlot::SyncMaterialAsset と同じ。
    /// @param[in] index スロット番号。パスが空の追加スロットは本体スロットへ読み替える。
    /// @return 解決済みの資産が使えるなら true。
    /// @pre インポーターのコールバック中もコンポーネントは生存すること。スロット自体は移動・差し替えを許す。
    bool SyncMaterialAsset(size_t index = 0) { return SyncIndexedMaterialAsset(index, false); }
    /// @brief どれかのスロットの材質が、まだ資産へ解決していないか。false なら、どの添字の SyncMaterialAsset も何もしない。
    [[nodiscard]] bool AnySlotNeedsMaterialAssetSync() const
    {
        return NeedsMaterialAssetSync()
            || std::any_of(extraSlots.begin(), extraSlots.end(), [](const MaterialSlot& slot) { return slot.NeedsMaterialAssetSync(); });
    }
    /// @brief SyncMaterialAsset と同じ同期を RawSlotAt の選択規則で行う。マネージドの明示スロット指定とシリアライズが使う。
    /// @param[in] index 読み替えを行わないスロット番号。
    /// @return 解決済みの資産が使えるなら true。
    bool SyncRawMaterialAsset(size_t index) { return SyncIndexedMaterialAsset(index, true); }
    /// @brief スロット数を変更する。
    /// @param[in] count スロット数。基本の 1 つを含む。
    void ResizeSlots(size_t count) { extraSlots.resize(count > 0 ? count - 1u : 0u); }
    /// @brief 指定したスロットだけを表示にする。
    /// @param[in] index 表示するスロットの添字。負なら全スロットを表示する。
    void SetOnlyVisibleSlot(int index)
    {
        for (size_t slot = 0; slot < SlotCount(); ++slot) {
            RawSlotAt(slot).SetVisible(index < 0 || static_cast<size_t>(index) == slot);
        }
    }
    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Material"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] reflector 項目を登録する Reflector。
    void Reflect(IReflector& reflector)
    {
        std::string path = GetMaterialPath();
        reflector.Field("enabled", enabled);
        reflector.Field("materialPath", path);
        SetMaterialPath(std::move(path));
    }

private:
    /// @brief SyncMaterialAsset / SyncRawMaterialAsset の共通実体。参照の版が古いときだけ読み込み、結果を公開する。
    bool SyncIndexedMaterialAsset(size_t index, bool raw)
    {
        const auto existing = (raw ? RawSlotAt(index) : SlotAt(index)).GetMaterialAsset();
        if (existing.IsValid()) {
            return true;
        }
        const auto snapshot = (raw ? RawSlotAt(index) : SlotAt(index)).ReadAuthoring();
        if (!snapshot || snapshot->Data().materialPath.empty()) {
            return false;
        }
        const uint64_t revision = (raw ? RawSlotAt(index) : SlotAt(index)).m_referenceRevision;
        const auto handle = asset::AssetManager::Load<asset::MaterialAsset>(snapshot->Data().materialPath);
        // ロードで追加スロットが移動・差し替えされ得るため、ロード前のスロットのポインターや参照は保持しない。
        return (raw ? RawSlotAt(index) : SlotAt(index)).PublishResolvedMaterialAsset(snapshot, revision, handle);
    }
};

}
