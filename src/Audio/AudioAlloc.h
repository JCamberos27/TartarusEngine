#pragma once
#include "miniaudio.h"
#include <cstdint>

// The allocator miniaudio takes its memory from (ma_engine_config::allocationCallbacks, and the callbacks of the nodes and filters
// the voices build). A voice's node chain needs several small heap blocks of fixed sizes each time one starts; this keeps the
// blocks a finished voice gives back in per-size free lists, and AudioEngine::Init pre-fills them for a full voice pool, so
// AudioEngine::Play takes every block from a list and never reaches the heap. A request the lists cannot serve falls back to
// malloc and is counted (HeapBlocks), which is what the unit tests watch.
namespace AudioAlloc {

// The callbacks to hand to miniaudio. Valid for the process.
const ma_allocation_callbacks* Callbacks();

// Blocks taken from the heap (the lists were empty, or the block was too large for them) by the calling thread since it started.
std::uint64_t ThreadHeapBlocks();
// The same, over all threads.
std::uint64_t HeapBlocks();
// Blocks held in the free lists now (diagnostics).
std::uint64_t FreeBlocks();
// Returns every block in the lists to the heap (engine shutdown).
void Trim();

} // namespace AudioAlloc
