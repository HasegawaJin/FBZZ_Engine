/// @file    OcclusionCuller.cpp
/// @brief   内接球の確定被覆だけを使う CPU 遮蔽判定のうち、投影・深度画像の検査・状態の初期化・AABB の判定。
/// @author  Hasegawa Jin
/// @date    2026-05-31
/// @note CPU ソフトウェアオクルージョンカリング。画面を 256x144 の小さな深度画像 (m_depth) で表し、不透明な大きい物体 (遮蔽物) の
/// @note 深度をそこへ書き込んでおき、あとから「この物体は手前の物に完全に隠れていないか」を調べて、隠れていれば描画を省く。
/// @note 1 フレームの流れでは、描画物の抽出 (CPU) の最中に、手前から奥の順に「検査 → (遮蔽物なら) 深度を登録」を繰り返す。
/// @note 深度は 0 (近クリップ面) 〜 1 (遠クリップ面) に正規化した値で、1 が最も遠い。
/// @note 方針は「見えるものを消さない」こと。遮蔽物は画素を確実に覆う部分だけ、しかも遠めの深度で登録し (過小評価)、
/// @note 検査される側は大きめの範囲で調べる (過大評価)。迷う場合はすべて「可視」にする。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/conservative-rasterization Conservative Rasterization (Underestimated: 画素を完全に覆う場合だけ塗る考え方)
#include "OcclusionCullerInternal.hpp"
#include <Math/Simd/Simd.hpp>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>


