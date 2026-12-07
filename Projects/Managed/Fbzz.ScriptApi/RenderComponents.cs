/// @file    RenderComponents.cs
/// @brief   線・Sprite・Trail・Meshの型付き操作と実rowの寿命を扱う。
/// @author  Hasegawa Jin
/// @date    2026-10-06
using System;
using System.Buffers;
using System.Globalization;
namespace Fbzz;

public enum LineSpace { LOCAL = 0, WORLD = 1 }

public sealed class TrailRenderer : RenderComponent
{
    internal TrailRenderer(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.TRAIL, token) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public bool Enabled { get => Read(TrailRendererSelector.GET_ENABLED).Flag; set => SetEnabled(value); }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetEnabled(bool enabled, bool clearWhenDisabled = true) => Write(TrailRendererSelector.SET_ENABLED, enabled ? 1 : 0, [clearWhenDisabled ? 1f : 0f]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live", Units = "s")]
    public float Duration { get => Read(TrailRendererSelector.GET_DURATION).Scalar; set => Write(TrailRendererSelector.SET_DURATION, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int PointCount => Read(TrailRendererSelector.GET_POINT_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Clear() => Write(TrailRendererSelector.CLEAR);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public int MaxPoints { get => Read(TrailRendererSelector.GET_MAX_POINTS).Int32; set => Write(TrailRendererSelector.SET_MAX_POINTS, value); }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "interval=s", "minimumDistance=m" })]
    public void SetSampling(float interval, float minimumDistance) => Write(TrailRendererSelector.SET_SAMPLING, values: [interval, minimumDistance]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Units = "m")]
    public void SetWidths(float start, float end) => Write(TrailRendererSelector.SET_WIDTHS, values: [start, end]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Units = "linear_rgba")]
    public void SetColors(Vector4 start, Vector4 end) => Write(TrailRendererSelector.SET_COLORS, values: [start.X, start.Y, start.Z, start.W, end.X, end.Y, end.Z, end.W]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public TrailWidthEasing WidthEasing { get => (TrailWidthEasing)Read(TrailRendererSelector.GET_WIDTH_EASING).Int32; set => Write(TrailRendererSelector.SET_WIDTH_EASING, (long)value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public TrailAlignment Alignment { get => (TrailAlignment)Read(TrailRendererSelector.GET_ALIGNMENT).Int32; set => Write(TrailRendererSelector.SET_ALIGNMENT, (long)value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public TrailUVMode UVMode { get => (TrailUVMode)Read(TrailRendererSelector.GET_UV_MODE).Int32; set => Write(TrailRendererSelector.SET_UV_MODE, (long)value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public int SmoothSubdivisions { get => Read(TrailRendererSelector.GET_SMOOTH_SUBDIVISIONS).Int32; set => Write(TrailRendererSelector.SET_SMOOTH_SUBDIVISIONS, value); }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Units = "m", Coordinate = "bone_local")]
    public void SetAttachBone(string name, Vector3 offset = default)
    {
        ArgumentNullException.ThrowIfNull(name);
        Write(TrailRendererSelector.SET_ATTACH_BONE, values: [offset.X, offset.Y, offset.Z], text: [name]);
    }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void ClearAttachBone() => Write(TrailRendererSelector.CLEAR_ATTACH_BONE);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live", Units = "m")]
    public float BreakDistance { get => Read(TrailRendererSelector.GET_BREAK_DISTANCE).Scalar; set => Write(TrailRendererSelector.SET_BREAK_DISTANCE, values: [value]); }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "scrollSpeed=uv/s", "tiling=ratio" })]
    public void SetUV(float scrollSpeed, float tiling) => Write(TrailRendererSelector.SET_UV, values: [scrollSpeed, tiling]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public MaterialAssetRef SharedMaterial
    {
        get
        {
            string value = Read(TrailRendererSelector.GET_SHARED_MATERIAL).String;
            return value.Length == 0 ? default : new(value);
        }
    }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "false_for_missing_or_wrong_asset_without_changes")]
    public bool TrySetSharedMaterial(MaterialAssetRef value) => Write(TrailRendererSelector.TRY_SET_SHARED_MATERIAL, text: [value.Reference]).Flag;
}
public sealed class MeshTrail : RenderComponent
{
    internal MeshTrail(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.MESH_TRAIL, token) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public bool Enabled { get => Read(MeshTrailSelector.GET_ENABLED).Flag; set => SetEnabled(value); }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetEnabled(bool enabled, bool clearWhenDisabled = true) => Write(MeshTrailSelector.SET_ENABLED, enabled ? 1 : 0, [clearWhenDisabled ? 1f : 0f]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live", Units = "s")]
    public float Duration { get => Read(MeshTrailSelector.GET_DURATION).Scalar; set => Write(MeshTrailSelector.SET_DURATION, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int SampleCount => Read(MeshTrailSelector.GET_SAMPLE_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Clear() => Write(MeshTrailSelector.CLEAR);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public int MaxSamples { get => Read(MeshTrailSelector.GET_MAX_SAMPLES).Int32; set => Write(MeshTrailSelector.SET_MAX_SAMPLES, value); }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "interval=s", "minimumDistance=m" })]
    public void SetSampling(float interval, float minimumDistance) => Write(MeshTrailSelector.SET_SAMPLING, values: [interval, minimumDistance]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Units = "linear_rgba")]
    public void SetColors(Vector4 start, Vector4 end) => Write(MeshTrailSelector.SET_COLORS, values: [start.X, start.Y, start.Z, start.W, end.X, end.Y, end.Z, end.W]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", WriteRunModes = new[] { "Play" }, Write = "live")]
    public bool DoubleSided { get => Read(MeshTrailSelector.GET_DOUBLE_SIDED).Flag; set => Write(MeshTrailSelector.SET_DOUBLE_SIDED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void AddExcludedMeshIndex(int index) => Write(MeshTrailSelector.ADD_EXCLUDED_MESH_INDEX, index);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void ClearExcludedMeshIndices() => Write(MeshTrailSelector.CLEAR_EXCLUDED_MESH_INDICES);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public MaterialAssetRef SharedMaterial
    {
        get
        {
            string value = Read(MeshTrailSelector.GET_SHARED_MATERIAL).String;
            return value.Length == 0 ? default : new(value);
        }
    }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "false_for_missing_or_wrong_asset_without_changes")]
    public bool TrySetSharedMaterial(MaterialAssetRef value) => Write(MeshTrailSelector.TRY_SET_SHARED_MATERIAL, text: [value.Reference]).Flag;
}

public readonly struct MeshVertex
{
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", ParameterCoordinates = new[] { "position=local", "normal=local_direction", "tangent=local_direction" })]
    public MeshVertex(Vector3 position, Vector3 normal, Vector3 tangent, Vector2 uv, Vector4 color)
    { Position = position; Normal = normal; Tangent = tangent; UV = uv; Color = color; }
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "m", Coordinate = "local")]
    public Vector3 Position { get; }
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Coordinate = "local_direction")]
    public Vector3 Normal { get; }
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Coordinate = "local_direction")]
    public Vector3 Tangent { get; }
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "uv")]
    public Vector2 UV { get; }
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
public sealed class MeshRenderer : RenderComponent
{
    private const int VERTEX_FLOAT_COUNT = 15; // 位置・法線・接線・UV・色を順に格納する1頂点の要素数。
    private const int VERTEX_PAGE_VERTEX_COUNT = 128; // 1回のネイティブ要求で転送する頂点数の上限。
    internal const int VERTEX_PAGE_FLOAT_CAPACITY = VERTEX_PAGE_VERTEX_COUNT * VERTEX_FLOAT_COUNT; // 頂点追記の値パケット容量。
    internal const uint VERTEX_PAGE_SELECTOR = (uint)MeshRendererSelector.APPEND_VERTEX_PAGE; // 頂点を未公開の候補へ追記する操作番号。

