/// @file    MeshRenderer.hpp
/// @brief   メッシュ参照と表示フラグを持つコンポーネント。
/// @author  Hasegawa Jin
/// @date    2026-05-21
///
/// @note RenderSystem が Transform と組み合わせて DrawCall を発行する。
/// @note GPU リソースは ResourceHandle / shared asset 側に所有させる。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>

namespace fbzz::renderer {
struct Mesh;
}

namespace fbzz::scene {

struct DirectLightmapRuntime;

/// @brief メッシュを描画する Component。メッシュと有効状態の参照を持ち、描画側が参照する。
struct MeshRenderer {
    __declspec(property(get=GetMesh, put=SetMesh)) renderer::Mesh* mesh; ///< 現在使うメッシュへの非所有参照。
    __declspec(property(get=IsEnabled, put=SetEnabled)) bool enabled; ///< このレンダラーを描画に使うか。
    /// @brief 現在使うメッシュを返す。
    renderer::Mesh* GetMesh() const { return m_binding.mesh; }
    /// @brief 描画が有効か返す。
    bool IsEnabled() const { return m_binding.enabled; }
    /// @brief メッシュを差し替える。観測済みで値が変わるなら影の境界の版を進める。
    /// @param[in] value 新しいメッシュ。
    /// @return 設定後のメッシュ。
    renderer::Mesh* SetMesh(renderer::Mesh* value) { return m_binding.Assign(m_binding.mesh, value); }
    /// @brief 描画の有効状態を設定する。観測済みで値が変わるなら影の境界の版を進める。
    /// @param[in] value 有効にするなら true。
    /// @return 設定後の値。
    bool SetEnabled(bool value) { return m_binding.Assign(m_binding.enabled, value); }

    /// @note このレンダラーのメッシュ参照と有効状態を影の境界に使った後は変更を通知する。
    void ObserveShadowBounds() { m_binding.observed = true; }
    /// @brief 影の境界に使うメッシュ参照と有効状態の変更の版を返す。
    [[nodiscard]] static FBZZ_ENGINE_API uint64_t ShadowBindingRevision();
    bool lodVisible = true; ///< LODSystem 専用のランタイム可視性。enabled と分離してユーザー設定を保持する。
    /// @note LOD クロスフェード中のディザしきい値。LODSystem が毎フレーム書き、
    /// @note 描画パスが PerObjectCB へ転送する。0 = 遷移していない。
    float lodDither = 0.0f;
    /// @note シャドウマップへ影を落とすか。
    /// @note ShadowPass はシーンを光源視点でもう一度描くため、影に寄与しないオブジェクトを
    /// @note 外すだけで描画量が減る。既定 true で従来と同じ見た目を保つ。
    bool castShadows = true;
    bool bakeStaticShadow = false; ///< 不変な不透明メッシュだけを方向ライトの静的影ベイクに含める。

    /// @note 指定例は `primitive:cube`、`primitive:sphere`、`models/foo.fbx:0`。
    std::string meshPath;
    std::string directLightmap; ///< 保存済みの直接照度アトラス対応表へのアセット参照。
    std::shared_ptr<DirectLightmapRuntime> lightmapRuntime; ///< 抽出時に構成する GPU 入力と対応表のキャッシュ。

    /// @note meshPath を書き換えたので mesh を引き直してほしい、という要求。
    /// @note RuntimeMeshSystem が Phase::LateUpdate で処理して false へ戻す。シーンへは保存しない。
    /// @note mesh の解決には ResourceManager が要るが、SystemContext がそれを持つのは LateUpdate だけ。
    /// @note フラグが無いと文字列だけ変わって形が変わらず、実行中の差し替えが黙って効かない。
    bool meshPathDirty = false;

    /// @note VelocityPass だけが読み書きする。シーンへは保存しない。
    ///
    /// @note Scene View / Game View は同じエンジンフレーム内で VelocityPass を 2 回実行する。
    /// @note 1 枚だと 1 回目の更新で「前フレーム」が上書きされ 2 回目の速度が必ず 0 になるため、
    /// @note エンジンフレームが変わったときだけ snapshot を prev へ送る。
    math::Matrix4 prevWorldMatrix     = math::Matrix4::Identity(); ///< 今フレームが「前」として使う値
    math::Matrix4 worldMatrixSnapshot = math::Matrix4::Identity(); ///< 次フレームの prevWorldMatrix
    std::uint64_t prevWorldFrame      = (std::numeric_limits<std::uint64_t>::max)(); ///< prevWorldMatrix を最後に更新したエンジンフレーム番号。未更新は最大値。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Mesh Renderer"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        bool enabledValue = enabled;
        r.Field("enabled", enabledValue);
        enabled = enabledValue;
        r.Field("castShadows", castShadows);
        r.Field("bakeStaticShadow", bakeStaticShadow);
        r.Field("meshPath",    meshPath);
        r.Field("directLightmap", directLightmap);
    }

private:
    /// @brief 描画の有効状態とメッシュ参照の束。変更を影の境界計算へ知らせる。
    struct Binding {
        /// @brief 既定の状態で作る。
        Binding() = default;
        /// @brief 値をコピーする。観測済みの印は引き継がない。
        /// @param[in] other コピー元。
        Binding(const Binding& other) : mesh(other.mesh), enabled(other.enabled) {}
        /// @brief 値をコピーする。観測済みの印は引き継がず、変更は版に反映する。
        /// @param[in] other コピー元。
        /// @return 自身への参照。
        Binding& operator=(const Binding& other)
        {
            Assign(mesh, other.mesh);
            Assign(enabled, other.enabled);
            return *this;
        }

        /// @brief 値を書き換え、観測済みで値が変わるなら影の境界の版を進める。
        /// @param[in,out] destination 書き換える値。
        /// @param[in] value 新しい値。
        /// @return 書き換え後の値。
        template<typename T>
        T Assign(T& destination, T value)
        {
            if (observed && destination != value) {
                AdvanceShadowBindingRevision();
            }
            destination = value;
            return destination;
        }

        renderer::Mesh* mesh = nullptr; ///< 現在使うメッシュへの非所有参照。
        bool enabled = true; ///< このレンダラーを描画に使うか。
        bool observed = false; ///< このレンダラーを影の境界計算に使ったか。
    };
    /// @brief 影の境界計算へ使われた描画の変更を知らせる版番号を進める。
    static FBZZ_ENGINE_API void AdvanceShadowBindingRevision();
    Binding m_binding; ///< 描画の有効状態とメッシュ参照。
};

}