namespace fbzz::renderer {

namespace occlusion_detail {

bool ProjectPoint(const math::Vector3& vertex, const math::Matrix4& view, const math::Matrix4& projection,
    float nearZ, ProjectedPoint& point)
{
    // ワールド空間の点を、深度画像の画素座標 (x, y) とビュー空間の深度 (z) に変換する。
    // 近クリップ面より手前・カメラの後ろなど、正しく投影できない点は false を返す。
    // 手順: ビュー行列でカメラ基準の座標へ → 射影行列でクリップ座標へ → w で割って -1〜1 の範囲 (NDC) へ → 画素座標へ。

    // ビュー空間の位置と、クリップ空間の位置。
    const auto position = view * math::Vector4{vertex, 1};
    const auto clip = projection * position;
    // 数値が壊れている、近クリップ面より手前、または w が 0 以下 (カメラの後ろ) の点は投影できない。
    if (!std::isfinite(position.z) || position.z <= nearZ || !std::isfinite(clip.w) || clip.w <= 0) {
        return false;
    }
    // x と y を SSE の 2 レーンに入れて同時に計算する。順序はスカラー版 (w で割る → 1 を足す/引く → 0.5 倍 → 画面サイズ倍) と同じにして、結果を一致させる。
    // 画素の y は上向きが逆 (画面は上が 0) なので、y は 1 から引く (addsub が x は加算、y は減算にする)。
    const auto ratios = _mm_div_pd(_mm_set_pd(clip.x, clip.y), _mm_set1_pd(clip.w));
    const auto shifted = _mm_addsub_pd(_mm_set1_pd(1.0), ratios);
    const auto pixels = _mm_mul_pd(_mm_mul_pd(shifted, _mm_set1_pd(0.5)),
        _mm_set_pd(OcclusionCuller::kWidth, OcclusionCuller::kHeight));
    point = {_mm_cvtsd_f64(_mm_unpackhi_pd(pixels, pixels)), _mm_cvtsd_f64(pixels), position.z};
    return std::isfinite(point.x) && std::isfinite(point.y);
}

/// @note 4 頂点をレーンへ並べ、各成分の積・加算順は Matrix4::operator* と揃える。
/// @see Docs/design/math-simd.md SSE4.1 と非 FMA の演算順。
unsigned ProjectBoxPlane(const math::Vector3& low, const math::Vector3& high, float planeZ,
    const ProjectionCamera& camera, ProjectedPoint* points)
{
    const auto& view = camera.view;
    const auto& projection = camera.projection;
    const float nearZ = camera.nearZ;
    // 箱の 1 つの面 (z が一定の矩形) の 4 頂点を、SIMD (1 命令で 4 つの float を同時に計算する仕組み) でまとめて投影する。
    // 戻り値は、正しく投影できた頂点のビットマスク (下位 4 ビット)。0xF なら 4 頂点とも有効。
    using math::simd::Vec;
    // 行列の 1 行と 4 頂点の (x, y, z, w) の内積を、4 頂点ぶん同時に計算する。
    const auto transform = [](const float* row, Vec x, Vec y, Vec z, Vec w) {
        auto result = _mm_mul_ps(_mm_set1_ps(row[0]), x);
        result = math::simd::MulAdd(_mm_set1_ps(row[1]), y, result);
        result = math::simd::MulAdd(_mm_set1_ps(row[2]), z, result);
        return math::simd::MulAdd(_mm_set1_ps(row[3]), w, result);
    };
    // 矩形の 4 隅 (左下、右下、右上、左上) の座標を、x・y・z の配列としてレーンに並べる。
    const auto x = _mm_setr_ps(low.x, high.x, high.x, low.x);
    const auto y = _mm_setr_ps(low.y, low.y, high.y, high.y);
    const auto z4 = _mm_set1_ps(planeZ);
    const auto one = _mm_set1_ps(1.0f);
    // ビュー行列、続けて射影行列を掛ける (クリップ座標の x・y・w だけ必要なので z 行は省く)。
    const auto positionX = transform(view.m[0], x, y, z4, one);
    const auto positionY = transform(view.m[1], x, y, z4, one);
    const auto positionZ = transform(view.m[2], x, y, z4, one);
    const auto positionW = transform(view.m[3], x, y, z4, one);
    auto clipX = transform(projection.m[0], positionX, positionY, positionZ, positionW);
    auto clipY = transform(projection.m[1], positionX, positionY, positionZ, positionW);
    auto clipW = transform(projection.m[3], positionX, positionY, positionZ, positionW);

    // 頂点ごとの有効判定。近クリップ面より奥、w が正、数値が有限であること。
    // 有限 float 同士の比は double の範囲内に収まるため、X/Y は除算前に検証できる。
    const auto maximum = _mm_set1_ps((std::numeric_limits<float>::max)());
    const auto sign = _mm_set1_ps(-0.0f);
    auto valid = _mm_and_ps(_mm_cmpgt_ps(positionZ, _mm_set1_ps(nearZ)), _mm_cmple_ps(positionZ, maximum));
    valid = _mm_and_ps(valid, _mm_and_ps(_mm_cmpgt_ps(clipW, _mm_setzero_ps()), _mm_cmple_ps(clipW, maximum)));
    valid = _mm_and_ps(valid, _mm_cmple_ps(_mm_andnot_ps(sign, clipX), maximum));
    valid = _mm_and_ps(valid, _mm_cmple_ps(_mm_andnot_ps(sign, clipY), maximum));
    const auto mask = static_cast<unsigned>(_mm_movemask_ps(valid));
    // 1 つも有効でなければ終わり。
    if (mask == 0) {
        return 0;
    }
    // 無効な頂点が混ざるときは、除算で NaN や無限大が出ないよう、その頂点の値を安全な値 (0 と w=1) に置き換える。
    if (mask != 0xF) {
        clipX = _mm_and_ps(valid, clipX);
        clipY = _mm_and_ps(valid, clipY);
        clipW = _mm_blendv_ps(one, clipW, valid);
    }

    // クリップ座標を w で割って画素座標にする (2 頂点ずつ double で計算し、精度を保つ)。
    double screenX[4], screenY[4];
    const auto toPixels = [](Vec clipX4, Vec clipY4, Vec clipW4, double* pixelX, double* pixelY) {
        const auto denominator = _mm_cvtps_pd(clipW4);
        const auto offset = _mm_set1_pd(1.0);
        const auto half = _mm_set1_pd(0.5);
        const auto xRatio = _mm_div_pd(_mm_cvtps_pd(clipX4), denominator);
        const auto yRatio = _mm_div_pd(_mm_cvtps_pd(clipY4), denominator);
        _mm_storeu_pd(pixelX, _mm_mul_pd(_mm_mul_pd(_mm_add_pd(offset, xRatio), half), _mm_set1_pd(OcclusionCuller::kWidth)));
        _mm_storeu_pd(pixelY, _mm_mul_pd(_mm_mul_pd(_mm_sub_pd(offset, yRatio), half), _mm_set1_pd(OcclusionCuller::kHeight)));
    };
    toPixels(clipX, clipY, clipW, screenX, screenY);
    toPixels(_mm_movehl_ps(clipX, clipX), _mm_movehl_ps(clipY, clipY), _mm_movehl_ps(clipW, clipW),
        screenX + 2, screenY + 2);
    // 深度 (ビュー空間の z) を取り出して、画素座標と一緒に結果へ詰める。
    float depth[4];
    math::simd::Store4(depth, positionZ);
    for (size_t i = 0; i < 4; ++i) {
        points[i] = {screenX[i], screenY[i], depth[i]};
    }
    return mask;
}

/// @note float のセルが double の閾値に届くのは、閾値を float へ切り上げた値に届くときに限る。
/// @note 非正規化数の閾値は、flush-to-zero (極小値を 0 扱いする CPU 設定) で結果が変わらないようスカラー比較にする。
/// @see Docs/design/math-simd.md SSE4.1 と非整列ロード。
bool HasVisibleDepthCell(const float* depths, int x0, int y0, int x1, int y1, double depth)
{
    // 矩形範囲 (x0..x1, y0..y1) の深度画像のセルのうち、1 つでも depth 以上 (= 物体の最前面より奥、つまり物体が見える余地がある) のものがあるかを返す。
    // 全セルが depth 未満なら、範囲全体が物体より手前の遮蔽物で埋まっている (物体は隠れている) ことになる。

    // SIMD で一度に比べるセル数。
    constexpr int CELLS_PER_VECTOR = 4;
    // 幅が 4 セル未満、または閾値が極小の場合は、SIMD を使わず 1 セルずつ比べる。
    if (x1 - x0 < CELLS_PER_VECTOR - 1 || !(depth >= (std::numeric_limits<float>::min)())) {
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                if (depths[y * OcclusionCuller::kWidth + x] >= depth) {
                    return true;
                }
            }
        }
        return false;
    }

