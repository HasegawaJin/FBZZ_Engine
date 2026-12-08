/// @file    RenderComponents.cs
/// @brief   線・Sprite・Trail・Meshの型付き操作と実rowの寿命を扱う。
/// @author  Hasegawa Jin
/// @date    2026-10-06
using System;
using System.Buffers;
using System.Globalization;
namespace Fbzz;

/// @brief LineRenderer の点列と幅を解釈する空間。LOCAL は所有オブジェクトのローカル、WORLD はワールド空間。
public enum LineSpace { LOCAL = 0, WORLD = 1 }

/// @brief 移動の軌跡を帯状メッシュとして描く Trail の型付き facade。書き込み系は Play 中だけ許可される。
public sealed class TrailRenderer : RenderComponent
{
    internal TrailRenderer(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.TRAIL, token) { }
    /// @brief Trail の描画と記録が有効か。書き込みは SetEnabled(value) と同じで、無効化時は記録済みの点を消す。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public bool Enabled { get => Read(TrailRendererSelector.GET_ENABLED).Flag; set => SetEnabled(value); }
    /// @brief Trail の有効状態を設定する。
    /// @param enabled true で記録と描画を再開する。
    /// @param clearWhenDisabled true なら無効化する時に記録済みの軌跡を消す。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetEnabled(bool enabled, bool clearWhenDisabled = true) => Write(TrailRendererSelector.SET_ENABLED, enabled ? 1 : 0, [clearWhenDisabled ? 1f : 0f]);
    /// @brief 軌跡の点が残る時間 [s]。負値は拒否される。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live", Units = "s")]
    public float Duration { get => Read(TrailRendererSelector.GET_DURATION).Scalar; set => Write(TrailRendererSelector.SET_DURATION, values: [value]); }
    /// @brief 現在記録されている軌跡の点の数。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int PointCount => Read(TrailRendererSelector.GET_POINT_COUNT).Int32;
    /// @brief 記録済みの軌跡の点をすべて消す。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Clear() => Write(TrailRendererSelector.CLEAR);
    /// @brief 軌跡に保持する点の上限。2 未満は拒否される。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public int MaxPoints { get => Read(TrailRendererSelector.GET_MAX_POINTS).Int32; set => Write(TrailRendererSelector.SET_MAX_POINTS, value); }
    /// @brief 軌跡の点を追加する条件を設定する。
    /// @param interval 点を追加する最小の時間間隔 [s]。負値は拒否される。
    /// @param minimumDistance 先端から点を追加するための最小移動距離 [m] (ワールド)。負値は拒否される。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "interval=s", "minimumDistance=m" })]
    public void SetSampling(float interval, float minimumDistance) => Write(TrailRendererSelector.SET_SAMPLING, values: [interval, minimumDistance]);
    /// @brief 軌跡の先端側と末端側の幅を設定する。負値は拒否される。
    /// @param start 先端 (最新の点) の幅 [m]。
    /// @param end 末端 (最古の点) の幅 [m]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Units = "m")]
    public void SetWidths(float start, float end) => Write(TrailRendererSelector.SET_WIDTHS, values: [start, end]);
    /// @brief 軌跡の先端側と末端側の色を設定する。
    /// @param start 先端の線形 RGBA。
    /// @param end 末端の線形 RGBA。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Units = "linear_rgba")]
    public void SetColors(Vector4 start, Vector4 end) => Write(TrailRendererSelector.SET_COLORS, values: [start.X, start.Y, start.Z, start.W, end.X, end.Y, end.Z, end.W]);
    /// @brief 先端から末端へ幅が変わる補間の種類。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public TrailWidthEasing WidthEasing { get => (TrailWidthEasing)Read(TrailRendererSelector.GET_WIDTH_EASING).Int32; set => Write(TrailRendererSelector.SET_WIDTH_EASING, (long)value); }
    /// @brief リボン断面の向きの基準。カメラ向きか、ワールドの上方向基準かを選ぶ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public TrailAlignment Alignment { get => (TrailAlignment)Read(TrailRendererSelector.GET_ALIGNMENT).Int32; set => Write(TrailRendererSelector.SET_ALIGNMENT, (long)value); }
    /// @brief 帯の UV を軌跡の長さへ伸ばすか、繰り返すか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public TrailUVMode UVMode { get => (TrailUVMode)Read(TrailRendererSelector.GET_UV_MODE).Int32; set => Write(TrailRendererSelector.SET_UV_MODE, (long)value); }
    /// @brief 点の間を滑らかにつなぐ追加分割数。範囲は 0 から 8。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public int SmoothSubdivisions { get => Read(TrailRendererSelector.GET_SMOOTH_SUBDIVISIONS).Int32; set => Write(TrailRendererSelector.SET_SMOOTH_SUBDIVISIONS, value); }
    /// @brief 軌跡の起点をスケルトンのボーンへ取り付ける。
    /// @param name ボーン名。空文字列は拒否される。
    /// @param offset ボーンローカル座標でのオフセット [m]。
    /// @throws ArgumentNullException name が null の時。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Units = "m", Coordinate = "bone_local")]
    public void SetAttachBone(string name, Vector3 offset = default)
    {
        ArgumentNullException.ThrowIfNull(name);
        Write(TrailRendererSelector.SET_ATTACH_BONE, values: [offset.X, offset.Y, offset.Z], text: [name]);
    }
    /// @brief ボーンへの取り付けを解除する。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void ClearAttachBone() => Write(TrailRendererSelector.CLEAR_ATTACH_BONE);
    /// @brief 1 フレームでこの距離 [m] (ワールド) 以上跳んだ時に点列を捨てて描き直す距離。0 で切らない。負値は拒否される。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live", Units = "m")]
    public float BreakDistance { get => Read(TrailRendererSelector.GET_BREAK_DISTANCE).Scalar; set => Write(TrailRendererSelector.SET_BREAK_DISTANCE, values: [value]); }
    /// @brief 帯の UV の流れ方を設定する。
    /// @param scrollSpeed UV の流れる速さ [uv/s]。
    /// @param tiling UV の繰り返し倍率。負値は拒否される。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "scrollSpeed=uv/s", "tiling=ratio" })]
    public void SetUV(float scrollSpeed, float tiling) => Write(TrailRendererSelector.SET_UV, values: [scrollSpeed, tiling]);
    /// @brief 軌跡の描画に使う共有マテリアル。未設定なら default。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public MaterialAssetRef SharedMaterial
    {
        get
        {
            string value = Read(TrailRendererSelector.GET_SHARED_MATERIAL).String;
            return value.Length == 0 ? default : new(value);
        }
    }
    /// @brief 共有マテリアルを差し替える。
    /// @param value 差し替え先のマテリアル参照。
    /// @return 資産が無い、または種類が違えば false で何も変えない。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "false_for_missing_or_wrong_asset_without_changes")]
    public bool TrySetSharedMaterial(MaterialAssetRef value) => Write(TrailRendererSelector.TRY_SET_SHARED_MATERIAL, text: [value.Reference]).Flag;
}
/// @brief 描画中のメッシュの過去の姿を残像として残す MeshTrail の型付き facade。書き込み系は Play 中だけ許可される。
public sealed class MeshTrail : RenderComponent
{
    internal MeshTrail(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.MESH_TRAIL, token) { }
    /// @brief 残像の記録と描画が有効か。書き込みは SetEnabled(value) と同じ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public bool Enabled { get => Read(MeshTrailSelector.GET_ENABLED).Flag; set => SetEnabled(value); }
    /// @brief 残像の有効状態を設定する。
    /// @param enabled true で記録と描画を再開する。
    /// @param clearWhenDisabled true なら無効化する時に記録済みの残像を消す。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetEnabled(bool enabled, bool clearWhenDisabled = true) => Write(MeshTrailSelector.SET_ENABLED, enabled ? 1 : 0, [clearWhenDisabled ? 1f : 0f]);
    /// @brief 残像が残る時間 [s]。負値は拒否される。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live", Units = "s")]
    public float Duration { get => Read(MeshTrailSelector.GET_DURATION).Scalar; set => Write(MeshTrailSelector.SET_DURATION, values: [value]); }
    /// @brief 現在記録されている残像の標本数。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int SampleCount => Read(MeshTrailSelector.GET_SAMPLE_COUNT).Int32;
    /// @brief 記録済みの残像をすべて消す。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Clear() => Write(MeshTrailSelector.CLEAR);
    /// @brief 残像に保持する標本の上限。1 未満は拒否される。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public int MaxSamples { get => Read(MeshTrailSelector.GET_MAX_SAMPLES).Int32; set => Write(MeshTrailSelector.SET_MAX_SAMPLES, value); }
    /// @brief 残像の標本を追加する条件を設定する。
    /// @param interval 標本を追加する最小の時間間隔 [s]。負値は拒否される。
    /// @param minimumDistance 標本を追加する最小の移動距離 [m]。負値は拒否される。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "interval=s", "minimumDistance=m" })]
    public void SetSampling(float interval, float minimumDistance) => Write(MeshTrailSelector.SET_SAMPLING, values: [interval, minimumDistance]);
    /// @brief 残像の新しい側と古い側の色を設定する。
    /// @param start 新しい標本の線形 RGBA。
    /// @param end 古い標本の線形 RGBA。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Units = "linear_rgba")]
    public void SetColors(Vector4 start, Vector4 end) => Write(MeshTrailSelector.SET_COLORS, values: [start.X, start.Y, start.Z, start.W, end.X, end.Y, end.Z, end.W]);
    /// @brief 残像を両面描画するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public bool DoubleSided { get => Read(MeshTrailSelector.GET_DOUBLE_SIDED).Flag; set => Write(MeshTrailSelector.SET_DOUBLE_SIDED, value ? 1 : 0); }
    /// @brief 残像から除外するサブメッシュ番号を追加する。
    /// @param index 除外するメッシュ番号。負値は拒否される。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void AddExcludedMeshIndex(int index) => Write(MeshTrailSelector.ADD_EXCLUDED_MESH_INDEX, index);
    /// @brief 追加した除外メッシュ番号をすべて消す。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void ClearExcludedMeshIndices() => Write(MeshTrailSelector.CLEAR_EXCLUDED_MESH_INDICES);
    /// @brief 残像の描画に使う共有マテリアル。未設定なら default。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public MaterialAssetRef SharedMaterial
    {
        get
        {
            string value = Read(MeshTrailSelector.GET_SHARED_MATERIAL).String;
            return value.Length == 0 ? default : new(value);
        }
    }
    /// @brief 共有マテリアルを差し替える。
    /// @param value 差し替え先のマテリアル参照。
    /// @return 資産が無い、または種類が違えば false で何も変えない。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "false_for_missing_or_wrong_asset_without_changes")]
    public bool TrySetSharedMaterial(MaterialAssetRef value) => Write(MeshTrailSelector.TRY_SET_SHARED_MATERIAL, text: [value.Reference]).Flag;
}

