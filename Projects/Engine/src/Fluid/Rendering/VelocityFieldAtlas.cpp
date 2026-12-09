/// @file    VelocityFieldAtlas.cpp
/// @brief   速度場 PNG を固定解像度タイルへリサンプルし、1 枚の Texture3D へ積む。
/// @author  Hasegawa Jin
/// @date    2026-09-11
#include <Engine/Fluid/Rendering/VelocityFieldAtlas.hpp>

#include <Fluid/Fields/VectorFieldAsset.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <cmath>
#include <memory>
#include <unordered_map>
#include <vector>

namespace fbzz::asset {
namespace {

constexpr uint32_t kTile      = VelocityFieldAtlas::kTileResolution;
constexpr size_t   kTileTexels = static_cast<size_t>(kTile) * kTile * kTile;

struct AtlasState {
    AtlasState() = default;
    AtlasState(const AtlasState&) = delete;
    AtlasState& operator=(const AtlasState&) = delete;
    ~AtlasState()
    {
        auto* owner = renderer::ResourceLifetime::FindOwner(ownerInstanceId);
        if (!owner || !epoch.IsCurrent(*owner)) {
            return;
        }
        owner->Release(texture);
        for (const auto& entry : retired) {
            owner->Release(entry.texture);
        }
    }
    uint64_t ownerInstanceId = 0;
    renderer::ResourceEpoch epoch; ///< 作成時の ResourceManager の世代。
    /// @brief 常駐表。キーは «その場の実体»。AssetStore のスロットは読み込み中は動かないので、
    /// @brief ポインタで引ける。プロジェクトを切り替えたら Reset() で丸ごと捨てる。
    std::unordered_map<const fluid::VectorFieldAsset*, int> tiles;
    std::vector<uint8_t> staging; ///< アトラス全体の CPU 側の写し。タイルが増えるたびにここから作り直す。
    renderer::ResourceHandle<renderer::TextureTag> texture;
    uint32_t tileCount = 0;
    bool unsupported = false; ///< 3D テクスチャを作れないバックエンドで毎フレーム試さないための一度きりの印。