    // 先頭のセルが見えるなら、SIMD の準備をせずにすぐ可視と返せる (よくある場合の近道)。
    if (depths[y0 * OcclusionCuller::kWidth + x0] >= depth) {
        return true;
    }
    // double の閾値を float に変換する。切り捨てられて閾値が下がると誤って「見える」と判定しうるので、切り上げ側へ寄せる。
    float threshold = static_cast<float>(depth);
    if (static_cast<double>(threshold) < depth) {
        threshold = std::nextafter(threshold, std::numeric_limits<float>::infinity());
    }
    // 閾値を 4 つ並べ、4 セルずつ一度に比較する。1 つでも閾値以上なら可視。
    const auto threshold4 = _mm_set1_ps(threshold);
    for (int y = y0; y <= y1; ++y) {
        const float* row = depths + y * OcclusionCuller::kWidth;
        int x = x0;
        for (; x + CELLS_PER_VECTOR - 1 <= x1; x += CELLS_PER_VECTOR) {
            const auto visible = _mm_cmpge_ps(math::simd::Load4(row + x), threshold4);
            if (_mm_movemask_ps(visible) != 0) {
                return true;
            }
        }
        // 4 の倍数に満たない端のセルは 1 つずつ比べる。
        for (; x <= x1; ++x) {
            if (row[x] >= threshold) {
                return true;
            }
        }
    }
    return false;
}

/// @note 画面内の頂点を含むセルは、外接矩形を使う深度検査の範囲にも含まれる。
float ReadCornerDepth(const ProjectedPoint& point, const float* depths)
{
    // 投影した点が落ちる画素の、深度画像の値を返す。画面の外なら -1 (深度として取りえない値) を返す。
    if (!(point.x >= 0 && point.x < OcclusionCuller::kWidth
        && point.y >= 0 && point.y < OcclusionCuller::kHeight)) {
        return -1.0f;
    }
    const int x = static_cast<int>(point.x), y = static_cast<int>(point.y);
    return depths[y * OcclusionCuller::kWidth + x];
}

namespace {

double AabbDepthThreshold(double nearest, float nearZ, float farZ)
{
    // 箱の最前面の深度 (ビュー空間の z) を、深度画像と同じ 0〜1 の値へ直す。
    // 少し (1e-5) 引くのは、丸め誤差で本当は見える物体を「隠れている」と判定しないための余裕。
    return std::clamp((nearest - nearZ) / (double(farZ) - nearZ) - 1.0e-5, 0.0, 1.0);
}

} // namespace

/// @note 最近頂点の深度閾値は、既に投影した頂点だけで求めた閾値以下。
bool HasVisibleAabbCorner(const ProjectedPoint& point, float nearZ, float farZ, const float* depths)
{
    // 箱のある 1 頂点 (最上端の頂点を想定) の画素が、箱より奥まで空いていれば true (= 箱は見える)。
    // 範囲全体を調べる前の安い近道。
    const float cell = ReadCornerDepth(point, depths);
    return cell == 1.0f || (cell >= 0 && cell >= AabbDepthThreshold(std::min(double(farZ), point.z), nearZ, farZ));
}

