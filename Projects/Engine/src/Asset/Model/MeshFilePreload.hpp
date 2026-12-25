/// @file    MeshFilePreload.hpp
/// @brief   まとめて使う .mesh を、共有ワーカーで先に読んでおく仕組み。
/// @author  Hasegawa Jin
/// @date    2026-12-25
/// @see Docs/design/asset-streaming.md «同期ロードの先読み»
#pragma once
#include "MeshFileDecoder.hpp"
#include <Engine/Api.hpp>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fbzz::asset::detail {

/// @brief 先に読んでおくアセットの参照。`Assets/` で始まらない参照は飛ばす。
struct MeshPreloadRequest {
    std::vector<std::string> meshes; ///< .mesh の参照。使う順に並べる。重複してよい。
    std::vector<std::string> instanceSets; ///< .meshinstances の参照。中身は渡さず、一度開いて読むだけにする。次に開くときの検査待ちが無くなる。
};

/// @brief 生きている間、同じスレッドの同期ロードへ、先に読み終えた .mesh を渡す。
/// @note シーンやプレハブは、数十から数百本の .mesh を 1 本ずつ読む。開くたびにウイルス対策の検査を待つので、並べて読むほど速い。
/// @note 入れ子にできる。外側が読んだ分は、内側が生きている間も受け取れる。
/// @note 参照の解決・ストアへの登録・GPU バッファの作成は、これまでどおり受け取った側が元の順番で行う。
class MeshFilePreload {
public:
    /// @param[in] request 読むファイルの参照。読み込み済みの .mesh は飛ばす。
    /// @pre AssetManager を使うスレッドから呼ぶこと。
    FBZZ_ENGINE_API explicit MeshFilePreload(const MeshPreloadRequest& request);
    /// @brief 始まっていない分をやめ、読んでいる最中のファイルが閉じるまで待つ。受け取り手のいない結果は捨てる。
    FBZZ_ENGINE_API ~MeshFilePreload();
    MeshFilePreload(const MeshFilePreload&) = delete;
    MeshFilePreload& operator=(const MeshFilePreload&) = delete;

    /// @brief 先に読んだ結果を受け取る。読んでいる最中なら、終わるまで待つ。
    /// @param[in] absPath 読むファイルのパス。大文字と小文字は区別しない。
    /// @return 頼んでいない、まだ始まっていない、もう渡した、途中で中断した場合は空。呼んだ側が自分で読む。
    [[nodiscard]] FBZZ_ENGINE_API static std::optional<DecodedMeshFile> Take(const std::string& absPath);

private:
    class Batch;
    std::shared_ptr<Batch> m_batch; ///< ワーカーと共有する仕事の表。読むものが無ければ null。
    MeshFilePreload* m_outer; ///< 1 つ外側の先読み。無ければ null。
};

} // namespace fbzz::asset::detail
