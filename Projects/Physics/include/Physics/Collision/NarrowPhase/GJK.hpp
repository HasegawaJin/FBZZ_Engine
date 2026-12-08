/// @file    GJK.hpp
/// @brief   Gilbert-Johnson-Keerthi 距離アルゴリズム (交差判定 + 最近傍点)。
/// @author  Hasegawa Jin
/// @date    2026-05-24
#pragma once
#include <Physics/Api.hpp>
#include <array>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::physics
{

    /// @brief 任意形状に対して方向 dir の最遠点を返すサポート関数。
    /// @note std::function を避け、ソルバー内の小さな呼び出しを関数ポインタで固定する。
    using SupportFn = math::Vector3(*)(const void* shape, const math::Vector3& dir);

    /// @brief Minkowski 差空間の単体 (最大 4 頂点)。
    /// @note EPA で接触点を復元するため、差分点だけでなく元形状上のサポート点も保持する。
    struct Simplex
    {
        struct Vertex
        {
            math::Vector3 point;  ///< @note Minkowski 差空間の点 (suppA - suppB)
            math::Vector3 suppA;  ///< @note shape A 上のサポート点
            math::Vector3 suppB;  ///< @note shape B 上のサポート点
        };

        std::array<Vertex, 4> verts; ///< 差空間の支持点と元の支持点を格納する単体の頂点配列。
        int size = 0; ///< verts の先頭から有効な頂点の個数。

        /// @brief 頂点を空にする。
        void Clear()              { size = 0; }
        /// @brief 頂点を末尾へ追加する。4 頂点を超えないこと。
        /// @param[in] v 追加する頂点。
        void Add(const Vertex& v) { verts[size++] = v; }

        /// @brief 単体を 1 頂点（点）に置き換える。
        /// @param[in] a 新しい頂点。
        void Set(const Vertex& a)
        {
            verts[0] = a;
            size = 1;
        }
        /// @brief 単体を 2 頂点（線分）に置き換える。
        /// @param[in] a 1 番目の頂点。
        /// @param[in] b 2 番目の頂点。
        void Set(const Vertex& a, const Vertex& b)
        {
            verts[0] = a;
            verts[1] = b;
            size = 2;
        }
        /// @brief 単体を 3 頂点（三角形）に置き換える。
        /// @param[in] a 1 番目の頂点。
        /// @param[in] b 2 番目の頂点。
        /// @param[in] c 3 番目の頂点。
        void Set(const Vertex& a, const Vertex& b, const Vertex& c)
        {
            verts[0] = a;
            verts[1] = b;
            verts[2] = c;
            size = 3;
        }
        /// @brief 単体を 4 頂点（四面体）に置き換える。
        /// @param[in] a 1 番目の頂点。
        /// @param[in] b 2 番目の頂点。
        /// @param[in] c 3 番目の頂点。
        /// @param[in] d 4 番目の頂点。
        void Set(const Vertex& a, const Vertex& b, const Vertex& c, const Vertex& d)
        {
            verts[0] = a;
            verts[1] = b;
            verts[2] = c;
            verts[3] = d;
            size = 4;
        }
    };

    struct GJKResult
    {
        bool intersects = false; ///< 2 つの凸形状が互いに交差しているかどうか。

        /// @note closestA / closestB / distance は GJK_Distance だけが埋める。
        /// @note GJK_Intersect は «当たったか» しか答えないので 0 のまま残る。
        math::Vector3 closestA;            ///< @note shape A 上で shape B に最も近い点
        math::Vector3 closestB;            ///< @note shape B 上で shape A に最も近い点
        float         distance   = 0.0f;   ///< @note 2 形状の隙間 [m] (= |closestA - closestB|)

        Simplex simplex;   ///< @note 交差時の最終単体 (EPA に渡す用)。非交差時は使わない。
    };

    /// @brief GJK 交差判定。当たったかどうかだけを答える。交差時は EPA に渡せる Simplex を result.simplex に残す。
    /// @param[in] maxIterations 最大反復数 (通常 32 で収束)。
    /// @note 距離を出さない理由: NarrowPhase が毎フレーム呼ぶ経路で、必要なのは真偽と貫通量 (EPA の仕事) だけ。
    /// @note «当たっていない» と分かった時点で打ち切れるので、隙間の距離まで詰める反復を全ペアに払わせない。
    /// @note 距離が要る場合は GJK_Distance を使う。
    /// @see https://realtimecollisiondetection.net/ Ericson, Real-Time Collision Detection, §9.5 The Gilbert-Johnson-Keerthi Algorithm。
    FBZZ_PHYSICS_API GJKResult GJK_Intersect(
        const void* shapeA, SupportFn supportA,
        const void* shapeB, SupportFn supportB,
        int maxIterations = 32);

    /// @brief 非交差時の隙間と、両形状上の最近傍点を求める。
    /// @param[in] tolerance 距離の上界と下界の差がこれを切ったら収束とみなす [m]。
    /// @note 重なっていた場合は intersects = true を返すだけで、貫通量は測らない (EPA の仕事)。
    /// @note 最近傍点は «終了時の単体の上で原点に最も近い点» の重心座標から、元形状上のサポート点を
    /// @note 同じ重みで混ぜて復元する。平らな面どうしが向かい合う配置のように一意に決まらない場合は、
    /// @note その集合の中の 1 点が返る (距離は一意なので常に正しい)。
    FBZZ_PHYSICS_API GJKResult GJK_Distance(
        const void* shapeA, SupportFn supportA,
        const void* shapeB, SupportFn supportB,
        int   maxIter   = 32,
        float tolerance = 1.0e-4f);

    /// @brief 単体から原点に向かう最短方向を更新する。
    /// @return 原点を含む場合 true。
    FBZZ_PHYSICS_API bool DoSimplex(Simplex& simplex, math::Vector3& direction);

} // namespace fbzz::physics
