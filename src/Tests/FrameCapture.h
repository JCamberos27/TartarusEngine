#pragma once

#include <string>
#include <vector>

// The harnesses' framebuffer-to-PNG captures (--editor-shot, F12).
namespace FrameCapture {

// The harnesses' PNG captures: framebuffer `fbo`'s w x h pixels, top row first (GL reads bottom up). Leaves the read
// framebuffer at 0.
std::vector<unsigned char> GrabTopDown(unsigned fbo, int w, int h);
// The same into `out`, reusing its storage.
void GrabTopDown(unsigned fbo, int w, int h, std::vector<unsigned char>& out);
// Writes `rgba` (w x h, top row first) to dir/name.png, making dir if needed. Returns the path.
std::string WritePngTo(const std::string& dir, const std::string& name, int w, int h, const std::vector<unsigned char>& rgba);

} // namespace FrameCapture
