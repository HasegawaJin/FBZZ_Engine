/// @file    OcclusionCuller.cpp
/// @brief   内接球の確定被覆だけを使う CPU 遮蔽判定。
/// @author  Hasegawa Jin
/// @date    2026-05-31
/// @note CPU ソフトウェアオクルージョンカリング。画面を 256x144 の小さな深度画像 (m_depth) で表し、不透明な大きい物体 (遮蔽物) の
/// @note 深度をそこへ書き込んでおき、あとから「この物体は手前の物に完全に隠れていないか」を調べて、隠れていれば描画を省く。
/// @note 1 フレームの流れでは、描画物の抽出 (CPU) の最中に、手前から奥の順に「検査 → (遮蔽物なら) 深度を登録」を繰り返す。
/// @note 深度は 0 (近クリップ面) 〜 1 (遠クリップ面) に正規化した値で、1 が最も遠い。
/// @note 方針は「見えるものを消さない」こと。遮蔽物は画素を確実に覆う部分だけ、しかも遠めの深度で登録し (過小評価)、
/// @note 検査される側は大きめの範囲で調べる (過大評価)。迷う場合はすべて「可視」にする。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/conservative-rasterization Conservative Rasterization (Underestimated: 画素を完全に覆う場合だけ塗る考え方)
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Math/Simd/Simd.hpp>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>


