/// @file    SequenceMovieEncoder.hpp
/// @brief   連番 PNG から固定 FPS の H.264 MP4 を生成する。
/// @author  Hasegawa Jin
/// @date    2026-12-01
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

namespace fbzz::editor {
class SequenceMovieEncoder {
public:
    SequenceMovieEncoder();
    ~SequenceMovieEncoder();

    /// @brief 偶数寸法の映像ストリームを指定の一時ファイルに作成する。
    bool Open(const std::filesystem::path& path, uint32_t width, uint32_t height, uint32_t fps);

    /// @brief 次のフレームを連番と同じ PNG からエンコードする。失敗時はジョブを中止する。
    bool Append(std::span<const uint8_t> png);
    bool Finish();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl; ///< Media Foundation のストリームとフレーム時刻の所有者。
};
} // namespace fbzz::editor