/// @brief MeshRenderer へ渡す 1 頂点。位置・法線・接線はメッシュローカル、色は線形 RGBA。
public readonly struct MeshVertex
{
    /// @brief 頂点を作る。
    /// @param position メッシュローカルの位置 [m]。
    /// @param normal メッシュローカルの法線方向。
    /// @param tangent メッシュローカルの接線方向。
    /// @param uv テクスチャ座標。
    /// @param color 線形 RGBA。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", ParameterCoordinates = new[] { "position=local", "normal=local_direction", "tangent=local_direction" })]
    public MeshVertex(Vector3 position, Vector3 normal, Vector3 tangent, Vector2 uv, Vector4 color)
    { Position = position; Normal = normal; Tangent = tangent; UV = uv; Color = color; }
    /// @brief メッシュローカルの位置 [m]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "m", Coordinate = "local")]
    public Vector3 Position { get; }
    /// @brief メッシュローカルの法線方向。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Coordinate = "local_direction")]
    public Vector3 Normal { get; }
    /// @brief メッシュローカルの接線方向。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Coordinate = "local_direction")]
    public Vector3 Tangent { get; }
    /// @brief テクスチャ座標。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "uv")]
    public Vector2 UV { get; }
    /// @brief 頂点の線形 RGBA。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "linear_rgba")]
    public Vector4 Color { get; }
    internal bool IsFinite => Position.IsFinite && Normal.IsFinite && Tangent.IsFinite && float.IsFinite(UV.X) && float.IsFinite(UV.Y)
        && float.IsFinite(Color.X) && float.IsFinite(Color.Y) && float.IsFinite(Color.Z) && float.IsFinite(Color.W);
    internal void Encode(Span<float> target)
    {
        target[0] = Position.X; target[1] = Position.Y; target[2] = Position.Z;
        target[3] = Normal.X; target[4] = Normal.Y; target[5] = Normal.Z;
        target[6] = Tangent.X; target[7] = Tangent.Y; target[8] = Tangent.Z;
        target[9] = UV.X; target[10] = UV.Y;
        target[11] = Color.X; target[12] = Color.Y; target[13] = Color.Z; target[14] = Color.W;
    }
    internal static MeshVertex Decode(NativeServiceResult packet, int offset) => new(
        new(packet.Value(offset), packet.Value(offset + 1), packet.Value(offset + 2)),
        new(packet.Value(offset + 3), packet.Value(offset + 4), packet.Value(offset + 5)),
        new(packet.Value(offset + 6), packet.Value(offset + 7), packet.Value(offset + 8)),
        new(packet.Value(offset + 9), packet.Value(offset + 10)),
        new(packet.Value(offset + 11), packet.Value(offset + 12), packet.Value(offset + 13), packet.Value(offset + 14)));
}
/// @brief 静的モデル、プリミティブ、または手続き生成した三角形メッシュを描く MeshRenderer の型付き facade。
public sealed class MeshRenderer : RenderComponent
{
    private const int VERTEX_FLOAT_COUNT = 15; // 位置・法線・接線・UV・色を順に格納する1頂点の要素数。
    private const int VERTEX_PAGE_VERTEX_COUNT = 128; // 1回のネイティブ要求で転送する頂点数の上限。
    internal const int VERTEX_PAGE_FLOAT_CAPACITY = VERTEX_PAGE_VERTEX_COUNT * VERTEX_FLOAT_COUNT; // 頂点追記の値パケット容量。
    internal const uint VERTEX_PAGE_SELECTOR = (uint)MeshRendererSelector.APPEND_VERTEX_PAGE; // 頂点を未公開の候補へ追記する操作番号。