namespace fbzz::renderer {
namespace {

struct ProjectedPoint {
    double x, y, z;  ///< 投影した点の座標と深度。
};
struct ProjectedBounds {
    double minX, minY, maxX, maxY, nearest;  ///< 投影後の画面矩形と、最も手前の深度。
};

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

/// 頂点の投影に使うカメラの値 (ビュー行列・射影行列・ニアクリップ距離)。
struct ProjectionCamera {
    const math::Matrix4& view;        ///< ビュー行列。
    const math::Matrix4& projection;  ///< 射影行列。
    float nearZ;                      ///< ニアクリップ距離。
};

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

double AabbDepthThreshold(double nearest, float nearZ, float farZ)
{
    // 箱の最前面の深度 (ビュー空間の z) を、深度画像と同じ 0〜1 の値へ直す。
    // 少し (1e-5) 引くのは、丸め誤差で本当は見える物体を「隠れている」と判定しないための余裕。
    return std::clamp((nearest - nearZ) / (double(farZ) - nearZ) - 1.0e-5, 0.0, 1.0);
}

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

} // namespace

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

namespace {

/// 三角形の頂点数。
constexpr size_t TRIANGLE_CORNERS = 3;

/// @brief 連続する三角形の逆向きの共有辺を探し、始点と第 3 頂点を共有対角線に揃える。
bool FindAdjacentQuad(std::span<const uint32_t, TRIANGLE_CORNERS> face,
    std::span<const uint32_t, TRIANGLE_CORNERS> next, std::array<uint32_t, 4>& quad)
{
    // face の 3 辺を順に見て、next がその逆向きの辺を持つ (= 辺を共有して連続している) かを探す。
    for (size_t edge = 0; edge < face.size(); ++edge) {
        const uint32_t diagonalEnd = face[edge];
        const uint32_t diagonalStart = face[(edge + 1) % face.size()];
        const auto shared = std::find(next.begin(), next.end(), diagonalStart);
        if (shared == next.end()) {
            continue;
        }
        const size_t nextCorner = static_cast<size_t>(shared - next.begin());
        if (next[(nextCorner + 1) % next.size()] != diagonalEnd) {
            continue;
        }
        quad = {diagonalStart, face[(edge + 2) % face.size()], diagonalEnd, next[(nextCorner + 2) % next.size()]};
        return true;
    }
    return false;
}

} // namespace

void OcclusionCuller::RasterIndexedTriangles(std::span<const math::Vector3> vertices,
    std::span<const uint32_t> indices, bool doubleSided)
{
    // インデックス付きの三角形リスト (静的メッシュ) を遮蔽物として登録する。
    // 隣り合う 2 枚が四角形を作れるなら 1 つの四角形としてまとめて登録し、そうでなければ三角形ごとに登録する。
    // 四角形の方が、2 枚の三角形では取りこぼす対角線上のセルまで覆えるため。

    // 入力が不正 (3 の倍数でない・頂点数を超えるインデックスがある) なら何も登録しない。
    if (indices.size() % TRIANGLE_CORNERS != 0 || std::any_of(indices.begin(), indices.end(), [&](uint32_t index) {
        return index >= vertices.size();
    })) {
        return;
    }

    // 三角形を 1 枚ずつ見る。次の三角形とまとめられたら 2 枚ぶん進む。
    for (size_t offset = 0; offset < indices.size(); offset += TRIANGLE_CORNERS) {
        const auto triangle = indices.subspan(offset).first<TRIANGLE_CORNERS>();
        std::array<uint32_t, 4> quad{};
        const bool adjacent = indices.size() - offset >= 2 * TRIANGLE_CORNERS
            && FindAdjacentQuad(triangle, indices.subspan(offset + TRIANGLE_CORNERS).first<TRIANGLE_CORNERS>(), quad);
        // 凸な連続面はまとめて対角線上の被覆を保ち、結合できない場合は元の三角形を使う。
        if (adjacent && RasterPolygon(
            std::array{vertices[quad[0]], vertices[quad[1]], vertices[quad[2]], vertices[quad[3]]}, doubleSided)) {
            offset += TRIANGLE_CORNERS;
            continue;
        }
        const std::array face{vertices[triangle[0]], vertices[triangle[1]], vertices[triangle[2]]};
        RasterPolygon(face, doubleSided);
    }
}

namespace {

/// 深度画像へ書き込む先と、深度を 0〜1 へ直すための範囲。
struct DepthTarget {
    float nearZ;      ///< ニアクリップ距離。
    float farZ;       ///< ファークリップ距離。
    float* depths;    ///< 書き込み先の深度画像。
    bool& hasDepth;   ///< 何か書いたら真にする印。
};

/// 辺 p→q に対する点 (x, y) の向き (外積)。符号が点が辺の左右どちらにあるかを表す。
double EdgeSide(const ProjectedPoint& p, const ProjectedPoint& q, double x, double y)
{
    return (q.x - p.x) * (y - p.y) - (q.y - p.y) * (x - p.x);
}

/// 被覆判定の辺の係数。
struct CoverageEdge {
    double x, y, constant, inset, deltaY, cornerX, cornerY;  ///< 被覆判定の辺の係数。
};

/// D3D の時計回り表面だけを採用し、地形の裏側から遮蔽を作らない。
/// 各頂点が前の辺の正しい側 (時計回り) にあるかを確かめ、裏向き・潰れた多角形は false。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/conservative-rasterization Underestimated rasterization.
template <size_t COUNT>
bool IsClockwisePolygon(const std::array<ProjectedPoint, COUNT>& points)
{
    for (size_t i = 0; i < COUNT; ++i) {
        const auto& next = points[(i + 2) % COUNT];
        if (EdgeSide(points[i], points[(i + 1) % COUNT], next.x, next.y) <= 1.0e-8) {
            return false;
        }
    }
    return true;
}

/// 各辺について、「セルの 4 隅のうち辺から最も内側に出る隅」で内外判定するための係数を事前計算する。
/// セルの全体が辺の内側にあるときだけ、そのセルを覆われているとみなせる。
template <size_t COUNT>
std::array<CoverageEdge, COUNT> BuildCoverageEdges(const std::array<ProjectedPoint, COUNT>& points)
{
    // セルの被覆を判定するときの余裕 (画素単位)。辺ぎりぎりのセルを塗って過大評価しないよう、少し内側に寄せる。
    constexpr double margin = 0.002;
    std::array<CoverageEdge, COUNT> edges{};
    for (size_t e = 0; e < COUNT; ++e) {
        const auto& p = points[e];
        const auto& q = points[(e + 1) % COUNT];
        const double nx = p.y - q.y, ny = q.x - p.x;
        const double inset = margin * (std::abs(nx) + std::abs(ny));
        edges[e] = {nx,ny,-nx * p.x - ny * p.y + std::min(nx,0.0) + std::min(ny,0.0) - inset,inset,
            q.y - p.y, q.y > p.y ? 1.0 : 0.0, q.x > p.x ? 0.0 : 1.0};
    }
    return edges;
}

/// セル (x, y) が、すべての辺の内側に完全に入っているか。
template <size_t COUNT>
bool IsCellCovered(const std::array<ProjectedPoint, COUNT>& points, const std::array<CoverageEdge, COUNT>& edges, int x, int y)
{
    for (size_t e = 0; e < COUNT; ++e) {
        const auto& p = points[e];
        const auto& line = edges[e];
        const double sx = x + line.cornerX, sy = y + line.cornerY;
        if (line.y * (sy - p.y) - line.deltaY * (sx - p.x) <= line.inset) {
            return false;
        }
    }
    return true;
}

/// 被覆を調べる 1 行 (行番号と、x の探索範囲の両端)。
struct CoverageRow {
    int y;                ///< 行番号。
    double firstBoundary; ///< 探索する x の下限。
    double lastBoundary;  ///< 探索する x の上限。
};

/// 1 行ぶんの被覆セルへ深度を書く。辺の式から被覆される x の範囲 [lower, upper] を直接求める (全セルを調べる必要がなくなり速い)。
/// Clamp と floor/ceil は単調なので、半平面の境界を集約してから一度だけセル番号に丸める。書いたセルがあれば true。
template <size_t COUNT>
bool FillCoveredRow(const std::array<ProjectedPoint, COUNT>& points, const std::array<CoverageEdge, COUNT>& edges,
    const CoverageRow& row, float depth, float* depths)
{
    constexpr int kWidth = OcclusionCuller::kWidth;
    const int y = row.y;
    double lower = row.firstBoundary, upper = row.lastBoundary;
    for (size_t e = 0; e < COUNT && lower < upper; ++e) {
        const auto& line = edges[e];
        const double value = line.y * y + line.constant;
        if (line.x > 0) {
            lower = std::max(lower, -value / line.x + 1.0e-6);
        } else if (line.x < 0) {
            upper = std::min(upper, -value / line.x - 1.0e-6);
        } else if (value <= 0) {
            lower = upper;
        }
    }
    if (lower >= upper) {
        return false;
    }
    // 求めた範囲をセル番号へ丸め、端のセルは念のため厳密に確かめて、覆われていなければ内側へ寄せる。
    int x0 = int(std::floor(std::clamp(lower, -1.0, double(kWidth)))) + 1;
    int x1 = int(std::ceil(std::clamp(upper, -1.0, double(kWidth)))) - 1;
    while (x0 <= x1 && !IsCellCovered(points, edges, x0, y)) {
        ++x0;
    }
    while (x0 < x1 && !IsCellCovered(points, edges, x1, y)) {
        --x1;
    }
    // 範囲内のセルに深度を書く。すでに手前の値が入っていればそれを残す (min)。
    for (int x = x0; x <= x1; ++x) {
        depths[y * kWidth + x] = std::min(depths[y * kWidth + x], depth);
    }
    return x0 <= x1;
}

template <size_t COUNT>
bool RasterProjectedPolygon(const std::array<ProjectedPoint, COUNT>& points, const DepthTarget& target)
{
    // 投影済みの凸多角形 (三角形か四角形) を、深度画像へ登録する中心の関数。
    // 画素のセルを「完全に覆う」ものだけに、多角形の最も遠い深度 (わずかに遠くへ丸めたもの) を書く (過小評価の保守的ラスタライズ)。
    // こうすると、実際には隠れていない部分を「隠れている」と誤判定することがない。
    // 戻り値は、多角形を処理できたか (false は裏向きなどで登録できなかった意味。呼び出し側が別の分け方を試す)。
    constexpr int kWidth = OcclusionCuller::kWidth, kHeight = OcclusionCuller::kHeight;
    // 多角形を囲む矩形と、最も遠い深度を求める。
    double left = points[0].x, right = left, top = points[0].y, bottom = top, farthest = points[0].z;
    for (size_t i = 1; i < COUNT; ++i) {
        left = std::min(left, points[i].x);
        right = std::max(right, points[i].x);
        top = std::min(top, points[i].y);
        bottom = std::max(bottom, points[i].y);
        farthest = std::max(farthest, points[i].z);
    }
    // 矩形を画面内に切り詰める。完全なセルが 1 つも入らない小ささなら、何も塗れないので終わり。
    left = std::max(left, 0.0);
    right = std::min(right, double(kWidth));
    top = std::max(top, 0.0);
    bottom = std::min(bottom, double(kHeight));
    if (right - left < 1 || bottom - top < 1) {
        return true;
    }
    // 完全に含まれるセルの範囲 (左端・上端は切り上げ、右端・下端は切り捨て)。
    const int firstX = int(std::ceil(left)), lastX = int(std::floor(right)) - 1;
    const int firstY = int(std::ceil(top)), endY = int(std::floor(bottom));
    // 外接矩形に完全なセルが無ければ、その一部である三角形がセルを覆うこともない。
    if (firstX > lastX || firstY >= endY) {
        return true;
    }
    if (!IsClockwisePolygon(points)) {
        return false;
    }
    // 書き込む深度。最も遠い頂点の深度を 0〜1 に直し、次に大きい float へ丸めて、実際より遠い側に倒す (過小評価)。
    const float depth = std::nextafter(float(std::clamp(
        (farthest - target.nearZ) / (target.farZ - target.nearZ), 0.0, 1.0)),
        std::numeric_limits<float>::infinity());
    const auto edges = BuildCoverageEdges(points);
    const double firstBoundary = firstX - 1.0, lastBoundary = lastX + 1.0;
    for (int y = firstY; y < endY; ++y) {
        target.hasDepth = FillCoveredRow(points, edges, {y, firstBoundary, lastBoundary}, depth, target.depths) || target.hasDepth;
    }
    return true;
}

} // namespace

bool OcclusionCuller::RasterPolygon(std::span<const math::Vector3> vertices, bool doubleSided)
{
    // ワールド空間の三角形か四角形を投影して、RasterProjectedPolygon で深度画像へ登録する。
    // 投影できない頂点があれば false を返す。doubleSided が true なら裏向きでも登録できるよう頂点順を直す。

    // 無効なビューでは何も登録しない。
    if (!m_valid) {
        return false;
    }
    // 全頂点を画素座標へ投影する。
    std::array<ProjectedPoint,4> points{};
    for (size_t i = 0; i < vertices.size(); ++i) {
        if (!ProjectPoint(vertices[i], m_view, m_proj, m_nearZ, points[i])) {
            return false;
        }
    }
    // 両面描画なら、画面上で反時計回りの面は頂点順を入れ替えて時計回りに揃える (裏面を登録しないための向き判定を通すため)。
    if (doubleSided) {
        // 始点を固定して反転し、四角形の共有対角線を維持する。
        const double winding = (points[1].x - points[0].x) * (points[2].y - points[0].y)
            - (points[1].y - points[0].y) * (points[2].x - points[0].x);
        if (winding < 0) {
            std::reverse(points.begin() + 1, points.begin() + vertices.size());
        }
    }
    // 頂点数 (3 か 4) に応じたテンプレートを呼ぶ。
    const DepthTarget target{m_nearZ, m_farZ, m_depth, m_hasDepth};
    if (vertices.size() == 3) {
        return RasterProjectedPolygon(std::array{points[0],points[1],points[2]}, target);
    }
    return RasterProjectedPolygon(points, target);
}

namespace {
/// 箱の 8 頂点を、必要になったときだけ投影して使い回す仕組み。tested = 投影を試した頂点、valid = 投影に成功した頂点のビット。
struct LazyBoxCorners {
    const math::Vector3& low;                  ///< 箱の最小点 (ワールド)。
    const math::Vector3& high;                 ///< 箱の最大点 (ワールド)。
    const math::Matrix4& view;                 ///< ビュー行列。
    const math::Matrix4& projection;           ///< 射影行列。
    float nearZ;                               ///< ニアクリップ距離。
    std::array<ProjectedPoint, 8> points{};    ///< 投影した頂点。
    unsigned tested = 0;                       ///< 投影を試した頂点のビット。
    unsigned valid = 0;                        ///< 投影に成功した頂点のビット。

