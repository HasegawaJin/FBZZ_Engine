/// @file    ComputedSkinningOutput.cpp
/// @brief   遅延した GPU 姿勢を元入力のまま後段描画へ引き渡す。
/// @author  Hasegawa Jin
/// @date    2026-10-16
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Core/Util/ExternalCallbackBoundary.hpp>

namespace fbzz::renderer {
bool ResolvePreparedSkinningOutput(const std::shared_ptr<PreparedSkinningTicket>& ticket,
    uint32_t row, ResourceHandle<BufferTag>& output, uint64_t* contentVersion)
{
    // 「準備済みスキニング」のチケット (GPU スキニングの予約票) から、指定した行の出力頂点バッファを取り出す。
    // 描画の直前に呼ばれ、まだ GPU へ記録されていなければ、ここで初めてスキニングの提出を行う (遅延実行)。
    // 失敗 (チケットが無い・行が範囲外・古い世代) なら false を返し、呼び出し側は描画を諦める。
    // チケットが空、または行番号が書き込み表の範囲外なら、読める出力が存在しない。
    if (!ticket || row >= ticket->Writes().size()) {
        return false;
    }
    // この行がまだコマンドに記録されていないときだけ、提出処理を走らせる。
    if (!ticket->Writes()[row].recorded) {
        // 初回だけ同じ view の公開 snapshot を完了する。提出済み行は自分の世代だけを検証する。
        (void)core::NotifyBeforeExternalCallback();
        if (!ticket->Writes()[row].recorded && !SubmitPreparedSkinning(ticket)) {
            return false;
        }
    }
    // 提出後の表を取り直し、出力が有効で、版番号が 0 でなく、今の世代のものかを確かめる。
    // 版番号 (version) はバッファの内容が更新されるたびに増え、後段が「内容が変わったか」を判定するのに使う。
    const auto writes = ticket->Writes();
    if (row >= writes.size() || !writes[row].recorded || !writes[row].output.IsValid()
        || writes[row].resultingVersion == 0 || !ticket->IsWriteCurrent(row)) {
        return false;
    }
    // 検証を通ったので、呼び出し側へ出力バッファと内容の版番号を返す。
    output = writes[row].output;
    if (contentVersion) {
        *contentVersion = writes[row].resultingVersion;
    }
    return true;
}

bool BindPreparedSkinningOutput(const RenderMeshItem& item, DrawCall& call)
{
    // 描画コール (DrawCall) の頂点バッファを、スキニング済みの出力バッファへ差し替える。
    // 準備済みスキニングを使わないメッシュでは何もせず true を返す。
    if (!item.Geometry().preparedSkinning) {
        return true;
    }
    // 既定値として変形済み頂点バッファを渡し、必要なら Resolve が実際の出力で上書きする。
    auto output = item.Geometry().deformedVertexBuffer;
    if (!ResolvePreparedSkinningOutput(item.Geometry().preparedSkinning, item.Geometry().preparedSkinningWrite, output)) {
        return false;
    }
    // 描画で読む頂点バッファを出力へ切り替え、元の頂点・チケット・行番号も控える。
    // 後段 (影・速度パスなど) が、同じ出力を読む前に書き込みの完了を待てるようにするため。
    call.vertexBuffer = output;
    call.deformationSource = item.Geometry().skinningVertexBuffer;
    call.preparedSkinning = item.Geometry().preparedSkinning;
    call.preparedSkinningRow = item.Geometry().preparedSkinningWrite;
    return true;
}
}
