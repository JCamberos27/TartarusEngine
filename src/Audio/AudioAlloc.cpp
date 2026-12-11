#include "AudioAlloc.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace AudioAlloc {
namespace {

// A block is [Header | payload]; the header (16 bytes, so the payload stays 16-aligned like malloc's) records the size class.
struct alignas(16) Header {
    std::uint32_t Class;   // kLarge: a block of its own, straight from the heap
    std::uint32_t Size;    // payload bytes asked for
    std::uint64_t Magic;
};
static_assert(sizeof(Header) == 16, "the payload must stay 16-byte aligned");

constexpr std::uint64_t kMagic = 0x4D41414C4C4F4331ull; // "MAALLOC1"
constexpr std::uint32_t kGranule = 64;                   // payload sizes round up to this
constexpr std::uint32_t kClasses = 256;                  // up to 16 KB; larger blocks go to the heap
constexpr std::uint32_t kLarge = 0xFFFFFFFFu;

struct FreeBlock { FreeBlock* Next; };

std::mutex g_Lock; // the audio thread never allocates; the game thread and the resource manager's thread do
FreeBlock* g_Free[kClasses] = {};
std::atomic<std::uint64_t> g_HeapBlocks{0};
std::atomic<std::uint64_t> g_Listed{0};
thread_local std::uint64_t t_HeapBlocks = 0;

void* AllocImpl(size_t size, void*) {
    const std::uint32_t cls = (std::uint32_t)((size + kGranule - 1) / kGranule);
    if (cls == 0 || cls >= kClasses) {
        void* raw = std::malloc(sizeof(Header) + size);
        if (!raw) return nullptr;
        auto* h = static_cast<Header*>(raw);
        h->Class = kLarge;
        h->Size = (std::uint32_t)size;
        h->Magic = kMagic;
        g_HeapBlocks.fetch_add(1, std::memory_order_relaxed);
        ++t_HeapBlocks;
        return h + 1;
    }
    {
        std::lock_guard<std::mutex> lk(g_Lock);
        if (FreeBlock* b = g_Free[cls]) {
            g_Free[cls] = b->Next;
            g_Listed.fetch_sub(1, std::memory_order_relaxed);
            auto* h = reinterpret_cast<Header*>(b) - 1;
            h->Size = (std::uint32_t)size;
            return b;
        }
    }
    void* raw = std::malloc(sizeof(Header) + (size_t)cls * kGranule);
    if (!raw) return nullptr;
    auto* h = static_cast<Header*>(raw);
    h->Class = cls;
    h->Size = (std::uint32_t)size;
    h->Magic = kMagic;
    g_HeapBlocks.fetch_add(1, std::memory_order_relaxed);
    ++t_HeapBlocks;
    return h + 1;
}

void FreeImpl(void* p, void*) {
    if (!p) return;
    auto* h = static_cast<Header*>(p) - 1;
    if (h->Magic != kMagic) return; // not ours: leak rather than corrupt
    if (h->Class == kLarge) {
        std::free(h);
        return;
    }
    auto* b = static_cast<FreeBlock*>(p);
    std::lock_guard<std::mutex> lk(g_Lock);
    b->Next = g_Free[h->Class];
    g_Free[h->Class] = b;
    g_Listed.fetch_add(1, std::memory_order_relaxed);
}

void* ReallocImpl(void* p, size_t size, void* user) {
    if (!p) return AllocImpl(size, user);
    const auto* h = static_cast<Header*>(p) - 1;
    const size_t old = h->Size;
    void* n = AllocImpl(size, user);
    if (!n) return nullptr;
    std::memcpy(n, p, old < size ? old : size);
    FreeImpl(p, user);
    return n;
}

} // namespace

const ma_allocation_callbacks* Callbacks() {
    static const ma_allocation_callbacks cb = {nullptr, AllocImpl, ReallocImpl, FreeImpl};
    return &cb;
}

std::uint64_t ThreadHeapBlocks() { return t_HeapBlocks; }
std::uint64_t HeapBlocks() { return g_HeapBlocks.load(std::memory_order_relaxed); }
std::uint64_t FreeBlocks() { return g_Listed.load(std::memory_order_relaxed); }

void Trim() {
    std::lock_guard<std::mutex> lk(g_Lock);
    for (FreeBlock*& head : g_Free) {
        while (head) {
            FreeBlock* next = head->Next;
            std::free(reinterpret_cast<Header*>(head) - 1);
            head = next;
        }
    }
    g_Listed.store(0, std::memory_order_relaxed);
}

} // namespace AudioAlloc