    internal MeshRenderer(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.MESH_RENDERER, token) { }
    /// @brief メッシュを描画するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Read(MeshRendererSelector.GET_ENABLED).Flag; set => Write(MeshRendererSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief メッシュが影を落とすか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool CastShadows { get => Read(MeshRendererSelector.GET_CAST_SHADOWS).Flag; set => Write(MeshRendererSelector.SET_CAST_SHADOWS, value ? 1 : 0); }
    /// @brief 描画するモデルとサブメッシュを差し替える。手続き生成したメッシュは破棄される。
    /// @param model モデル資産の参照。
    /// @param submesh 先頭 LOD 内のサブメッシュ番号。
    /// @return モデルが無い、またはサブメッシュ番号が範囲外なら false で何も変えない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_model_or_invalid_submesh_without_changes")]
    public bool TrySetModel(ModelAssetRef model, int submesh = 0) => Write(MeshRendererSelector.TRY_SET_MODEL, submesh, text: [model.Reference]).Flag;
    /// @brief 組み込みのプリミティブ形状へ差し替える。手続き生成したメッシュは破棄される。
    /// @param primitive 形状。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void SetPrimitive(PrimitiveMesh primitive) => Write(MeshRendererSelector.SET_PRIMITIVE, (long)primitive);
    /// @brief 現在のメッシュの頂点数。メッシュが無ければ 0。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int VertexCount => Read(MeshRendererSelector.GET_VERTEX_COUNT).Int32;
    /// @brief 現在のメッシュの添字数。メッシュが無ければ 0。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int IndexCount => Read(MeshRendererSelector.GET_INDEX_COUNT).Int32;
    /// @brief 手続き生成したメッシュとモデルの割り当てを外す。有効状態は保たれる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void Clear() => Write(MeshRendererSelector.CLEAR);
    /// @brief 手続き生成したメッシュに使うマテリアルを設定する。
    /// @param material マテリアル資産の参照。
    /// @return 資産が無い、または種類が違えば false で何も変えない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_or_wrong_asset_without_changes")]
    public bool TrySetProceduralMaterial(MaterialAssetRef material) => Write(MeshRendererSelector.TRY_SET_PROCEDURAL_MATERIAL, text: [material.Reference]).Flag;
    /// @brief 手続き生成するメッシュを頂点列と添字列で丸ごと差し替える。時計回りを表とする三角形リスト。添字が不正なら例外で、メッシュは変更しない。
    /// @param vertices 頂点列。ローカル座標。
    /// @param indices 三角形の頂点の添字。3 つで 1 枚。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Coordinate = "local", Failure = "invalid_vertex_index_or_transfer_throws_without_mesh_changes", Summary = "Atomically replaces a clockwise triangle mesh; transfer packet capacity does not limit total mesh size.")]
    public void Apply(ReadOnlySpan<MeshVertex> vertices, ReadOnlySpan<uint> indices) => Transfer(vertices, indices, false);
    /// @brief 添字を変えずに頂点だけを置き換える。
    /// @param vertices 新しい頂点列。現在の頂点数と同数であること。
    /// @throws ArgumentOutOfRangeException 非有限の成分を含む時。
    /// @throws InvalidOperationException 頂点数が合わない、または転送が失敗した時。メッシュは変わらない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Coordinate = "local", Failure = "vertex_count_mismatch_or_invalid_transfer_throws_without_mesh_changes")]
    public void UpdateVertices(ReadOnlySpan<MeshVertex> vertices) => Transfer(vertices, default, true);
    void Transfer(ReadOnlySpan<MeshVertex> vertices, ReadOnlySpan<uint> indices, bool update)
    {
        foreach (MeshVertex vertex in vertices)
        {
            if (!vertex.IsFinite) throw new ArgumentOutOfRangeException(nameof(vertices));
        }
        if (indices.Length % 3 != 0) throw new ArgumentException("Triangle indices must be triples.", nameof(indices));
        foreach (uint index in indices)
        {
            if (index >= vertices.Length) throw new ArgumentOutOfRangeException(nameof(indices));
        }
        long counts = unchecked((long)((ulong)(uint)vertices.Length | ((ulong)(uint)indices.Length << 32)));
        long token = Write(MeshRendererSelector.BEGIN_MESH_TRANSFER, counts, [update ? 1f : 0f]).Integer;
        if (token <= 0) throw new InvalidOperationException("Invalid mesh reception.");
        try
        {
            AppendVertexPages(token, vertices);
            AppendIndexPages(token, indices);
            Write(MeshRendererSelector.COMMIT_MESH_TRANSFER, token);
            token = 0;
        }
        finally
        {
            if (token != 0) AbortTransfer(token);
        }
    }
    /// @brief 連続した頂点をまとめて渡す。受信側では全ページが揃ってから形状を更新する。
    void AppendVertexPages(long token, ReadOnlySpan<MeshVertex> vertices)
    {
        Span<float> packet = stackalloc float[VERTEX_PAGE_FLOAT_CAPACITY];
        for (int offset = 0; offset < vertices.Length;)
        {
            int count = Math.Min(VERTEX_PAGE_VERTEX_COUNT, vertices.Length - offset);
            for (int index = 0; index < count; index++)
            {
                vertices[offset + index].Encode(packet.Slice(index * VERTEX_FLOAT_COUNT, VERTEX_FLOAT_COUNT));
            }
            Write(MeshRendererSelector.APPEND_VERTEX_PAGE, token, packet[..(count * VERTEX_FLOAT_COUNT)], [Number(offset)]);
            offset += count;
        }
    }
    /// @brief 添字を、先頭に開始位置を置いた文字列のページにして渡す。
    void AppendIndexPages(long token, ReadOnlySpan<uint> indices)
    {
        string[] indexPacket = ArrayPool<string>.Shared.Rent(128);
        try
        {
            for (int offset = 0; offset < indices.Length;)
            {
                int count = Math.Min(127, indices.Length - offset);
                indexPacket[0] = Number(offset);
                for (int index = 0; index < count; index++)
                {
                    indexPacket[index + 1] = indices[offset + index].ToString(CultureInfo.InvariantCulture);
                }
                Write(MeshRendererSelector.APPEND_INDEX_PAGE, token, text: indexPacket.AsSpan(0, count + 1));
                offset += count;
            }
        }
        finally
        {
            ArrayPool<string>.Shared.Return(indexPacket, clearArray: true);
        }
    }
    /// @brief 転送を中止する。中止の失敗は、元の例外を隠さないよう握りつぶす。
    void AbortTransfer(long token)
    {
        try
        {
            Write(MeshRendererSelector.ABORT_MESH_TRANSFER, token);
        }
        catch (Exception)
        {
            // 元の失敗を優先する。受信側の未確定の候補は呼び出しの終了で破棄される。
        }
    }
    /// @brief 現在のメッシュの頂点を読み出す。
    /// @param output 書き込み先。VertexCount 以上の長さが必要。
    /// @return 容量不足なら必要数と書き込み数 0 を返し、output は変わらない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Coordinate = "local", Failure = "insufficient_capacity_returns_required_written_zero; failure_preserves_output")]
    public CollectionReadResult GetVertices(Span<MeshVertex> output)
    {
        int count = VertexCount;
        if (output.Length < count) return new(count, 0);
        MeshVertex[] staged = ArrayPool<MeshVertex>.Shared.Rent(count);
        try
        {
            for (int offset = 0; offset < count;)
            {
                NativeServiceResult packet = Read(MeshRendererSelector.GET_VERTEX_PAGE, offset, [Number(count)]);
                if (packet.ValueCount == 0 || packet.ValueCount % VERTEX_FLOAT_COUNT != 0 || packet.ValueCount / VERTEX_FLOAT_COUNT > count - offset)
                {
                    throw new InvalidOperationException("Invalid vertex page.");
                }
                for (int index = 0; index < packet.ValueCount; index += VERTEX_FLOAT_COUNT)
                {
                    staged[offset++] = MeshVertex.Decode(packet, index);
                }
            }
            staged.AsSpan(0, count).CopyTo(output);
            return new(count, count);
        }
        finally
        {
            ArrayPool<MeshVertex>.Shared.Return(staged);
        }
    }
    /// @brief 現在のメッシュの添字を読み出す。
    /// @param output 書き込み先。IndexCount 以上の長さが必要。
    /// @return 容量不足なら必要数と書き込み数 0 を返し、output は変わらない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Failure = "insufficient_capacity_returns_required_written_zero; failure_preserves_output")]
    public CollectionReadResult GetIndices(Span<uint> output)
    {
        int count = IndexCount;
        if (output.Length < count) return new(count, 0);
        uint[] staged = ArrayPool<uint>.Shared.Rent(count);
        try
        {
            for (int offset = 0; offset < count;)
            {
                NativeServiceResult packet = Read(MeshRendererSelector.GET_INDEX_PAGE, offset, [Number(count)]);
                if (packet.Text.Length == 0 || packet.Text.Length > count - offset) throw new InvalidOperationException("Invalid index page.");
                foreach (string text in packet.Text)
                {
                    staged[offset++] = uint.Parse(text, NumberStyles.None, CultureInfo.InvariantCulture);
                }
            }
            staged.AsSpan(0, count).CopyTo(output);
            return new(count, count);
        }
        finally
        {
            ArrayPool<uint>.Shared.Return(staged);
        }
    }
}
/// @brief スキニングされたモデルを描く SkinnedMeshRenderer の型付き facade。
public sealed class SkinnedMeshRenderer : RenderComponent
{
    internal SkinnedMeshRenderer(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.SKINNED_MESH_RENDERER, token) { }
    /// @brief スキンメッシュを描画するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Read(SkinnedMeshRendererSelector.GET_ENABLED).Flag; set => Write(SkinnedMeshRendererSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief スキンメッシュが影を落とすか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool CastShadows { get => Read(SkinnedMeshRendererSelector.GET_CAST_SHADOWS).Flag; set => Write(SkinnedMeshRendererSelector.SET_CAST_SHADOWS, value ? 1 : 0); }
    /// @brief 描画するスキンモデルを差し替える。
    /// @param model モデル資産の参照。
    /// @return モデルが無い、またはスキンを持たなければ false で何も変えない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_or_non_skinned_model_without_changes")]
    public bool TrySetModel(ModelAssetRef model) => Write(SkinnedMeshRendererSelector.TRY_SET_MODEL, text: [model.Reference]).Flag;
}