bool TestProjectedBounds(const ProjectedBounds& bounds, float nearZ, float farZ, const float* depths)
{
    // 投影した箱の外接矩形と最前面の深度から、箱が見える可能性があるかを返す。
    // 矩形が画面の外なら (ここでは遮蔽判定できないので) 可視とする。

    // 矩形を 0.01 画素だけ広げる (誤差で端のセルを見落とさないための余裕)。
    constexpr double margin = 0.01;
    const double minX = bounds.minX - margin, minY = bounds.minY - margin;
    const double maxX = bounds.maxX + margin, maxY = bounds.maxY + margin;
    if (minX >= OcclusionCuller::kWidth || minY >= OcclusionCuller::kHeight || maxX < 0 || maxY < 0) {
        return true;
    }
    // 画面内に切り詰め、セル番号に直す。
    const int x0 = static_cast<int>(std::clamp(minX, 0.0, double(OcclusionCuller::kWidth - 1)));
    const int x1 = static_cast<int>(std::clamp(maxX, 0.0, double(OcclusionCuller::kWidth - 1)));
    const int y0 = static_cast<int>(std::clamp(minY, 0.0, double(OcclusionCuller::kHeight - 1)));
    const int y1 = static_cast<int>(std::clamp(maxY, 0.0, double(OcclusionCuller::kHeight - 1)));
    const double depth = AabbDepthThreshold(bounds.nearest, nearZ, farZ);
    return HasVisibleDepthCell(depths, x0, y0, x1, y1, depth);
}

} // namespace occlusion_detail

using occlusion_detail::HasVisibleAabbCorner;
using occlusion_detail::ProjectBoxPlane;
using occlusion_detail::ProjectPoint;
using occlusion_detail::ProjectedBounds;
using occlusion_detail::ProjectedPoint;
using occlusion_detail::ProjectionCamera;
using occlusion_detail::TestProjectedBounds;


OcclusionCuller::OcclusionCuller()
{
    // 深度画像を「何も遮っていない」状態 (すべて最も遠い 1.0) にして始める。
    std::fill(std::begin(m_depth), std::end(m_depth), 1.0f);
}

void OcclusionCuller::Reset(const Camera& cam, float jitterX, float jitterY)
{
    // 新しいビュー (カメラ) の処理を始める前に呼ぶ。カメラの行列を取り込み、前のビューの深度をすべて捨てる。
    // jitterX/Y は TAA (時間方向のアンチエイリアス) の画素ずらし量で、描画と同じずれを射影行列に加えて遮蔽判定を描画に合わせる。

    // 世代番号を進める (GPU 側のコピーが古いか判定するため)。0 は「未初期化」の意味なので飛ばす。
    if (++m_depthResetCount == 0) {
        ++m_depthResetCount;
    }
    m_hasDepth = false;
    m_view = cam.GetViewMatrix();
    m_proj = cam.GetProjectionMatrix();
    m_nearZ = cam.m_near;
    m_farZ = cam.m_far;
    m_orthographic = IsOrthographicProjection(cam.m_projection);
    // クリップ距離やジッターが不正だと投影が成り立たないので、判定自体を無効にする。
    m_valid = std::isfinite(m_nearZ) && std::isfinite(m_farZ) && m_nearZ > 0 && m_farZ > m_nearZ
        && std::isfinite(jitterX) && std::isfinite(jitterY);
    // ジッターを射影行列へ足し込む (クリップ座標の x, y に w 倍のずれを加える = NDC で jitter だけずらす)。
    for (int col = 0; col < 4; ++col) {
        m_proj.m[0][col] += jitterX * m_proj.m[3][col];
        m_proj.m[1][col] += jitterY * m_proj.m[3][col];
    }
    // 行列に NaN や無限大が含まれていれば無効にする。
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            m_valid = m_valid && std::isfinite(m_view.m[row][col]) && std::isfinite(m_proj.m[row][col]);
        }
    }
    std::fill(std::begin(m_depth), std::end(m_depth), 1.0f);
}

