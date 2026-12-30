/// @file    DX12IblBaker.hpp
/// @brief   キャプチャ済み環境キューブをirradiance/prefilterへGPU畳み込みする。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/IRenderResourceOperations.hpp>

#include <cstdint>
#include <d3d12.h>
#include <memory>
#include <string_view>
#include <vector>

namespace fbzz::renderer {

class DX12Context;
class DX12PsoCache;
class DX12RenderTarget;
class DX12StateTracker;
class DX12Texture;
class DX12UploadArena;
class DX12Shader;

class DX12IblBaker final {
public:
    FBZZ_GRAPHICS_API DX12IblBaker(DX12Context* context, DX12StateTracker* tracker,
                 DX12PsoCache* psoCache, DX12UploadArena* uploadArena);
    FBZZ_GRAPHICS_API bool Convolve(DX12RenderTarget& environment, const SkyLightBakeParams& params,
                  std::unique_ptr<DX12Texture>& irradiance,
                  std::unique_ptr<DX12Texture>& prefilter);

private:
    struct CubeOutput;
    FBZZ_GRAPHICS_API bool EnsureShaders();
    /// @brief 畳み込みの出力先のキューブマップと、面・ミップごとの UAV を作る。
    /// @param[in] name 調査道具に出す名前。
    /// @param[in] size 1 面の辺の長さ [px]。
    /// @param[in] mipCount ミップの段数。
    /// @param[out] output 作った出力先。失敗したときは途中までの状態が残る。
    /// @return 作れたら true。
    FBZZ_GRAPHICS_API bool CreateOutput(std::string_view name, uint32_t size, uint32_t mipCount, CubeOutput& output);
    FBZZ_GRAPHICS_API bool DispatchIrradiance(DX12RenderTarget& environment, CubeOutput& output);
    FBZZ_GRAPHICS_API bool DispatchPrefilter(DX12RenderTarget& environment, CubeOutput& output, uint32_t sampleCount);

    /// @brief 一時ビューを bindless 枠へ発行し、後で返せるよう控えておく。
    /// @note 面ごと・mip ごとの UAV は自前のリソースが持てる添字ではない (同じリソースの
    /// @note       別スライスを指すビュー) ので、ベイクの間だけ枠を借りる。
    FBZZ_GRAPHICS_API uint32_t PublishTransient(D3D12_CPU_DESCRIPTOR_HANDLE source);
    /// @brief PublishTransient で借りた枠をすべて返す。Convolve の出口で必ず呼ぶ。
    FBZZ_GRAPHICS_API void ReleaseTransients();

    DX12Context* m_context = nullptr;  ///< 所有しない DX12 コンテキスト。
    DX12StateTracker* m_tracker = nullptr;  ///< 所有しないリソース状態トラッカー。
    DX12PsoCache* m_psoCache = nullptr;  ///< 所有しない PSO キャッシュ。
    DX12UploadArena* m_uploadArena = nullptr;  ///< 所有しないアップロードアリーナ。
    std::unique_ptr<DX12Shader> m_irradianceShader;  ///< 放射照度の畳み込みシェーダー。
    std::unique_ptr<DX12Shader> m_prefilterShader;  ///< 鏡面プリフィルターのシェーダー。
    /// @note ベイク中だけ借りている bindless 枠。Convolve の出口でまとめて返す。
    std::vector<uint32_t> m_transientBindless;

    /// @note 読み込み失敗を報告済みか。失敗しても毎フレーム再試行するため、
    /// @note これが無いと同じエラーで Console が埋まって他のログが押し出される。
    bool m_shaderFailureReported = false;
};

} // namespace fbzz::renderer