/// @brief 線の断面形状。RIBBON は平らな帯、TUBE は円筒。
public enum LineShape { RIBBON = 0, TUBE = 1 }
/// @brief スプライトの描き方。SIMPLE は 1 枚、SLICED は 9 分割、TILED は繰り返し。
public enum SpriteDrawMode { SIMPLE = 0, SLICED = 1, TILED = 2 }
/// @brief Trail の帯の向き。CAMERA_FACING はカメラへ向け、WORLD_UP はワールドの上方向を基準にする。
public enum TrailAlignment { CAMERA_FACING = 0, WORLD_UP = 1 }
/// @brief Trail の UV の割り当て。STRETCH は軌跡全体へ伸ばし、TILE は繰り返す。
public enum TrailUVMode { STRETCH = 0, TILE = 1 }
/// @brief Trail の幅を先端から末端へ変える補間。LINEAR は線形、EASE_IN / EASE_OUT / EASE_IN_OUT は緩急つき。
public enum TrailWidthEasing { LINEAR = 0, EASE_IN = 1, EASE_OUT = 2, EASE_IN_OUT = 3 }
/// @brief MeshRenderer.SetPrimitive で選べる組み込み形状。
public enum PrimitiveMesh { CUBE = 0, SPHERE = 1, PLANE = 2, QUAD = 3, CYLINDER = 4, CONE = 5, TORUS = 6, CAPSULE = 7 }