    /// @brief 作り直しで古くなったハンドル。**すぐには解放しない**。
    /// @note ResourceManager::Release は即座に D3D オブジェクトを壊す。DX12 では前フレームの
    /// @note コマンドリストがまだそのテクスチャを読んでいる可能性があり、即時解放は
    /// @note use-after-free になるため、数フレーム持ち越してから捨てる。
    struct Retired {
        renderer::ResourceHandle<renderer::TextureTag> texture;
        uint64_t frame;
    };
    std::vector<Retired> retired;
};

auto& States()
{
    static std::vector<std::unique_ptr<AtlasState>> states;
    return states;
}

/// @note 他の Manager や Reset 前のハンドルを返さず、退役資源も新しい所有者へ解放しない。
AtlasState& State(renderer::ResourceManager& resources)
{
    auto& states = States();
    std::erase_if(states, [](const auto& state) {
        auto* owner = renderer::ResourceLifetime::FindOwner(state->ownerInstanceId);
        return !owner || !state->epoch.IsCurrent(*owner);
    });
    for (auto& state : states)
        if (state->ownerInstanceId == resources.GetInstanceId()) {
            return *state;
        }
    auto state = std::make_unique<AtlasState>();
    state->ownerInstanceId = resources.GetInstanceId();
    state->epoch = resources.Lifetime().CurrentEpoch();
    states.push_back(std::move(state));
    return *states.back();
}

/// @brief 場を 1 タイルぶんのバイト列へ詰める。
/// @brief NormalizeVectorField が取り込み時に解像度も量子化も済ませているので、ここは詰め替えだけ。
/// @note «GPU に載せた瞬間に CPU の軌跡も変わる» を避けるため、形を変える操作は
/// @note 取り込みの 1 か所に閉じてある。
void EncodeTile(const fluid::VectorFieldAsset& field, std::vector<uint8_t>& outTexels)
{
    outTexels.assign(kTileTexels * 4, 0);
    const size_t count = (std::min)(field.data.size(), kTileTexels);
    for (size_t i = 0; i < count; ++i) {
        outTexels[i * 4 + 0] = fluid::EncodeVectorFieldByte(field.data[i].x, field.maxMagnitude);
        outTexels[i * 4 + 1] = fluid::EncodeVectorFieldByte(field.data[i].y, field.maxMagnitude);
        outTexels[i * 4 + 2] = fluid::EncodeVectorFieldByte(field.data[i].z, field.maxMagnitude);
        outTexels[i * 4 + 3] = 255;
    }
}

/// @brief staging から Texture3D を作り直す。古いハンドルは retire へ回す。
void RebuildTexture(AtlasState& state, renderer::ResourceManager& resources)
{
    if (state.texture.IsValid()) {
        state.retired.push_back({ state.texture, Time::frameCount });
    }

    const uint32_t depth = (std::max)(state.tileCount, 1u) * kTile;
    state.texture = resources.Textures().Create3D(state.staging.data(), kTile, kTile, depth);
    if (!state.texture.IsValid()) {
        state.unsupported = true;
        FBZZ_LOG_WARN("VelocityFieldAtlas: cannot create the 3D texture. "
                      "Velocity fields only take effect in CPU simulation");
    }
}

/// @brief 数フレーム前に外したテクスチャを解放する。
void FlushRetired(AtlasState& state, renderer::ResourceManager& resources)
{
    // 3 フレーム。DX12 のフレームバッファリング (最大 2) より 1 つ多く取る。
    constexpr uint64_t kRetireDelay = 3;
    state.retired.erase(
        std::remove_if(state.retired.begin(), state.retired.end(),
                       [&](const AtlasState::Retired& entry) {
                           if (Time::frameCount < entry.frame + kRetireDelay) {
                               return false;
                           }
                           resources.Release(entry.texture);
                           return true;
                       }),
        state.retired.end());
}

} // namespace

int VelocityFieldAtlas::Acquire(const fluid::VectorFieldAsset& field, renderer::ResourceManager& resources)
{
    AtlasState& state = State(resources);
    FlushRetired(state, resources);

    if (state.unsupported || field.Empty()) {
        return -1;
    }

    if (const auto found = state.tiles.find(&field); found != state.tiles.end()) {
        return found->second;
    }

    if (state.tileCount >= kMaxTiles) {
        // 追い出しは実装しない。使われなくなった場を判定するには «誰が参照しているか» が
        // 要り、力場は毎フレーム組み直されるので «今フレーム使われた» しか分からない。
        // 64 枚を超える構成は演出の作り方のほうを見直すべき数字なので、はっきり落とす。
        FBZZ_LOG_WARN("VelocityFieldAtlas: at most %u velocity fields can be resident. "
                      "Further fields have no effect", kMaxTiles);
        return -1;
    }

    const int tile = static_cast<int>(state.tileCount);
    std::vector<uint8_t> texels;
    EncodeTile(field, texels);

    state.staging.resize(static_cast<size_t>(state.tileCount + 1) * kTileTexels * 4);
    std::copy(texels.begin(), texels.end(),
              state.staging.begin() + static_cast<std::ptrdiff_t>(
                  static_cast<size_t>(tile) * kTileTexels * 4));
    ++state.tileCount;

    RebuildTexture(state, resources);
    if (!state.texture.IsValid()) {
        return -1;
    }

    state.tiles.emplace(&field, tile);
    return tile;
}

renderer::ResourceHandle<renderer::TextureTag>
VelocityFieldAtlas::Texture(renderer::ResourceManager& resources)
{
    AtlasState& state = State(resources);
    if (state.texture.IsValid()) {
        return state.texture;
    }

    // 場が 1 枚も無いときの 1x1x1。CS は tile < 0 で読まないので中身は何でもよいが、
    // **束縛されていること** が要る (DX12 の null ディスクリプタは Texture2D 固定で、
    // Texture3D を宣言したスロットを空にすると次元が食い違う)。
    if (!state.unsupported && state.tileCount == 0) {
        // 復元すると 0 になる値
        const uint8_t empty[4] = { 128, 128, 128, 255 };
        state.texture = resources.Textures().Create3D(empty, 1, 1, 1);
        if (!state.texture.IsValid()) {
            state.unsupported = true;
        }
    }
    return state.texture;
}

void VelocityFieldAtlas::Invalidate(renderer::ResourceManager& resources)
{
    State(resources);
    // アセットの置換は全ビューに共通なので、生存中の全所有者へ無効化を伝える。
    for (auto& owned : States()) {
        AtlasState& state = *owned;
        auto& owner = *renderer::ResourceLifetime::FindOwner(state.ownerInstanceId);
        if (state.tiles.empty() && !state.texture.IsValid()) {
            continue;
        }

        // テクスチャは «すぐには» 捨てない。前フレームのコマンドリストがまだ読んでいる
        // 可能性があり、即時解放は use-after-free になる (RebuildTexture と同じ理由)。
        if (state.texture.IsValid()) {
            state.retired.push_back({ state.texture, Time::frameCount });
        }
        FlushRetired(state, owner);

        state.tiles.clear();
        state.staging.clear();
        state.texture = {};
        state.tileCount = 0;
        // unsupported は «このバックエンドで 3D テクスチャを作れない» という事実で、
        // アセットの差し替えでは変わらない。落とすと毎回作り直しを試みることになる。
    }
}

void VelocityFieldAtlas::Reset()
{
    States().clear();
}

namespace {

/// @brief AssetManager の速度場アセット寿命通知を受ける。Assets は Fluid を include しないため、こちらから登録する。
/// @note UnloadAll の Reset と、速度場 PNG のホットリロードの Invalidate を従来と同じ位置で呼ぶ。
/// @note AssetManager 側の保持先は定数初期化なので、静的初期化の順序に依存しない。
[[maybe_unused]] const bool s_registeredWithAssetManager = [] {
    AssetManager::SetVectorFieldObserver({
        .onUnloadAll = &VelocityFieldAtlas::Reset,
        .onReloaded  = &VelocityFieldAtlas::Invalidate,
    });
    return true;
}();

} // namespace

} // namespace fbzz::asset