void OcclusionCuller::CopyGpuRows(std::span<math::Vector4> rows) const
{
    // GPU の遮蔽判定シェーダー用に、ビュー・射影行列、近遠クリップ距離、深度画像を Vector4 の行列として書き出す。
    // 並び: 0〜3 行目 ビュー行列、4〜7 行目 射影行列、8 行目 near/far/幅/高さ、9 行目以降 深度 (4 画素ずつ)。
    // 高さに 0 を入れると「深度なし」の意味になり、GPU 側は遮蔽判定をしない。

    // 出力先が足りなければ何も書かない。
    if (rows.size() < kGpuRows) {
        return;
    }
    for (size_t i = 0; i < 4; ++i) {
        rows[i] = {m_view.m[i][0], m_view.m[i][1], m_view.m[i][2], m_view.m[i][3]};
        rows[i + 4] = {m_proj.m[i][0], m_proj.m[i][1], m_proj.m[i][2], m_proj.m[i][3]};
    }
    rows[8] = {m_nearZ, m_farZ, float(kWidth), m_valid && m_hasDepth ? float(kHeight) : 0.0f};
    // 深度画像を 4 画素ずつ 1 行に詰める (GPU が float4 で読みやすいため)。
    for (size_t i = 0; i < kWidth * kHeight / 4; ++i) {
        rows[9 + i] = {m_depth[i * 4], m_depth[i * 4 + 1], m_depth[i * 4 + 2], m_depth[i * 4 + 3]};
    }
}

bool OcclusionCuller::TestAabb(const math::Vector3& low, const math::Vector3& high) const
{
    // ワールド空間の軸並行な箱 (AABB) が、登録済みの遮蔽物に完全に隠れていないかを調べる。
    // true = 見える (または判定できない)、false = 確実に隠れている。深度を登録する処理はしない (検査だけ)。

    // 判定の前提が揃っていない (無効なビュー、まだ遮蔽物が無い、箱が不正) 場合は、見える扱いにする。
    if (!m_valid || !m_hasDepth || low.x > high.x || low.y > high.y || low.z > high.z) {
        return true;
    }
    // まず 1 頂点だけを投影して調べる近道。その画素が箱より奥まで空いていれば、すぐ可視と返せる。
    ProjectedPoint top;
    if (!ProjectPoint({low.x,high.y,low.z}, m_view, m_proj, m_nearZ, top)
        || HasVisibleAabbCorner(top, m_nearZ, m_farZ, m_depth)) {
        return true;
    }
    // 外接矩形 (画面上で箱を囲む長方形) と最前面の深度を、最初の頂点で初期化する。
    ProjectedBounds bounds{top.x,top.y,top.x,top.y,std::min(double(m_farZ), top.z)};
    // 下面と上面の 8 頂点を投影する。1 つでも近クリップ面にかかる・投影できないなら、判定を諦めて可視にする。
    std::array<ProjectedPoint,8> points;
    const ProjectionCamera camera{m_view, m_proj, m_nearZ};
    if (ProjectBoxPlane(low, high, low.z, camera, points.data()) != 0xF
        || ProjectBoxPlane(low, high, high.z, camera, points.data() + 4) != 0xF) {
        return true;
    }
    // 残り 7 頂点で、外接矩形を広げ、最前面 (最小の z) を更新する。
    constexpr std::array<size_t,7> REMAINING_CORNERS{0,1,2,4,5,7,6};
    for (size_t i : REMAINING_CORNERS) {
        const auto& point = points[i];
        bounds.minX = std::min(bounds.minX, point.x);
        bounds.maxX = std::max(bounds.maxX, point.x);
        bounds.minY = std::min(bounds.minY, point.y);
        bounds.maxY = std::max(bounds.maxY, point.y);
        bounds.nearest = std::min(bounds.nearest, point.z);
    }
    // 外接矩形の範囲に、箱より奥のセルが 1 つでもあれば可視。
    return TestProjectedBounds(bounds, m_nearZ, m_farZ, m_depth);
}

void OcclusionCuller::RasterTriangle(const math::Vector3& a, const math::Vector3& b, const math::Vector3& c)
{
    // ワールド空間の三角形 1 枚を遮蔽物として深度画像へ登録する。実際の処理は RasterPolygon が行う。
    RasterPolygon(std::array{a, b, c});
}

void OcclusionCuller::RasterQuad(const math::Vector3& a, const math::Vector3& b,
    const math::Vector3& c, const math::Vector3& d)
{
    // 四角形を遮蔽物として登録する。1 枚の凸な四角形として登録できなければ、2 枚の三角形に分けて登録する。
    if (!RasterPolygon(std::array{a, b, c, d})) {
        RasterTriangle(a, b, c);
        RasterTriangle(a, c, d);
    }
}

} // namespace fbzz::renderer