/// @brief 描画系 native component facade の共通基底。selector の呼び出しを Read / Write に分けて包む。
public abstract class RenderComponent : NativeComponent
{
    private protected RenderComponent(GameObject owner, uint kind, ulong token) : base(owner, kind, token) { }
    /// @brief selector 列挙から読み取りの selector を呼ぶ。サービス番号と selector 番号は契約表から決まる。
    private protected NativeServiceResult Read<TSelector>(TSelector selector, long integer = 0, ReadOnlySpan<string> text = default) where TSelector : unmanaged, Enum
        => Invoke(selector, integer, text: text);
    /// @brief selector 列挙から書き込みの selector を呼ぶ。
    private protected NativeServiceResult Write<TSelector>(TSelector selector, long integer = 0, ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default) where TSelector : unmanaged, Enum
        => Invoke(selector, integer, values, text);
    private protected static string Number(int value) => value.ToString(CultureInfo.InvariantCulture);
}

/// @brief 点列を帯または円筒の線として描く LineRenderer の型付き facade。
public sealed class LineRenderer : RenderComponent
{
    private const int POSITION_PAGE_POINT_COUNT = 42; // 1回のネイティブ要求で転送する点の数の上限。

    internal LineRenderer(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.LINE_RENDERER, token) { }
    /// @brief 線を描画するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Read(LineRendererSelector.GET_ENABLED).Flag; set => Write(LineRendererSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 線の始点側の線形 RGBA。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "linear_rgba")]
    public Vector4 StartColor { get => Read(LineRendererSelector.GET_START_COLOR).Vector4; set => Write(LineRendererSelector.SET_START_COLOR, values: [value.X, value.Y, value.Z, value.W]); }
    /// @brief 線の終点側の線形 RGBA。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "linear_rgba")]
    public Vector4 EndColor { get => Read(LineRendererSelector.GET_END_COLOR).Vector4; set => Write(LineRendererSelector.SET_END_COLOR, values: [value.X, value.Y, value.Z, value.W]); }
    /// @brief 始点側の線幅 [m]。Space で選んだ空間の長さ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "m", Coordinate = "selected_line_space")]
    public float StartWidth { get => Read(LineRendererSelector.GET_START_WIDTH).Scalar; set => Write(LineRendererSelector.SET_START_WIDTH, values: [value]); }
    /// @brief 終点側の線幅 [m]。Space で選んだ空間の長さ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "m", Coordinate = "selected_line_space")]
    public float EndWidth { get => Read(LineRendererSelector.GET_END_WIDTH).Scalar; set => Write(LineRendererSelector.SET_END_WIDTH, values: [value]); }
    /// @brief 点列と幅を解釈する空間。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public LineSpace Space { get => (LineSpace)Read(LineRendererSelector.GET_SPACE).Int32; set => Write(LineRendererSelector.SET_SPACE, (long)value); }
    /// @brief 最後の点と最初の点をつないで閉じるか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Loop { get => Read(LineRendererSelector.GET_LOOP).Flag; set => Write(LineRendererSelector.SET_LOOP, value ? 1 : 0); }
    /// @brief 線の幅方向を常にカメラへ向けるか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Billboard { get => Read(LineRendererSelector.GET_BILLBOARD).Flag; set => Write(LineRendererSelector.SET_BILLBOARD, value ? 1 : 0); }
    /// @brief 線の断面形状。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public LineShape Shape { get => (LineShape)Read(LineRendererSelector.GET_SHAPE).Int32; set => Write(LineRendererSelector.SET_SHAPE, (long)value); }
    /// @brief TUBE の時の断面の分割数。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int RadialSegments { get => Read(LineRendererSelector.GET_RADIAL_SEGMENTS).Int32; set => Write(LineRendererSelector.SET_RADIAL_SEGMENTS, (long)value); }
    /// @brief 描画順を決める Sorting Layer の番号。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int SortingLayer { get => Read(LineRendererSelector.GET_SORTING_LAYER).Int32; set => Write(LineRendererSelector.SET_SORTING_LAYER, (long)value); }
    /// @brief 同じ Sorting Layer 内の描画順。大きいほど手前。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int OrderInLayer { get => Read(LineRendererSelector.GET_ORDER_IN_LAYER).Int32; set => Write(LineRendererSelector.SET_ORDER_IN_LAYER, (long)value); }
    /// @brief 線を構成する点の数。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int PositionCount => Read(LineRendererSelector.GET_POSITION_COUNT).Int32;
    /// @brief 点を 1 つ読む。
    /// @param index 点の番号。
    /// @return Space で選んだ空間の位置 [m]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Coordinate = "selected_line_space")]
    public Vector3 GetPosition(int index) => Read(LineRendererSelector.GET_POSITION, index).Vector3;
    /// @brief 経路を 2 点だけにする。
    /// @param start 始点 [m]。
    /// @param end 終点 [m]。
    /// @param worldSpace true ならワールド座標、false なら所有オブジェクトのローカル座標として解釈する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "start=m", "end=m" }, Summary = "Replaces the path with two points; worldSpace selects world or local coordinates.")]
    public void SetLine(Vector3 start, Vector3 end, bool worldSpace = true) => Write(LineRendererSelector.SET_LINE, worldSpace ? 1 : 0, [start.X, start.Y, start.Z, end.X, end.Y, end.Z]);
    /// @brief 始点側と終点側の色を設定する。
    /// @param start 始点の線形 RGBA。
    /// @param end 終点の線形 RGBA。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Units = "linear_rgba")]
    public void SetColors(Vector4 start, Vector4 end) => Write(LineRendererSelector.SET_COLORS, values: [start.X, start.Y, start.Z, start.W, end.X, end.Y, end.Z, end.W]);
    /// @brief 始点側と終点側の線幅を設定する。
    /// @param start 始点の幅 [m]。
    /// @param end 終点の幅 [m]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Units = "m")]
    public void SetWidths(float start, float end) => Write(LineRendererSelector.SET_WIDTHS, values: [start, end]);
    /// @brief 線の描画に使う共有マテリアル。未設定なら default。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public MaterialAssetRef SharedMaterial
    {
        get
        {
            string value = Read(LineRendererSelector.GET_SHARED_MATERIAL).String;
            return value.Length == 0 ? default : new(value);
        }
    }
    /// @brief 共有マテリアルを差し替える。
    /// @param value 差し替え先のマテリアル参照。
    /// @return 資産が無い、または種類が違えば false で何も変えない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_or_wrong_asset_without_changes")]
    public bool TrySetSharedMaterial(MaterialAssetRef value) => Write(LineRendererSelector.TRY_SET_SHARED_MATERIAL, text: [value.Reference]).Flag;
    /// @brief 経路の全点を一度に差し替える。入力が不正なら例外で、経路は変更しない。
    /// @param positions 点列 [m]。
    /// @param worldSpace true ならワールド座標、false なら所有オブジェクトのローカル座標として解釈する。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Units = "m", Coordinate = "selected_line_space", Failure = "invalid_input_or_transfer_throws_without_path_changes", Summary = "Atomically replaces every point; internal packet size does not limit the path length.")]
    public void SetPositions(ReadOnlySpan<Vector3> positions, bool worldSpace = true)
    {
        foreach (Vector3 value in positions)
        {
            if (!value.IsFinite) throw new ArgumentOutOfRangeException(nameof(positions));
        }
        long token = Write(LineRendererSelector.BEGIN_POSITION_TRANSFER, positions.Length, [worldSpace ? 1f : 0f]).Integer;
        if (token <= 0) throw new InvalidOperationException("Invalid line reception.");
        try
        {
            AppendPositionPages(token, positions);
            Write(LineRendererSelector.COMMIT_POSITION_TRANSFER, token);
            token = 0;
        }
        finally
        {
            if (token != 0) AbortTransfer(token);
        }
    }
    /// @brief 点をページに分けて渡す。受信側では全ページが揃ってから点列を更新する。
    void AppendPositionPages(long token, ReadOnlySpan<Vector3> positions)
    {
        Span<float> packet = stackalloc float[POSITION_PAGE_POINT_COUNT * 3];
        for (int offset = 0; offset < positions.Length;)
        {
            int count = Math.Min(POSITION_PAGE_POINT_COUNT, positions.Length - offset);
            for (int index = 0; index < count; index++)
            {
                Vector3 point = positions[offset + index];
                packet[index * 3] = point.X;
                packet[index * 3 + 1] = point.Y;
                packet[index * 3 + 2] = point.Z;
            }
            Write(LineRendererSelector.APPEND_POSITION_PAGE, token, packet[..(count * 3)], [Number(offset)]);
            offset += count;
        }
    }
    /// @brief 転送を中止する。中止の失敗は、元の例外を隠さないよう握りつぶす。
    void AbortTransfer(long token)
    {
        try
        {
            Write(LineRendererSelector.ABORT_POSITION_TRANSFER, token);
        }
        catch (Exception)
        {
            // 元の失敗を優先する。受信側の未確定の候補は呼び出しの終了で破棄される。
        }
    }
    /// @brief 点列をすべて読み出す。
    /// @param output 書き込み先。PositionCount 以上の長さが必要。
    /// @return 容量不足なら必要数と書き込み数 0 を返し、output は変わらない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Coordinate = "selected_line_space", Failure = "insufficient_capacity_returns_required_written_zero; failure_preserves_output")]
    public CollectionReadResult GetPositions(Span<Vector3> output)
    {
        int count = PositionCount;
        if (output.Length < count) return new(count, 0);
        Vector3[] staged = ArrayPool<Vector3>.Shared.Rent(count);
        try
        {
            for (int offset = 0; offset < count;)
            {
                NativeServiceResult result = Read(LineRendererSelector.GET_POSITION_PAGE, offset, [Number(count)]);
                if (result.ValueCount == 0 || result.ValueCount % 3 != 0 || result.ValueCount / 3 > count - offset)
                {
                    throw new InvalidOperationException("Invalid line page.");
                }
                for (int index = 0; index < result.ValueCount; index += 3)
                {
                    staged[offset++] = new(result.Value(index), result.Value(index + 1), result.Value(index + 2));
                }
            }
            staged.AsSpan(0, count).CopyTo(output);
            return new(count, count);
        }
        finally
        {
            ArrayPool<Vector3>.Shared.Return(staged);
        }
    }
}

