/// @file    SkinningPolicy.cpp
/// @brief   Skinning の実行方式と環境変数の解決を Graphics に閉じる。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include <Graphics/RHI/Geometry/SkinningPolicy.hpp>
#include "OwnedSkinningBatch.hpp"
#include <cstdlib>
#include <cstring>
namespace fbzz::renderer {
// スキニング (骨の動きに合わせて頂点を変形する処理) を、専用のバッチ (まとめ処理) で行うかどうかを返す。
// 判定の中身は OwnedSkinningBatch 側にあり、ここは窓口として結果を返すだけ。
bool UseOwnedSkinningBatch()
{
    return skinning_batch_detail::Enabled();
}

// スキニングの待ち時間を減らす最適化を使うかどうかを返す。
// 環境変数 FBZZ_SKINNING_WAIT_OPTIMIZATION が "0" のときだけ無効で、未設定または他の値なら有効。
// 不具合の切り分けで最適化だけを止められるようにするためのスイッチ。
bool UseSkinningWaitOptimization()
{
    const char* value = std::getenv("FBZZ_SKINNING_WAIT_OPTIMIZATION");
    return !value || std::strcmp(value, "0") != 0;
}
} // namespace fbzz::renderer
