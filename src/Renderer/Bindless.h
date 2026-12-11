#pragma once

#include <cstdint>

// GL_ARB_bindless_texture (Phase 4b): a texture's 64-bit handle, made resident, so a shader reads any material's maps
// from a table instead of the draw loop binding them unit by unit. Required on the reference hardware; anything without
// it (or with TARTARUS_NO_BINDLESS=1) keeps the per-draw binds.
//
// A handle freezes its texture's parameters, so it is made on first use, after the texture's upload set them. A texture
// whose handle may still be read by frames in flight is not deleted on the spot: Retire makes the handle non-resident
// and deletes the name kRetireFrames frames later (EndFrame).
namespace Bindless {

// Probes the context once (after the GL loader, with the context current) and logs the answer. A no-op later.
void Init();
// The extension is listed, its entry points loaded and TARTARUS_NO_BINDLESS unset. False before Init.
bool Supported();
// Why Supported() is false ("" when it is true): the log line and the editor's system report.
const char* Status();

// `texture`'s resident handle, made on the first call (0 when unsupported or `texture` is 0). Shared GL names share it.
std::uint64_t HandleFor(unsigned texture);
// Whether `texture` has a handle: Texture's release then goes through Retire instead of glDeleteTextures.
bool HasHandle(unsigned texture);
// Deletes `texture` once no frame in flight can read its handle (non-resident first). A texture without one is deleted
// now. Zeroes `texture`.
void Retire(unsigned& texture);

constexpr int kRetireFrames = 4; // frames ahead (2) and the frame being built, with one to spare
// Once a frame, after the present: the retired textures old enough go.
void EndFrame();
// Every retired texture deleted and every handle dropped (the context is about to go).
void Shutdown();

// Counters for the system report and the tests.
struct Stats {
    int Handles = 0;  // live
    int Retiring = 0; // waiting out the frames in flight
};
Stats GetStats();

} // namespace Bindless