    internal MeshRenderer(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.MESH_RENDERER, token) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Read(MeshRendererSelector.GET_ENABLED).Flag; set => Write(MeshRendererSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool CastShadows { get => Read(MeshRendererSelector.GET_CAST_SHADOWS).Flag; set => Write(MeshRendererSelector.SET_CAST_SHADOWS, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_model_or_invalid_submesh_without_changes")]
    public bool TrySetModel(ModelAssetRef model, int submesh = 0) => Write(MeshRendererSelector.TRY_SET_MODEL, submesh, text: [model.Reference]).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void SetPrimitive(PrimitiveMesh primitive) => Write(MeshRendererSelector.SET_PRIMITIVE, (long)primitive);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int VertexCount => Read(MeshRendererSelector.GET_VERTEX_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int IndexCount => Read(MeshRendererSelector.GET_INDEX_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void Clear() => Write(MeshRendererSelector.CLEAR);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_or_wrong_asset_without_changes")]
    public bool TrySetProceduralMaterial(MaterialAssetRef material) => Write(MeshRendererSelector.TRY_SET_PROCEDURAL_MATERIAL, text: [material.Reference]).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Coordinate = "local", Failure = "invalid_vertex_index_or_transfer_throws_without_mesh_changes", Summary = "Atomically replaces a clockwise triangle mesh; transfer packet capacity does not limit total mesh size.")]
    public void Apply(ReadOnlySpan<MeshVertex> vertices, ReadOnlySpan<uint> indices) => Transfer(vertices, indices, false);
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
public sealed class SkinnedMeshRenderer : RenderComponent
{
    internal SkinnedMeshRenderer(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.SKINNED_MESH_RENDERER, token) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Read(SkinnedMeshRendererSelector.GET_ENABLED).Flag; set => Write(SkinnedMeshRendererSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool CastShadows { get => Read(SkinnedMeshRendererSelector.GET_CAST_SHADOWS).Flag; set => Write(SkinnedMeshRendererSelector.SET_CAST_SHADOWS, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_or_non_skinned_model_without_changes")]
    public bool TrySetModel(ModelAssetRef model) => Write(SkinnedMeshRendererSelector.TRY_SET_MODEL, text: [model.Reference]).Flag;
}

public enum LineShape { RIBBON = 0, TUBE = 1 }
public enum SpriteDrawMode { SIMPLE = 0, SLICED = 1, TILED = 2 }
public enum TrailAlignment { CAMERA_FACING = 0, WORLD_UP = 1 }
public enum TrailUVMode { STRETCH = 0, TILE = 1 }
public enum TrailWidthEasing { LINEAR = 0, EASE_IN = 1, EASE_OUT = 2, EASE_IN_OUT = 3 }
public enum PrimitiveMesh { CUBE = 0, SPHERE = 1, PLANE = 2, QUAD = 3, CYLINDER = 4, CONE = 5, TORUS = 6, CAPSULE = 7 }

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

public sealed class LineRenderer : RenderComponent
{
    private const int POSITION_PAGE_POINT_COUNT = 42; // 1回のネイティブ要求で転送する点の数の上限。

    internal LineRenderer(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.LINE_RENDERER, token) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Read(LineRendererSelector.GET_ENABLED).Flag; set => Write(LineRendererSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "linear_rgba")]
    public Vector4 StartColor { get => Read(LineRendererSelector.GET_START_COLOR).Vector4; set => Write(LineRendererSelector.SET_START_COLOR, values: [value.X, value.Y, value.Z, value.W]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "linear_rgba")]
    public Vector4 EndColor { get => Read(LineRendererSelector.GET_END_COLOR).Vector4; set => Write(LineRendererSelector.SET_END_COLOR, values: [value.X, value.Y, value.Z, value.W]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "m", Coordinate = "selected_line_space")]
    public float StartWidth { get => Read(LineRendererSelector.GET_START_WIDTH).Scalar; set => Write(LineRendererSelector.SET_START_WIDTH, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "m", Coordinate = "selected_line_space")]
    public float EndWidth { get => Read(LineRendererSelector.GET_END_WIDTH).Scalar; set => Write(LineRendererSelector.SET_END_WIDTH, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public LineSpace Space { get => (LineSpace)Read(LineRendererSelector.GET_SPACE).Int32; set => Write(LineRendererSelector.SET_SPACE, (long)value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Loop { get => Read(LineRendererSelector.GET_LOOP).Flag; set => Write(LineRendererSelector.SET_LOOP, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Billboard { get => Read(LineRendererSelector.GET_BILLBOARD).Flag; set => Write(LineRendererSelector.SET_BILLBOARD, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public LineShape Shape { get => (LineShape)Read(LineRendererSelector.GET_SHAPE).Int32; set => Write(LineRendererSelector.SET_SHAPE, (long)value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int RadialSegments { get => Read(LineRendererSelector.GET_RADIAL_SEGMENTS).Int32; set => Write(LineRendererSelector.SET_RADIAL_SEGMENTS, (long)value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int SortingLayer { get => Read(LineRendererSelector.GET_SORTING_LAYER).Int32; set => Write(LineRendererSelector.SET_SORTING_LAYER, (long)value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int OrderInLayer { get => Read(LineRendererSelector.GET_ORDER_IN_LAYER).Int32; set => Write(LineRendererSelector.SET_ORDER_IN_LAYER, (long)value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int PositionCount => Read(LineRendererSelector.GET_POSITION_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Coordinate = "selected_line_space")]
    public Vector3 GetPosition(int index) => Read(LineRendererSelector.GET_POSITION, index).Vector3;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "start=m", "end=m" }, Summary = "Replaces the path with two points; worldSpace selects world or local coordinates.")]
    public void SetLine(Vector3 start, Vector3 end, bool worldSpace = true) => Write(LineRendererSelector.SET_LINE, worldSpace ? 1 : 0, [start.X, start.Y, start.Z, end.X, end.Y, end.Z]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Units = "linear_rgba")]
    public void SetColors(Vector4 start, Vector4 end) => Write(LineRendererSelector.SET_COLORS, values: [start.X, start.Y, start.Z, start.W, end.X, end.Y, end.Z, end.W]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Units = "m")]
    public void SetWidths(float start, float end) => Write(LineRendererSelector.SET_WIDTHS, values: [start, end]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public MaterialAssetRef SharedMaterial
    {
        get
        {
            string value = Read(LineRendererSelector.GET_SHARED_MATERIAL).String;
            return value.Length == 0 ? default : new(value);
        }
    }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_or_wrong_asset_without_changes")]
    public bool TrySetSharedMaterial(MaterialAssetRef value) => Write(LineRendererSelector.TRY_SET_SHARED_MATERIAL, text: [value.Reference]).Flag;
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

public sealed class SpriteRenderer : RenderComponent
{
    internal SpriteRenderer(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.SPRITE_RENDERER, token) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Read(SpriteRendererSelector.GET_ENABLED).Flag; set => Write(SpriteRendererSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "linear_rgba")]
    public Vector4 Color { get => Read(SpriteRendererSelector.GET_COLOR).Vector4; set => Write(SpriteRendererSelector.SET_COLOR, values: [value.X, value.Y, value.Z, value.W]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "m", Coordinate = "local")]
    public Vector2 Size { get => Read(SpriteRendererSelector.GET_SIZE).Vector2; set => Write(SpriteRendererSelector.SET_SIZE, values: [value.X, value.Y]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "ratio", Coordinate = "normalized_sprite")]
    public Vector2 Pivot { get => Read(SpriteRendererSelector.GET_PIVOT).Vector2; set => Write(SpriteRendererSelector.SET_PIVOT, values: [value.X, value.Y]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public SpriteDrawMode DrawMode { get => (SpriteDrawMode)Read(SpriteRendererSelector.GET_DRAW_MODE).Int32; set => Write(SpriteRendererSelector.SET_DRAW_MODE, (long)value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool FlipX { get => Read(SpriteRendererSelector.GET_FLIP_X).Flag; set => Write(SpriteRendererSelector.SET_FLIP_X, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool FlipY { get => Read(SpriteRendererSelector.GET_FLIP_Y).Flag; set => Write(SpriteRendererSelector.SET_FLIP_Y, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool ReceiveLighting { get => Read(SpriteRendererSelector.GET_RECEIVE_LIGHTING).Flag; set => Write(SpriteRendererSelector.SET_RECEIVE_LIGHTING, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool UseNativeSize { get => Read(SpriteRendererSelector.GET_USE_NATIVE_SIZE).Flag; set => Write(SpriteRendererSelector.SET_USE_NATIVE_SIZE, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int SortingLayer { get => Read(SpriteRendererSelector.GET_SORTING_LAYER).Int32; set => Write(SpriteRendererSelector.SET_SORTING_LAYER, (long)value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int OrderInLayer { get => Read(SpriteRendererSelector.GET_ORDER_IN_LAYER).Int32; set => Write(SpriteRendererSelector.SET_ORDER_IN_LAYER, (long)value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public string SpriteReference => Read(SpriteRendererSelector.GET_SPRITE_REFERENCE).String;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_texture_or_sprite_without_changes", Summary = "Assigns a texture GUID and optional existing sprite name or subasset ID.")]
    public bool TrySetSprite(TextureAssetRef texture, string sprite = "")
    {
        ArgumentNullException.ThrowIfNull(sprite);
        return Write(SpriteRendererSelector.TRY_SET_SPRITE, text: [texture.Reference, sprite]).Flag;
    }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public MaterialAssetRef SharedMaterial
    {
        get
        {
            string value = Read(SpriteRendererSelector.GET_SHARED_MATERIAL).String;
            return value.Length == 0 ? default : new(value);
        }
    }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", Failure = "false_for_missing_or_wrong_asset_without_changes")]
    public bool TrySetSharedMaterial(MaterialAssetRef value) => Write(SpriteRendererSelector.TRY_SET_SHARED_MATERIAL, text: [value.Reference]).Flag;
}

public sealed class SortingGroup : RenderComponent
{
    internal SortingGroup(GameObject owner, ulong token = 0) : base(owner, (uint)NativeComponentKind.SORTING_GROUP, token) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Read(SortingGroupSelector.GET_ENABLED).Flag; set => Write(SortingGroupSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int SortingLayer { get => Read(SortingGroupSelector.GET_SORTING_LAYER).Int32; set => Write(SortingGroupSelector.SET_SORTING_LAYER, (long)value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int OrderInLayer { get => Read(SortingGroupSelector.GET_ORDER_IN_LAYER).Int32; set => Write(SortingGroupSelector.SET_ORDER_IN_LAYER, (long)value); }
}

