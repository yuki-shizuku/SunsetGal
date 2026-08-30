// video_player.h — Media Foundation video decoder (OP/ED playback).
//
// Decodes a video file (MP4/H.264/etc.) frame-by-frame into RGBA8 buffers
// via MFSourceReader + Video Processor MFT.  Synchronous, single-threaded:
// each read_frame() call decodes the next video frame and returns the RGBA8
// pixel data.  Audio tracks are ignored (mixed scene audio continues playing).

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sunset {
namespace video {

struct VideoInfo {
    int  width     = 0;
    int  height    = 0;
    double fps     = 30.0;
    double duration = 0.0;  // seconds
};

// Open a video file for frame-by-frame reading.  Returns true on success.
// `info` is filled with the video stream's properties.
// Path can be absolute or relative (resolved by the caller).
bool open_video(const std::string& path, VideoInfo& info);

// Decode the next video frame into RGBA8 pixels (row-major, top-left origin).
// The buffer is resized to width*height*4.  Returns false on end-of-stream
// or error (call close_video() to reset).
bool read_frame(std::vector<std::uint8_t>& rgba);

// Close the current video and release all MF resources.
void close_video();

// Returns true if a video is currently open.
bool is_open();

}  // namespace video
}  // namespace sunset