/// @brief テクスチャのスプライトを描く SpriteRenderer の型付き facade。
public sealed class SpriteRenderer : RenderComponent
{
    internal SpriteRenderer(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.SPRITE_RENDERER, token) { }
    /// @brief スプライトを描画するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Read(SpriteRendererSelector.GET_ENABLED).Flag; set => Write(SpriteRendererSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief スプライトの乗算色。線形 RGBA。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "linear_rgba")]
    public Vector4 Color { get => Read(SpriteRendererSelector.GET_COLOR).Vector4; set => Write(SpriteRendererSelector.SET_COLOR, values: [value.X, value.Y, value.Z, value.W]); }
    /// @brief スプライトの大きさ [m]。ローカル軸方向。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "m", Coordinate = "local")]
    public Vector2 Size { get => Read(SpriteRendererSelector.GET_SIZE).Vector2; set => Write(SpriteRendererSelector.SET_SIZE, values: [value.X, value.Y]); }
    /// @brief スプライト内の基準点。0..1 に正規化した座標。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "ratio", Coordinate = "normalized_sprite")]
    public Vector2 Pivot { get => Read(SpriteRendererSelector.GET_PIVOT).Vector2; set => Write(SpriteRendererSelector.SET_PIVOT, values: [value.X, value.Y]); }
    /// @brief スプライトの描き方 (単純 / 9 分割 / 繰り返し)。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public SpriteDrawMode DrawMode { get => (SpriteDrawMode)Read(SpriteRendererSelector.GET_DRAW_MODE).Int32; set => Write(SpriteRendererSelector.SET_DRAW_MODE, (long)value); }
    /// @brief 水平方向に反転するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool FlipX { get => Read(SpriteRendererSelector.GET_FLIP_X).Flag; set => Write(SpriteRendererSelector.SET_FLIP_X, value ? 1 : 0); }
    /// @brief 垂直方向に反転するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool FlipY { get => Read(SpriteRendererSelector.GET_FLIP_Y).Flag; set => Write(SpriteRendererSelector.SET_FLIP_Y, value ? 1 : 0); }
    /// @brief シーンのライティングを受けるか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool ReceiveLighting { get => Read(SpriteRendererSelector.GET_RECEIVE_LIGHTING).Flag; set => Write(SpriteRendererSelector.SET_RECEIVE_LIGHTING, value ? 1 : 0); }
    /// @brief Size の代わりにスプライト本来の大きさを使うか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool UseNativeSize { get => Read(SpriteRendererSelector.GET_USE_NATIVE_SIZE).Flag; set => Write(SpriteRendererSelector.SET_USE_NATIVE_SIZE, value ? 1 : 0); }
    /// @brief 描画順を決める Sorting Layer の番号。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int SortingLayer { get => Read(SpriteRendererSelector.GET_SORTING_LAYER).Int32; set => Write(SpriteRendererSelector.SET_SORTING_LAYER, (long)value); }
    /// @brief 同じ Sorting Layer 内の描画順。大きいほど手前。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int OrderInLayer { get => Read(SpriteRendererSelector.GET_ORDER_IN_LAYER).Int32; set => Write(SpriteRendererSelector.SET_ORDER_IN_LAYER, (long)value); }
    /// @brief 現在のスプライトの参照文字列。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public string SpriteReference => Read(SpriteRendererSelector.GET_SPRITE_REFERENCE).String;
    /// @brief テクスチャとスプライトを割り当てる。
    /// @param texture テクスチャ資産の参照。
    /// @param sprite テクスチャ内のスプライト名またはサブアセット ID。空文字ならテクスチャ全体。
    /// @return テクスチャやスプライトが無ければ false で何も変えない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_texture_or_sprite_without_changes", Summary = "Assigns a texture GUID and optional existing sprite name or subasset ID.")]
    public bool TrySetSprite(TextureAssetRef texture, string sprite = "")
    {
        ArgumentNullException.ThrowIfNull(sprite);
        return Write(SpriteRendererSelector.TRY_SET_SPRITE, text: [texture.Reference, sprite]).Flag;
    }
    /// @brief スプライトの描画に使う共有マテリアル。未設定なら default。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public MaterialAssetRef SharedMaterial
    {
        get
        {
            string value = Read(SpriteRendererSelector.GET_SHARED_MATERIAL).String;
            return value.Length == 0 ? default : new(value);
        }
    }
    /// @brief 共有マテリアルを差し替える。
    /// @param value 差し替え先のマテリアル参照。
    /// @return 資産が無い、または種類が違えば false で何も変えない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_or_wrong_asset_without_changes")]
    public bool TrySetSharedMaterial(MaterialAssetRef value) => Write(SpriteRendererSelector.TRY_SET_SHARED_MATERIAL, text: [value.Reference]).Flag;
}

/// @brief 子の描画順をまとめて 1 つの Sorting Layer / Order として扱う SortingGroup の型付き facade。
public sealed class SortingGroup : RenderComponent
{
    internal SortingGroup(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.SORTING_GROUP, token) { }
    /// @brief グループが有効か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Read(SortingGroupSelector.GET_ENABLED).Flag; set => Write(SortingGroupSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief グループの Sorting Layer の番号。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int SortingLayer { get => Read(SortingGroupSelector.GET_SORTING_LAYER).Int32; set => Write(SortingGroupSelector.SET_SORTING_LAYER, (long)value); }
    /// @brief グループの Layer 内の描画順。大きいほど手前。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int OrderInLayer { get => Read(SortingGroupSelector.GET_ORDER_IN_LAYER).Int32; set => Write(SortingGroupSelector.SET_ORDER_IN_LAYER, (long)value); }
}

