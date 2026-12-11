/// @file    FiberRenderResources.cpp
/// @brief   繊維パスの共有資源の取得・葉のインデックス・シェーダーの解決・速度パス用の変形履歴の更新。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "FiberRenderInternal.hpp"
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/RHI/Geometry/FiberGeometry.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/ScreenSpaceOcclusionReads.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <limits>
namespace fbzz::renderer::fiber_detail {

FiberResources& GetFiberResources(ResourceManager& resources)
{
    // 繊維描画の共有資源 (FiberResources) を取り出して返す。初回は作られる。ついでに古い変形履歴を掃除する。
    auto& cache = resources.Lifetime().AcquireOwnedSystem<FiberResources>();
    // 120 フレーム以上更新されていない履歴を消す。画面に出なくなった繊維の履歴が溜まり続けないようにするため。
    std::erase_if(cache.histories, [&](const auto& item) { return resources.Lifetime().FrameStamp() > item.second.m_frame && resources.Lifetime().FrameStamp() - item.second.m_frame > 120; });
    return cache;
}

ResourceHandle<BufferTag> GetFiberBladeIndexBuffer(FiberResources& cache, uint32_t segments)
{
    // 分割数 segments (1〜6) に対応する葉のインデックスバッファを返す。配列は 0 始まりなので 1 引く。
    return cache.m_bladeIndices[segments - 1u];
}

/// @note 失敗したパスは 1 フレーム 1 回だけ再試行する。ファイル修正後の復帰とログの連打防止を両立する。
renderer::ResourceHandle<renderer::ShaderTag> GetFiberShader(FiberResources& cache, renderer::ResourceManager& resources,
                                                             FiberPassMode mode, FiberShape shape, bool skinned,
                                                             const FiberAppearance* appearance)
{
    // 素材が専用シェーダーを持っていれば優先する。ひれは「殻用の素材がハイブリッド対応のとき」だけ専用のひれ用組を使う。
    // モード (色・GBuffer など)・形 (殻・ひれ・葉)・スキニングの有無に合うシェーダーを返す。
    // 素材 (appearance) が専用シェーダーを持てばそれを優先し、なければ Assets/Shaders/Fiber の標準シェーダーを読み込んで使い回す。
    if (appearance) {
        const auto& family = shape == FiberShape::FIN && appearance->geometry == ShaderVertexContract::FIBER_SHELL
            && appearance->supportsHybrid ? appearance->finShaders : appearance->shaders;
        const auto handle = family[static_cast<size_t>(mode) * 2 + (skinned ? 1 : 0)];
        if (handle.IsValid() && resources.Get(handle)) {
            return handle;
        }
    }
    // 標準シェーダーのファイル名は「Fiber + 形 + Skinned + モード名.hlsl」で組み立てる。ここは名前の部品の表。
    constexpr const char* SHAPES[]{"Shell", "Fin", "Blade"};
    constexpr const char* SUFFIXES[]{"", "GBuffer", "Velocity", "Shadow", "Selection"};
    // モード × 形 × スキニング有無ごとに 1 つ、読み込み結果を覚えておくスロット。毎フレーム読み込み直さないための表。
    auto& slot = cache.m_shaders[(static_cast<size_t>(mode) * 3 + static_cast<size_t>(shape)) * 2 + (skinned ? 1 : 0)];
    if (slot.m_handle.IsValid() && resources.Get(slot.m_handle)) {
        return slot.m_handle;
    }
    // 同じフレームで一度失敗していれば再試行しない。上の @note のとおり、ログの連打を防ぐ。
    if (slot.m_attempt == resources.Lifetime().FrameStamp()) {
        return {};
    }
    // 今フレームで読み込みを試したことを記録してから読み込む。
    slot.m_attempt = resources.Lifetime().FrameStamp();
    slot.m_handle = resources.Shaders().Load(std::string("Assets/Shaders/Fiber/Fiber") + SHAPES[static_cast<int>(shape)]
        + (skinned ? "Skinned" : "") + SUFFIXES[static_cast<int>(mode)] + ".hlsl");
    return slot.m_handle;
}
FiberMotionHistory& AdvanceFiberHistory(FiberResources& cache, const RenderFiberInput& input, const ViewCore& core,
    const FiberFrameCB& frame, uint64_t surfaceKey) {
    const math::Matrix4& world = input.object.world;
    const FiberMaterialSettings& settings = input.material;
    // 履歴はビュー (描画先の速度ターゲット) ごとに分ける。同じ繊維が複数のカメラから描かれても、前フレームの値が混ざらないようにする。
        // 速度パス用に、繊維の「前フレームの変形状態」を保管した履歴を 1 フレーム進めて返す。
        // 風・時刻・長さなど変形を決める値を今フレームぶんとして渡し、履歴側が前フレームの値を内部に保持する。
    const auto target = core.Res().Target(resname::VELOCITY);
    const uint64_t key = (static_cast<uint64_t>(target.gen) << 32) | target.id;
    const uint64_t stamp = core.PassInputs().frameStamp;
    // 繊維の識別子・ビュー・表面の 3 つ組をキーに履歴を探し、無ければ新しく作る。
    auto it = cache.histories.try_emplace({input.identity, key, surfaceKey}).first;
    auto& history = it->second;
    // 今フレームの変形に効く値 (ワールド行列・風・時刻・乱流・長さ・曲がり方・層数) を詰める。履歴側はこれと前回分を比べて速度を作る。
    renderer::FiberDeformationState state;
    state.m_world = world;
    state.m_wind = frame.m_wind;
    state.m_time = frame.m_time;
    state.m_turbulence = frame.m_turbulence;
    state.m_pulseFrequency = frame.m_pulseFrequency;
    state.m_length = settings.m_length;
    state.m_windResponse = settings.m_windResponse;
    state.m_maxBend = settings.m_maxBend;
    state.m_gravityBend = settings.m_gravityBend;
    state.m_mode = static_cast<int>(input.settings.m_mode);
    state.m_shellCount = static_cast<int>(frame.m_shellCount);
    // 今フレームの状態を履歴へ渡す。これ以前の状態が「前フレーム」として残る。
    history.Advance(stamp, state);
    return history;
}

} // namespace fbzz::renderer::fiber_detail
