/// @file    RenderComponentsComponent.cs
/// @brief   描画 facade の実 CLR 接続、保存参照、除去と再追加時の birth を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#nullable enable
using Fbzz;
using System;
using System.Runtime.InteropServices;
namespace ManagedFixtures;
public sealed class RenderComponentsComponent : Script
{
    public GameObject? target;
    public int operation;
    public int connectionMask;
    public int observedCount;
    public float observedWidth;
    public Vector3 observedPosition;
    public bool capacityPreserved;
    public bool cachedIsAlive;
    public bool savedReferenceMissing;
    public bool staleWriteRejected;
    public int invalidRejected;
    public bool materialCleared;
    public bool modelAccepted;
    public int meshChecks;
    public ComponentRef<LineRenderer> lineReference;
    LineRenderer? m_cachedLine;
    protected override void Update()
    {
        GameObject owner = target ?? GameObject;
        switch (operation) {
        case 1: {
            LineRenderer line = owner.GetComponent<LineRenderer>()!;
            SpriteRenderer sprite = owner.GetComponent<SpriteRenderer>()!;
            SortingGroup sorting = owner.GetComponent<SortingGroup>()!;
            TrailRenderer trail = owner.GetComponent<TrailRenderer>()!;
            MeshTrail meshTrail = owner.GetComponent<MeshTrail>()!;
            MeshRenderer mesh = owner.GetComponent<MeshRenderer>()!;
            SkinnedMeshRenderer skinned = owner.GetComponent<SkinnedMeshRenderer>()!;
            connectionMask = (line is null ? 0 : 1) | (sprite is null ? 0 : 2) | (sorting is null ? 0 : 4)
                | (trail is null ? 0 : 8) | (meshTrail is null ? 0 : 16) | (mesh is null ? 0 : 32) | (skinned is null ? 0 : 64);
            line!.SetLine(new(2, 3, 4), new(8, 9, 10)); line.SetColors(new(1, 0, 0, 0.75f), new(0, 0, 1, 0.125f));
            line.SetWidths(0.3f, 0.8f); line.Loop = true; line.Billboard = false; line.Shape = LineShape.TUBE;
            line.RadialSegments = 7; line.SortingLayer = int.MinValue; line.OrderInLayer = int.MaxValue;
            observedWidth = line.EndWidth; observedPosition = line.GetPosition(1); observedCount = line.PositionCount;
            Span<Vector3> shortOutput = stackalloc Vector3[1]; shortOutput[0] = new(99, 98, 97);
            CollectionReadResult read = line.GetPositions(shortOutput);
            capacityPreserved = read.Required == 2 && read.Written == 0 && shortOutput[0].X == 99;
            sprite!.Color = new(0, 1, 0, 0.5f); sprite.Size = new(4, 2); sprite.Pivot = new(0.2f, 0.8f);
            sprite.DrawMode = SpriteDrawMode.SLICED; sprite.FlipX = true; sprite.FlipY = false; sprite.ReceiveLighting = true;
            sprite.UseNativeSize = false; sprite.SortingLayer = 2; sprite.OrderInLayer = -3;
            sorting!.SortingLayer = -4; sorting.OrderInLayer = 11; sorting.Enabled = false;
            trail!.SetEnabled(false, false); trail.Duration = 0.6f; trail.SetWidths(0.7f, 0.1f);
            trail.SetColors(new(1, 1, 0, 1), new(0, 1, 1, 0)); trail.SetSampling(0.02f, 0.03f);
            trail.Alignment = TrailAlignment.WORLD_UP; trail.UVMode = TrailUVMode.TILE; trail.WidthEasing = TrailWidthEasing.EASE_IN_OUT;
            trail.SetAttachBone("Hand", new(1, 2, 3)); trail.BreakDistance = 5; trail.SetUV(-2, 3);
            meshTrail!.SetEnabled(false, false); meshTrail.Duration = 0.4f; meshTrail.SetSampling(0.04f, 0.05f);
            meshTrail.DoubleSided = false; meshTrail.AddExcludedMeshIndex(2);
            mesh!.Enabled = false; mesh.CastShadows = false; skinned!.Enabled = false; skinned.CastShadows = false;
            m_cachedLine = line; lineReference = new(line); cachedIsAlive = line.IsAlive;
            break;
        }
        case 2:
            cachedIsAlive = m_cachedLine is not null && m_cachedLine.IsAlive;
            savedReferenceMissing = lineReference.IsMissing;
            break;
        case 3:
            owner.RemoveComponent<LineRenderer>();
            cachedIsAlive = m_cachedLine is not null && m_cachedLine.IsAlive;
            savedReferenceMissing = lineReference.IsMissing;
            break;
        case 4:
            owner.AddComponent<LineRenderer>();
            cachedIsAlive = m_cachedLine is not null && m_cachedLine.IsAlive;
            savedReferenceMissing = lineReference.IsMissing;
            try { m_cachedLine!.SetWidths(99, 99); }
            catch (InvalidOperationException) { staleWriteRejected = true; }
            break;
        case 5: {
            LineRenderer line = owner.GetComponent<LineRenderer>()!;
            try { line.StartWidth = float.NaN; } catch (Exception) { invalidRejected |= 1; }
            try { line.Shape = (LineShape)2; } catch (Exception) { invalidRejected |= 2; }
            try { line.RadialSegments = 2; } catch (Exception) { invalidRejected |= 4; }
            observedWidth = line.StartWidth;
            break;
        }
        case 6:
            owner.GetComponent<MeshRenderer>()!.Clear();
            break;
        case 7:
            materialCleared = owner.GetComponent<LineRenderer>()!.TrySetSharedMaterial(default)
                && owner.GetComponent<SpriteRenderer>()!.TrySetSharedMaterial(default)
                && owner.GetComponent<TrailRenderer>()!.TrySetSharedMaterial(default)
                && owner.GetComponent<MeshTrail>()!.TrySetSharedMaterial(default);
            break;
        case 8: {
            GameObject created = Scene.Create("FreshClrPrimitive")!;
            MeshRenderer mesh = created.AddComponent<MeshRenderer>();
            mesh.SetPrimitive(PrimitiveMesh.CUBE);
            mesh.CastShadows = false;
            break;
        }
        case 9: {
            GameObject created = Scene.Create("FreshClrEmptyModel")!;
            modelAccepted = created.AddComponent<MeshRenderer>().TrySetModel(default);
            break;
        }
        case 10:
            meshChecks = CheckMeshGeometry(owner.GetComponent<MeshRenderer>()!);
            break;
        }
    }
    /// @brief 形状の書き込みと読み出しを一通り行い、期待どおりだった項目のビットを立てて返す。
    /// @note 頂点は 1 MB を超える数にして、通常のパケットの上限に掛からないことも確かめる。
    static int CheckMeshGeometry(MeshRenderer mesh)
    {
        const int COUNT = 20000;
        var vertices = new MeshVertex[COUNT];
        var indices = new uint[COUNT * 3];
        for (int index = 0; index < indices.Length; index++) indices[index] = (uint)(index / 3);
        Fill(vertices, 0);
        int checks = 0;
        // 空の形状は、書き込みも頂点だけの更新も受け付ける。
        mesh.Apply([], []);
        mesh.UpdateVertices([]);
        if (mesh.VertexCount == 0 && mesh.GetVertices([]) is { Required: 0, Written: 0 }) checks |= 1;
        mesh.Apply(vertices, indices);
        if (mesh.VertexCount == COUNT && mesh.IndexCount == COUNT * 3) checks |= 2;
        // 読み出しは、広い受け皿の使わない部分に触れない。
        var readVertices = new MeshVertex[COUNT + 1];
        readVertices[COUNT] = vertices[7];
        CollectionReadResult read = mesh.GetVertices(readVertices);
        if (read.Required == COUNT && read.Written == COUNT && AreSame(readVertices.AsSpan(0, COUNT), vertices)
            && AreSame(readVertices.AsSpan(COUNT), vertices.AsSpan(7, 1))) checks |= 4;
        var readIndices = new uint[COUNT * 3];
        read = mesh.GetIndices(readIndices);
        if (read.Written == COUNT * 3 && readIndices.AsSpan().SequenceEqual(indices)) checks |= 8;
        // 足りない受け皿には書かず、必要な数だけを返す。
        var small = new uint[] { 77 };
        read = mesh.GetIndices(small);
        if (read.Required == COUNT * 3 && read.Written == 0 && small[0] == 77) checks |= 16;
        if (Throws<InvalidOperationException>(() => mesh.UpdateVertices(vertices.AsSpan(1)))) checks |= 32;
        if (Throws<InvalidOperationException>(() => mesh.UpdateVertices([]))) checks |= 64;
        if (Throws<ArgumentOutOfRangeException>(() => mesh.Apply(vertices.AsSpan(0, 3), [0, 1, 3]))
            && Throws<ArgumentException>(() => mesh.Apply(vertices.AsSpan(0, 3), [0, 1]))) checks |= 128;
        // 非有限の値は、まとめて調べる部分と端数の部分のどちらにあっても断る。
        if (RejectsNonfinite(mesh, vertices, 0) && RejectsNonfinite(mesh, vertices, COUNT - 1)) checks |= 256;
        Fill(vertices, 100);
        mesh.UpdateVertices(vertices);
        read = mesh.GetVertices(readVertices);
        if (read.Written == COUNT && AreSame(readVertices.AsSpan(0, COUNT), vertices)) checks |= 512;
        return checks;
    }
    static bool AreSame(ReadOnlySpan<MeshVertex> left, ReadOnlySpan<MeshVertex> right)
        => MemoryMarshal.AsBytes(left).SequenceEqual(MemoryMarshal.AsBytes(right));
    static void Fill(MeshVertex[] vertices, float first)
    {
        for (int index = 0; index < vertices.Length; index++)
        {
            vertices[index] = new(new(first + index, 2, 3), new(4, 5, 6), new(7, 8, 9), new(10, 11), new(12, 13, 14, 15));
        }
    }
    static bool RejectsNonfinite(MeshRenderer mesh, MeshVertex[] vertices, int position)
    {
        MeshVertex kept = vertices[position];
        vertices[position] = new(kept.Position, kept.Normal, kept.Tangent, kept.UV, new(12, 13, 14, float.NaN));
        bool rejected = Throws<ArgumentOutOfRangeException>(() => mesh.UpdateVertices(vertices));
        vertices[position] = kept;
        return rejected;
    }
    static bool Throws<T>(Action action) where T : Exception
    {
        try { action(); }
        catch (T) { return true; }
        return false;
    }
}
