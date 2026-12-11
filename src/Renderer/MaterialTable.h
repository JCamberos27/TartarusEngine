#pragma once

#include <cstdint>

struct Material;
struct MaterialAsset;

// Phase 4b: every material's scalar parameters (colour, metal, roughness, emission, tiling, triplanar, cutout, wind,
// grunge, the surface flags) in one uniform buffer (binding 5, MaterialTable.glsl), so a draw sets one index instead
// of ~30 uniforms. The model programs read the table when it is on (the global define _MATERIAL_TABLE_AVAILABLE);
// with bindless textures (Bindless.h) the record's maps are handles in a second buffer (binding 6) and a multi-draw
// mixes materials: each command's record comes from a per-command list (binding 40, uDrawBase + gl_DrawID). Double
// Sided stays a uniform (DrawSelected sets it per draw).
//
// A uniform buffer, not a storage buffer: the whole draw reads one record, and NVIDIA serves that from its constant
// cache like the uniforms it replaces (a storage buffer cost the Forest ~0.1 ms of GPU). The price is a fixed
// capacity (the GPU's largest uniform block / 128 bytes: 512 on 64 KiB).
//
// A record is addressed by content: Material::Hash(), the maps' GL names as they stand (a map landing or reimported is
// a new record), the substrate's row and the cutout the draw wants. Identical materials share one;
// an edit lands in a new record. When the table is full, the records no draw used this frame are reclaimed (a record
// rewritten with glNamedBufferSubData is still the old one for the draws already sent). Record 0 holds a default
// Material: a draw that sets no index, or a frame that uses more materials than the table holds, gets it.
namespace MaterialTable {

// Before any model program compiles (Engine): on unless TARTARUS_NO_MATERIAL_TABLE is set or the GPU's uniform
// blocks are too small; adds the global defines (_MATERIAL_TABLE_AVAILABLE, MATERIAL_TABLE_CAPACITY).
void Init();
bool Enabled();
// The records hold the maps (_MATERIAL_BINDLESS_AVAILABLE): the model programs sample through handles, bind no maps,
// and their multi-draws may mix materials.
bool MapsBindless();
// Whether a multi-draw may mix `mat` (drawn through `ma`, or none) with other materials: the maps are bindless and
// every value the program reads of it is in its record. Not the lobes with uniforms of their own (anisotropy,
// subsurface, custom keywords, the cover layer) or a shader other than Standard. `switches`: what the batch must
// still share, its per-draw uniforms (SetSwitches) - the surface switches, which maps it has, the substrate's row,
// Double Sided.
bool DrawsMerge(const MaterialAsset* ma, const Material& mat, std::uint64_t& switches);

// The record index for `mat` drawn with cutout `alphaClip` (packed and uploaded on its first use, or after it was
// reclaimed); the table's buffer bound. -1 when the table is off.
int IndexFor(const Material& mat, bool alphaClip);

// Once a frame, after the present.
void EndFrame();
// The GL buffer freed (the context is about to go).
void Shutdown();

struct Stats {
    int Records = 0;  // live, record 0 included
    int Capacity = 0;
    int Uploads = 0;  // since the start
};
Stats GetStats();

} // namespace MaterialTable