    /// 頂点 index を (まだなら) 投影し、使える点なら true を返す。
    /// 頂点番号から「x/y/z のどれが high 側か」を表すビットへの対応表 AXES を使う。
    bool Project(size_t index)
    {
        constexpr std::array<size_t,8> AXES{0,1,3,2,4,5,7,6};
        const unsigned bit = 1u << index;
        if (!(tested & bit)) {
            tested |= bit;
            const size_t axes = AXES[index];
            if (ProjectPoint({(axes & 1) ? high.x : low.x, (axes & 2) ? high.y : low.y, (axes & 4) ? high.z : low.z},
                view, projection, nearZ, points[index])) {
                valid |= bit;
            }
        }
        return (valid & bit) != 0;
    }
};

/// 箱が既存の遮蔽物にすっかり隠れているかを返す。隠れていれば、登録しても何も変わらないので省ける。
/// まず上端の 1 頂点で近道の検査をし、その後で 8 頂点の外接矩形で箱全体が隠れているかを調べる。
bool IsBoxHiddenByDepth(LazyBoxCorners& corners, const DepthTarget& target)
{
    constexpr size_t TOP_CORNER = 3;
    constexpr unsigned ALL_CORNERS = 0xFF;
    const auto& low = corners.low;
    const auto& high = corners.high;
    auto& points = corners.points;
    if (!(target.hasDepth && low.x <= high.x && low.y <= high.y && low.z <= high.z
        && corners.Project(TOP_CORNER) && !HasVisibleAabbCorner(points[TOP_CORNER], target.nearZ, target.farZ, target.depths))) {
        return false;
    }
    const ProjectionCamera camera{corners.view, corners.projection, corners.nearZ};
    const unsigned lowMask = ProjectBoxPlane(low, high, low.z, camera, points.data());
    const unsigned highMask = ProjectBoxPlane(low, high, high.z, camera, points.data() + 4);
    corners.valid = lowMask | (highMask << 4);
    corners.tested = ALL_CORNERS;
    if (corners.valid != ALL_CORNERS) {
        return false;
    }
    const double infinity = std::numeric_limits<double>::infinity();
    ProjectedBounds bounds{infinity,infinity,-infinity,-infinity,target.farZ};
    // 面と外接矩形で同じ頂点投影を共有する。外接矩形と最前面の深度を求める。
    for (const auto& point : points) {
        bounds.minX = std::min(bounds.minX, point.x);
        bounds.maxX = std::max(bounds.maxX, point.x);
        bounds.minY = std::min(bounds.minY, point.y);
        bounds.maxY = std::max(bounds.maxY, point.y);
        bounds.nearest = std::min(bounds.nearest, point.z);
    }
    // 面は投影済み 8 頂点の部分集合。箱に完全なセルがなければ、どの面も深度を書かない。
    if (std::ceil(std::max(bounds.minX, 0.0)) >= std::floor(std::min(bounds.maxX, double(OcclusionCuller::kWidth)))
        || std::ceil(std::max(bounds.minY, 0.0)) >= std::floor(std::min(bounds.maxY, double(OcclusionCuller::kHeight)))) {
        return true;
    }
    return !TestProjectedBounds(bounds, target.nearZ, target.farZ, target.depths);
}

/// faceMask で指定された箱の面だけを登録する。
void RasterBoxFaces(LazyBoxCorners& corners, uint8_t faceMask, const DepthTarget& target)
{
    // 各面を構成する 4 頂点の番号 (外側から見て時計回り)。
    constexpr std::array<std::array<size_t,4>,6> FACES{{
        {0,3,2,1},{4,5,6,7},{0,4,7,3},{1,2,6,5},{0,1,5,4},{3,7,6,2}}};
    const auto& points = corners.points;
    for (size_t index = 0; index < FACES.size(); ++index) {
        const auto& face = FACES[index];
        if (!(faceMask & (1u << index)) || !corners.Project(face[0]) || !corners.Project(face[2])) {
            continue;
        }
        const bool first = corners.Project(face[1]), second = corners.Project(face[3]);
        if (first && second && RasterProjectedPolygon(
            std::array{points[face[0]], points[face[1]], points[face[2]], points[face[3]]}, target)) {
            continue;
        }
        // 近面を越えた面や非凸面は、有効な元の三角形だけを登録する。
        if (first) {
            RasterProjectedPolygon(std::array{points[face[0]], points[face[1]], points[face[2]]}, target);
        }
        if (second) {
            RasterProjectedPolygon(std::array{points[face[0]], points[face[2]], points[face[3]]}, target);
        }
    }
}
} // namespace

void OcclusionCuller::RasterBox(const math::Vector3& low, const math::Vector3& high, uint8_t faceMask)
{
    // 箱 (low〜high の AABB) の指定した面を遮蔽物として登録する。faceMask の各ビットが 1 つの面 (Z-/Z+/X-/X+/Y-/Y+)。
    // すでに既存の遮蔽物に隠れている箱は、登録しても何も変わらないので、先に検査して省く。
    if (!m_valid || faceMask == 0) {
        return;
    }
    const DepthTarget target{m_nearZ, m_farZ, m_depth, m_hasDepth};
    LazyBoxCorners corners{low, high, m_view, m_proj, m_nearZ};
    if (IsBoxHiddenByDepth(corners, target)) {
        return;
    }
    RasterBoxFaces(corners, faceMask, target);
}

namespace {
/// 外接矩形を広げる量 (画素)。誤差で端のセルを見落とさないための余裕。検査の範囲は広いほど安全側 (隠れていると誤判定しにくい)。
constexpr double SPHERE_PIXEL_MARGIN = 0.001;

/// ビュー空間の球 (中心の横・縦・奥行きと、誤差の余裕を含む半径)。
struct ViewSphere {
    double cx, cy, cz;  ///< 中心。cx, cy = 横・縦、cz = カメラからの奥行き。
    double radius;      ///< 半径 (float の丸め誤差ぶんの余裕を含む)。
};

/// 深度画像上の矩形 (画素)。
struct PixelRect {
    double minX, minY, maxX, maxY;  ///< 矩形の範囲。
};

/// ビュー空間の点を画素座標に変換する (射影行列を掛けて w で割り、画素へ)。投影できなければ false。
bool ProjectViewPoint(const math::Matrix4& proj, double x, double y, double z, double& sx, double& sy)
{
    const double w = double(proj.m[3][0])*x + double(proj.m[3][1])*y + double(proj.m[3][2])*z + proj.m[3][3];
    if (!std::isfinite(w) || w <= 0) {
        return false;
    }
    sx = ((double(proj.m[0][0])*x + double(proj.m[0][1])*y + double(proj.m[0][2])*z + proj.m[0][3])/w + 1)*0.5*OcclusionCuller::kWidth;
    sy = (1 - (double(proj.m[1][0])*x + double(proj.m[1][1])*y + double(proj.m[1][2])*z + proj.m[1][3])/w)*0.5*OcclusionCuller::kHeight;
    return std::isfinite(sx) && std::isfinite(sy);
}

/// 標準の透視・正投影 (x/y が分離する射影) で、球を包む箱の外接矩形を求める。
/// 同じ箱の全頂点の極値を 2 深度 (箱の手前面・奥面) で厳密に求める。SIMD で x と y を同時に計算する。
/// 投影できない場合は false。testOnly で左上の画素がまだ遮られていない (深度 1 = 最も遠い) なら、隠れていないので visible を真にして false を返す。
bool ProjectSphereRectSeparable(const math::Matrix4& proj, const ViewSphere& sphere, const float* depths, bool testOnly,
    PixelRect& rect, bool& visible)
{
    constexpr double kWidth = OcclusionCuller::kWidth, kHeight = OcclusionCuller::kHeight;
    const auto pixel = [](__m128d clip, __m128d w) {
        const auto shifted = _mm_addsub_pd(_mm_set1_pd(1.0), _mm_div_pd(clip, w));
        return _mm_mul_pd(_mm_mul_pd(shifted, _mm_set1_pd(0.5)), _mm_set_pd(kWidth, kHeight));
    };
    const auto scale = _mm_set_pd(proj.m[0][0], proj.m[1][1]);
    const auto low = _mm_set_pd(sphere.cx - sphere.radius, sphere.cy + sphere.radius);
    const auto high = _mm_set_pd(sphere.cx + sphere.radius, sphere.cy - sphere.radius);
    for (int side = 0; side < 2; ++side) {
        const double z = sphere.cz + (side ? sphere.radius : -sphere.radius);
        const double w = double(proj.m[3][2]) * z + proj.m[3][3];
        if (!std::isfinite(w) || w <= 0) {
            return false;
        }
        const auto offset = _mm_add_pd(_mm_mul_pd(_mm_set_pd(proj.m[0][2], proj.m[1][2]), _mm_set1_pd(z)),
            _mm_set_pd(proj.m[0][3], proj.m[1][3]));
        const auto leftTop = pixel(_mm_add_pd(_mm_mul_pd(scale, low), offset), _mm_set1_pd(w));
        const double a = _mm_cvtsd_f64(_mm_unpackhi_pd(leftTop, leftTop)), d = _mm_cvtsd_f64(leftTop);
        if (!std::isfinite(a) || !std::isfinite(d)) {
            return false;
        }
        // 検査だけのとき、左上の画素がまだ何も遮られていない (深度 1 = 最も遠い) なら、隠れていないのでここで可視と返せる。
        if (testOnly && ReadCornerDepth({a,d,z}, depths) == 1.0f) {
            return false;
        }
        const auto rightBottom = pixel(_mm_add_pd(_mm_mul_pd(scale, high), offset), _mm_set1_pd(w));
        const double b = _mm_cvtsd_f64(_mm_unpackhi_pd(rightBottom, rightBottom)), c = _mm_cvtsd_f64(rightBottom);
        if (!std::isfinite(b) || !std::isfinite(c)) {
            return false;
        }
        rect.minX = std::min({rect.minX, a, b});
        rect.maxX = std::max({rect.maxX, a, b});
        rect.minY = std::min({rect.minY, c, d});
        rect.maxY = std::max({rect.maxY, c, d});
    }
    visible = false;
    return true;
}

/// 球を包むビュー空間の箱 (8 頂点) を投影し、その外接矩形を求める。
/// 戻り値が false のときは、判定できない (または隠れていないと分かった) ので、呼び出し側は「可視」として返す。
/// r/z は透視投影の球を過小評価する。球を包むビュー空間の箱を全頂点で投影する。
/// @see https://www.pbr-book.org/4ed/Shapes/Basic_Shape_Interface Bounds must enclose every surface point.
bool ProjectSphereRect(const math::Matrix4& proj, const ViewSphere& sphere, const float* depths, bool testOnly, PixelRect& rect)
{
    rect.minX = std::numeric_limits<double>::infinity();
    rect.minY = rect.minX;
    rect.maxX = -rect.minX;
    rect.maxY = -rect.minX;
    if (proj.m[0][1] == 0 && proj.m[1][0] == 0 && proj.m[3][0] == 0 && proj.m[3][1] == 0) {
        bool visible = false;
        return ProjectSphereRectSeparable(proj, sphere, depths, testOnly, rect, visible);
    }
    // 特殊な射影行列 (x, y が分離しない) のときは、8 頂点を 1 つずつ投影して外接矩形を求める。
    for (int corner = 0; corner < 8; ++corner) {
        double sx, sy;
        if (!ProjectViewPoint(proj, sphere.cx + ((corner & 1) ? sphere.radius : -sphere.radius),
            sphere.cy + ((corner & 2) ? sphere.radius : -sphere.radius),
            sphere.cz + ((corner & 4) ? sphere.radius : -sphere.radius), sx, sy)) {
            return false;
        }
        rect.minX = (std::min)(rect.minX, sx);
        rect.maxX = (std::max)(rect.maxX, sx);
        rect.minY = (std::min)(rect.minY, sy);
        rect.maxY = (std::max)(rect.maxY, sy);
    }
    return true;
}

/// 内接球の中心深度にある円盤は実形状内部。円盤の内接正方形でセル全体が覆われる範囲だけ、球の背面深度を書く。
/// カメラが球の中にある・投影できない・範囲が画面外のときは何も書かない。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/conservative-rasterization Underestimated coverage for occluders.
void RasterInteriorDisc(const math::Matrix4& proj, bool orthographic, const ViewSphere& sphere, double interiorRadius,
    const DepthTarget& target)
{
    constexpr int kWidth = OcclusionCuller::kWidth, kHeight = OcclusionCuller::kHeight;
    // 球の中心を画素へ投影する。
    double sx, sy;
    if (!ProjectViewPoint(proj, sphere.cx, sphere.cy, sphere.cz, sx, sy)) {
        return;
    }
    // 球の画面上の大きさ。透視投影では奥行きで割る (遠いほど小さい)、正射影では割らない。
    const double scale = orthographic ? 1 : 1/sphere.cz;
    // 円に内接する正方形の半辺は、半径の 1/√2 倍。正方形なら矩形のセルで確実に覆える範囲が分かる。
    constexpr double INSCRIBED_SCALE = 0.7071067811865475;
    const double rx = interiorRadius*scale*std::abs(proj.m[0][0])*kWidth*0.5*INSCRIBED_SCALE;
    const double ry = interiorRadius*scale*std::abs(proj.m[1][1])*kHeight*0.5*INSCRIBED_SCALE;
    // 正方形の範囲を、少し内側に寄せて取る。
    const double left = sx - rx + SPHERE_PIXEL_MARGIN, right = sx + rx - SPHERE_PIXEL_MARGIN;
    const double top = sy - ry + SPHERE_PIXEL_MARGIN, bottom = sy + ry - SPHERE_PIXEL_MARGIN;
    if (left >= kWidth || top >= kHeight || right <= 0 || bottom <= 0) {
        return;
    }
    // 完全に覆われるセルの範囲 (外側へ出るセルは含めない)。
    const int ox0 = static_cast<int>(std::ceil(std::clamp(left, 0.0, double(kWidth))));
    const int oy0 = static_cast<int>(std::ceil(std::clamp(top, 0.0, double(kHeight))));
    const int ox1 = static_cast<int>(std::floor(std::clamp(right, 0.0, double(kWidth)))) - 1;
    const int oy1 = static_cast<int>(std::floor(std::clamp(bottom, 0.0, double(kHeight)))) - 1;
    // 実表面の出口は外接球の背面より手前。深度は遠方へ丸め、誤った手前判定を防ぐ。
    const float farDepth = std::nextafter(static_cast<float>(std::clamp(
        (sphere.cz + sphere.radius - target.nearZ)/(double(target.farZ) - target.nearZ), 0.0, 1.0)), std::numeric_limits<float>::infinity());
    // 範囲のセルに深度を書く。すでに手前の値があればそれを残す。
    for (int y = oy0; y <= oy1; ++y) {
        for (int x = ox0; x <= ox1; ++x) {
            target.depths[y * kWidth + x] = (std::min)(target.depths[y * kWidth + x], farDepth);
            target.hasDepth = true;
        }
    }
}
} // namespace

bool OcclusionCuller::TestAndRaster(const math::Vector3& worldCenter, float worldRadius,
    float opaqueInteriorRadius)
{
    // 球 (オブジェクトの外接球) を検査し、隠れていなければ、必要なら内接球を遮蔽物として登録する。
    // worldCenter/worldRadius: 外接球 (オブジェクトを完全に包む球)。検査に使う。
    // opaqueInteriorRadius: オブジェクトの内側に必ず収まる球の半径。0 以下なら遮蔽物としては登録しない (検査だけ)。
    // 戻り値: false = 外接球全体が既存の遮蔽物に隠れている (描画を省ける)。true = 見える、または判定できない。

    // 遮蔽物がまだ無く、登録もしないなら、検査しても必ず「見える」なので何もしない。
    if (!m_hasDepth && !(opaqueInteriorRadius > 0)) {
        return true;
    }
    // 無効なビューや不正な球 (NaN、半径 0 以下) は判定できないので「見える」にする。
    if (!m_valid || !std::isfinite(worldRadius) || worldRadius <= 0
        || !std::isfinite(worldCenter.x) || !std::isfinite(worldCenter.y) || !std::isfinite(worldCenter.z)) {
        return true;
    }
    // 球の中心をビュー空間へ変換する (double で計算して丸め誤差を減らす)。
    const auto transform = [&](int row) {
        return double(m_view.m[row][0])*worldCenter.x + double(m_view.m[row][1])*worldCenter.y
            + double(m_view.m[row][2])*worldCenter.z + m_view.m[row][3];
    };
    // 球の半径に、float の丸め誤差ぶんの余裕を足す。メッシュの外接球の証明で許容している誤差と同じ大きさで、検査にも背面深度にも使う。
    const ViewSphere sphere{transform(0), transform(1), transform(2),
        double(worldRadius) + (std::max)(1.0, double(worldRadius))*1.0e-5};
    if (!std::isfinite(sphere.cx) || !std::isfinite(sphere.cy) || !std::isfinite(sphere.cz) || sphere.cz - sphere.radius <= m_nearZ) {
        return true;
    }
    // 球を包むビュー空間の箱 (8 頂点) を投影し、その外接矩形を求める。
    PixelRect rect;
    if (!ProjectSphereRect(m_proj, sphere, m_depth, !(opaqueInteriorRadius > 0), rect)) {
        return true;
    }
    // 外接矩形を広げる (誤差で端のセルを見落とさないため)。
    rect.minX -= SPHERE_PIXEL_MARGIN;
    rect.minY -= SPHERE_PIXEL_MARGIN;
    rect.maxX += SPHERE_PIXEL_MARGIN;
    rect.maxY += SPHERE_PIXEL_MARGIN;
    if (rect.minX >= kWidth || rect.minY >= kHeight || rect.maxX < 0 || rect.maxY < 0) {
        return true;
    }
    // 画面内に切り詰めてセル番号にする。矩形が画面外なら、ここでは判定できないので可視にする (上の if)。
    const int x0 = static_cast<int>(std::clamp(rect.minX, 0.0, double(kWidth - 1)));
    const int y0 = static_cast<int>(std::clamp(rect.minY, 0.0, double(kHeight - 1)));
    const int x1 = static_cast<int>(std::clamp(rect.maxX, 0.0, double(kWidth - 1)));
    const int y1 = static_cast<int>(std::clamp(rect.maxY, 0.0, double(kHeight - 1)));
    // 球の最前面の深度 (0〜1)。この範囲のセルがすべてこれより手前の値なら、球は隠れている。
    const double nearDepth = std::clamp((sphere.cz - sphere.radius - m_nearZ)/(double(m_farZ) - m_nearZ), 0.0, 1.0);
    // 隠れていれば false (登録は不要)。
    if (!HasVisibleDepthCell(m_depth, x0, y0, x1, y1, nearDepth)) {
        return false;
    }
    // ここからは遮蔽物としての登録。内接球が無い・不正、またはカメラが球の中にある場合は登録せず、可視として返す。
    if (!std::isfinite(opaqueInteriorRadius) || opaqueInteriorRadius <= 0 || opaqueInteriorRadius > worldRadius
        || sphere.cx*sphere.cx + sphere.cy*sphere.cy + sphere.cz*sphere.cz <= sphere.radius*sphere.radius) {
        return true;
    }
    RasterInteriorDisc(m_proj, m_orthographic, sphere, opaqueInteriorRadius, DepthTarget{m_nearZ, m_farZ, m_depth, m_hasDepth});
    return true;
}

} // namespace fbzz::renderer
