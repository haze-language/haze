#include "hazert.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <new>
#include <string>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#if !defined(MAP_ANONYMOUS) && defined(MAP_ANON)
#define MAP_ANONYMOUS MAP_ANON
#endif
#endif

#if !defined(_WIN32)
extern "C" int32_t hzrt_set_nonblocking(int64_t handle) {
    const int fd = static_cast<int>(handle);
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return 0;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 ? 1 : 0;
}
#endif

// Non-zero when a collection or safepoint rendezvous is pending.  Generated
// code checks this before calling haze_gc_poll, so loop safepoints are a load
// and a branch in the common case.  Declared with C linkage so QBE can emit
// direct references to the symbol.
extern "C" {
std::atomic<uint32_t> haze_gc_pending{0};
/* Whether the compiler-emitted inline allocation fast path is active.  It is
   cleared in mark-and-sweep mode and in stress mode. */
uint32_t haze_gc_inline = 0;
/* Current mutator, exported so QBE generated code can inline the bump
   allocator without a runtime call.  initial-exec keeps the access cheap.
   `__thread` emits the externally visible TLS symbol that QBE references on
   ELF and Mach-O; `thread_local` makes that symbol local on Mach-O. */
#if defined(_MSC_VER)
thread_local void* haze_tls_mutator = nullptr;
#else
__thread __attribute__((tls_model("initial-exec"))) void* haze_tls_mutator = nullptr;
#endif
/* Current line-mark epoch, exported for the inline allocation path. */
uint8_t haze_epoch = 1;
}

#if defined(__GNUC__) || defined(__clang__)
#define HAZE_ALWAYS_INLINE __attribute__((always_inline)) inline
#else
#define HAZE_ALWAYS_INLINE inline
#endif

namespace {

constexpr uint32_t GRANULE = 16;
constexpr uint32_t HEADER_SIZE = 8;
constexpr uint32_t LINE_SIZE = 128;
constexpr uint32_t BLOCK_SHIFT = 15;
constexpr uint32_t BLOCK_SIZE = 1u << BLOCK_SHIFT;
constexpr uint32_t LINES_PER_BLOCK = BLOCK_SIZE / LINE_SIZE;
constexpr uint32_t LARGE_THRESHOLD = 8192;
constexpr uint32_t NO_BLOCK = 0xffffffffu;
constexpr uint32_t MAX_TYPES = 16384;
constexpr uint32_t MAX_GLOBAL_ROOTS = 8192;
constexpr uint32_t MAX_PINNED = 8192;
constexpr uint32_t MAX_LARGE = 65536;
constexpr uint32_t MAX_MUTATORS = 256;
constexpr uint32_t MAX_WORKERS = 8;
constexpr uint32_t MAP_LEN_OFF = 8;
constexpr uint32_t MAP_USED_OFF = 12;
constexpr uint32_t MAP_ENTRY_CAP_OFF = 16;
constexpr uint32_t MAP_TABLE_CAP_OFF = 20;
constexpr uint32_t MAP_TABLE_USED_OFF = 24;
constexpr uint32_t MAP_FLAGS_OFF = 28;
constexpr uint32_t MAP_KEYS_OFF = 32;
constexpr uint32_t MAP_VALUES_OFF = 40;
constexpr uint32_t MAP_HASHES_OFF = 48;
constexpr uint32_t MAP_TABLE_OFF = 56;
constexpr uint32_t MAP_PAYLOAD = 56;
constexpr uint32_t MAP_KEY_BITS = 0;
constexpr uint32_t MAP_KEY_STR = 1;
constexpr uint32_t MAP_KEY_F64 = 2;
constexpr uint32_t MAP_VALUE_SCAN = 1u;
constexpr uint32_t MAP_KEY_SCAN = 2u;
constexpr uint32_t MARK_STACK = 1u << 20;
constexpr uint64_t DEFAULT_HEAP = 64ull << 30;
constexpr uint64_t MIN_HEAP = 16ull << 20;
constexpr uint32_t SIZE_TYPE_CACHE = 512;
constexpr uint32_t REMEMBER_CAP = 1u << 16;
constexpr uint32_t MAX_EVAC_CANDIDATES = 1024;
constexpr uint32_t MAX_EVAC_BLOCKS = 64;
constexpr uint32_t FULL_GC_AFTER_MINORS = 8;
constexpr uint32_t LOS_CLASSES = 34;
constexpr uint32_t LOS_MIN_CLASS = 64;
constexpr uint64_t LOS_MAX_OBJECT = 256ull << 20;

template <typename T> class AtomicRef {
public:
    explicit AtomicRef(T& value) : ptr_(&value) {}

    AtomicRef(const AtomicRef&) = delete;
    AtomicRef& operator=(const AtomicRef&) = delete;

#if defined(_MSC_VER)
    T load(std::memory_order) const {
        if constexpr (sizeof(T) == 1)
            return static_cast<T>(
                _InterlockedCompareExchange8(reinterpret_cast<volatile char*>(ptr_), 0, 0));
        else if constexpr (sizeof(T) == 2)
            return static_cast<T>(
                _InterlockedCompareExchange16(reinterpret_cast<volatile short*>(ptr_), 0, 0));
        else if constexpr (sizeof(T) == 4)
            return static_cast<T>(
                _InterlockedCompareExchange(reinterpret_cast<volatile long*>(ptr_), 0, 0));
        else
            return static_cast<T>(
                _InterlockedCompareExchange64(reinterpret_cast<volatile long long*>(ptr_), 0, 0));
    }

    void store(T value, std::memory_order) const {
        if constexpr (sizeof(T) == 1)
            _InterlockedExchange8(reinterpret_cast<volatile char*>(ptr_), static_cast<char>(value));
        else if constexpr (sizeof(T) == 2)
            _InterlockedExchange16(reinterpret_cast<volatile short*>(ptr_),
                                   static_cast<short>(value));
        else if constexpr (sizeof(T) == 4)
            _InterlockedExchange(reinterpret_cast<volatile long*>(ptr_), static_cast<long>(value));
        else
            _InterlockedExchange64(reinterpret_cast<volatile long long*>(ptr_),
                                   static_cast<long long>(value));
    }

    T exchange(T value, std::memory_order) const {
        if constexpr (sizeof(T) == 1)
            return static_cast<T>(_InterlockedExchange8(reinterpret_cast<volatile char*>(ptr_),
                                                        static_cast<char>(value)));
        else if constexpr (sizeof(T) == 2)
            return static_cast<T>(_InterlockedExchange16(reinterpret_cast<volatile short*>(ptr_),
                                                         static_cast<short>(value)));
        else if constexpr (sizeof(T) == 4)
            return static_cast<T>(_InterlockedExchange(reinterpret_cast<volatile long*>(ptr_),
                                                       static_cast<long>(value)));
        else
            return static_cast<T>(_InterlockedExchange64(
                reinterpret_cast<volatile long long*>(ptr_), static_cast<long long>(value)));
    }

    bool compare_exchange_strong(T& expected, T desired, std::memory_order,
                                 std::memory_order) const {
        T old;
        if constexpr (sizeof(T) == 1)
            old = static_cast<T>(_InterlockedCompareExchange8(
                reinterpret_cast<volatile char*>(ptr_), static_cast<char>(desired),
                static_cast<char>(expected)));
        else if constexpr (sizeof(T) == 2)
            old = static_cast<T>(_InterlockedCompareExchange16(
                reinterpret_cast<volatile short*>(ptr_), static_cast<short>(desired),
                static_cast<short>(expected)));
        else if constexpr (sizeof(T) == 4)
            old = static_cast<T>(_InterlockedCompareExchange(reinterpret_cast<volatile long*>(ptr_),
                                                             static_cast<long>(desired),
                                                             static_cast<long>(expected)));
        else
            old = static_cast<T>(_InterlockedCompareExchange64(
                reinterpret_cast<volatile long long*>(ptr_), static_cast<long long>(desired),
                static_cast<long long>(expected)));
        if (old == expected)
            return true;
        expected = old;
        return false;
    }

    T fetch_or(T value, std::memory_order) const {
        if constexpr (sizeof(T) == 1)
            return static_cast<T>(
                _InterlockedOr8(reinterpret_cast<volatile char*>(ptr_), static_cast<char>(value)));
        else if constexpr (sizeof(T) == 2)
            return static_cast<T>(_InterlockedOr16(reinterpret_cast<volatile short*>(ptr_),
                                                   static_cast<short>(value)));
        else if constexpr (sizeof(T) == 4)
            return static_cast<T>(
                _InterlockedOr(reinterpret_cast<volatile long*>(ptr_), static_cast<long>(value)));
        else
            return static_cast<T>(_InterlockedOr64(reinterpret_cast<volatile long long*>(ptr_),
                                                   static_cast<long long>(value)));
    }

    T fetch_and(T value, std::memory_order) const {
        if constexpr (sizeof(T) == 1)
            return static_cast<T>(
                _InterlockedAnd8(reinterpret_cast<volatile char*>(ptr_), static_cast<char>(value)));
        else if constexpr (sizeof(T) == 2)
            return static_cast<T>(_InterlockedAnd16(reinterpret_cast<volatile short*>(ptr_),
                                                    static_cast<short>(value)));
        else if constexpr (sizeof(T) == 4)
            return static_cast<T>(
                _InterlockedAnd(reinterpret_cast<volatile long*>(ptr_), static_cast<long>(value)));
        else
            return static_cast<T>(_InterlockedAnd64(reinterpret_cast<volatile long long*>(ptr_),
                                                    static_cast<long long>(value)));
    }

#else
    T load(std::memory_order order) const {
        return __atomic_load_n(ptr_, order_to_builtin(order));
    }

    void store(T value, std::memory_order order) const {
        __atomic_store_n(ptr_, value, order_to_builtin(order));
    }

    T exchange(T value, std::memory_order order) const {
        return __atomic_exchange_n(ptr_, value, order_to_builtin(order));
    }

    bool compare_exchange_strong(T& expected, T desired, std::memory_order success,
                                 std::memory_order failure) const {
        return __atomic_compare_exchange_n(ptr_, &expected, desired, false,
                                           order_to_builtin(success), order_to_builtin(failure));
    }

    T fetch_or(T value, std::memory_order order) const {
        return __atomic_fetch_or(ptr_, value, order_to_builtin(order));
    }

    T fetch_and(T value, std::memory_order order) const {
        return __atomic_fetch_and(ptr_, value, order_to_builtin(order));
    }

private:
    static int order_to_builtin(std::memory_order order) {
        switch (order) {
        case std::memory_order_relaxed:
            return __ATOMIC_RELAXED;
        case std::memory_order_consume:
            return __ATOMIC_CONSUME;
        case std::memory_order_acquire:
            return __ATOMIC_ACQUIRE;
        case std::memory_order_release:
            return __ATOMIC_RELEASE;
        case std::memory_order_acq_rel:
            return __ATOMIC_ACQ_REL;
        case std::memory_order_seq_cst:
            return __ATOMIC_SEQ_CST;
        }
        return __ATOMIC_SEQ_CST;
    }
#endif

private:
    T* ptr_;
};

struct alignas(8) Header {
    uint32_t type_id;
    uint8_t mark;
    uint8_t flags;
    uint16_t aux;
};
static_assert(sizeof(Header) == 8, "Header must be 8 bytes");

enum HeaderFlags : uint8_t {
    PINNED = 1u << 0,
    REMEMBERED = 1u << 1,
    LARGE = 1u << 2,
    LIST_PTR = 1u << 3,
    BUSY = 1u << 4,
    FORWARDED = 1u << 5,
    STR_BUILDER = 1u << 6,
    OLD = 1u << 7,
};

/// Managed string layout: header (8), byte length (8), data + NUL.  Builder
/// strings insert an 8-byte capacity after the length, so their data starts at
/// offset 24.  Literals in .rodata use the ordinary layout with a zero header.
static inline bool str_is_builder(const char* value) {
    return value && (reinterpret_cast<const Header*>(value)->flags & STR_BUILDER);
}

static inline const char* str_data(const char* value) {
    if (!value)
        return "";
    return value + (str_is_builder(value) ? 24 : 16);
}

static inline char* str_data_mut(char* value) {
    return value + (str_is_builder(value) ? 24 : 16);
}

static inline uint64_t str_len(const char* value) {
    return value ? *reinterpret_cast<const uint64_t*>(value + 8) : 0;
}

static const struct {
    uint64_t header;
    uint64_t length;
    char terminator;
} g_empty_str = {0, 0, 0};

static const char* empty_str() {
    return reinterpret_cast<const char*>(&g_empty_str);
}

enum MutatorFlags : uint32_t {
    IN_NATIVE = 1u << 0,
};

enum class BlockState : uint8_t {
    FREE = 0,
    ALLOCATING,
    RECYCLABLE,
    FULL,
    EVAC_SOURCE,
    EVAC_TARGET,
    LOS_RESERVED,
};

struct BlockMeta {
    uint32_t next;
    uint16_t holes;
    uint16_t marked_lines;
    uint8_t state;
    uint8_t generation;
    uint8_t flags;
    uint8_t age;
    uint32_t owner;
};
static_assert(sizeof(BlockMeta) == 16, "BlockMeta must be 16 bytes");

struct TypeDesc {
    uint32_t size;
    uint16_t pointer_count;
    uint16_t flags;
    const uint32_t* pointer_offsets;
};

struct RootMap {
    uint32_t count;
    uint32_t frame_size;
    const uint32_t* offsets;
};

struct alignas(64) Mutator {
    void* cursor;
    void* limit;
    void* ocursor;
    void* olimit;
    void* nursery_cursor;
    void* nursery_limit;
    HazeRootFrame* root_frame;
    uint32_t thread_id;
    uint32_t flags;
    uint8_t poll;
    uint8_t fresh;
    uint8_t reserved[6];
    uint32_t current_block;
    uint32_t overflow_block;
    uint32_t safepoint_state;
    uint32_t registered;
    // Cached for the compiler-emitted inline allocation path.
    void* block_base;
    uint8_t* line_base;
};

static_assert(offsetof(Mutator, cursor) == 0, "inline allocator ABI");
static_assert(offsetof(Mutator, limit) == 8, "inline allocator ABI");
static_assert(offsetof(Mutator, block_base) == 88, "inline allocator ABI");
static_assert(offsetof(Mutator, line_base) == 96, "inline allocator ABI");

struct LargeObj {
    void* base;
    size_t size;
};

inline Mutator* tls_mutator() {
    return static_cast<Mutator*>(haze_tls_mutator);
}

inline void set_tls_mutator(Mutator* m) {
    haze_tls_mutator = m;
}

inline uint32_t align_up(uint32_t n, uint32_t a) {
    return (n + a - 1) & ~(a - 1);
}

inline uint64_t align_down64(uint64_t n, uint64_t a) {
    return n & ~(a - 1);
}

inline bool env_on(const char* name) {
    const char* v = std::getenv(name);
    return v && *v && std::strcmp(v, "0") != 0;
}

uint64_t env_u64(const char* name, uint64_t fallback) {
    const char* v = std::getenv(name);
    if (!v || !*v)
        return fallback;
    char* end = nullptr;
    unsigned long long n = std::strtoull(v, &end, 0);
    if (end == v)
        return fallback;
    if (*end == 'k' || *end == 'K')
        n <<= 10;
    else if (*end == 'm' || *end == 'M')
        n <<= 20;
    else if (*end == 'g' || *end == 'G')
        n <<= 30;
    return n;
}

#if defined(_WIN32)
void* os_reserve(size_t n) {
    return VirtualAlloc(nullptr, n, MEM_RESERVE, PAGE_NOACCESS);
}
bool os_commit(void* p, size_t n) {
    return VirtualAlloc(p, n, MEM_COMMIT, PAGE_READWRITE) != nullptr;
}
void* os_alloc_zeroed(size_t n) {
    return VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}
void os_free(void* p, size_t) {
    if (p)
        VirtualFree(p, 0, MEM_RELEASE);
}
#else
void* os_reserve(size_t n) {
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_NORESERVE
    flags |= MAP_NORESERVE;
#endif
    // Reserve the whole heap writable.  With MAP_NORESERVE this only costs
    // virtual address space, and the pages are faulted in on first touch, so
    // per-block mprotect (commit) calls are unnecessary.
    void* p = mmap(nullptr, n, PROT_READ | PROT_WRITE, flags, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}
bool os_commit(void*, size_t) {
    return true;
}
void* os_alloc_zeroed(size_t n) {
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_NORESERVE
    flags |= MAP_NORESERVE;
#endif
    void* p = mmap(nullptr, n, PROT_READ | PROT_WRITE, flags, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}
void os_free(void* p, size_t n) {
    if (p)
        munmap(p, n);
}
#endif

struct ThreadStart {
    void (*fn)(void*);
    void* arg;
};

#if defined(_WIN32)
using OsThread = HANDLE;
DWORD WINAPI os_thread_trampoline(LPVOID p) {
    ThreadStart* start = static_cast<ThreadStart*>(p);
    start->fn(start->arg);
    return 0;
}
bool os_thread_start(OsThread& thread, ThreadStart* start) {
    thread = CreateThread(nullptr, 0, os_thread_trampoline, start, 0, nullptr);
    return thread != nullptr;
}
void os_thread_join(OsThread thread) {
    if (thread) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
}
void os_yield() {
    SwitchToThread();
}
#else
using OsThread = pthread_t;
void* os_thread_trampoline(void* p) {
    ThreadStart* start = static_cast<ThreadStart*>(p);
    start->fn(start->arg);
    return nullptr;
}
bool os_thread_start(OsThread& thread, ThreadStart* start) {
    return pthread_create(&thread, nullptr, os_thread_trampoline, start) == 0;
}
void os_thread_join(OsThread thread) {
    pthread_join(thread, nullptr);
}
void os_yield() {
    sched_yield();
}
#endif

struct HazeThread {
    ThreadStart start;
    OsThread thread;
    void* entry;
    bool pinned;
};

struct HazeMutex {
#if defined(_WIN32)
    CRITICAL_SECTION lock;
#else
    pthread_mutex_t lock;
#endif
};

void haze_thread_entry(void* arg) {
    HazeThread* thread = static_cast<HazeThread*>(arg);
    haze_thread_attach();
    using Entry = void (*)(void*);
    void** closure = static_cast<void**>(thread->entry);
    Entry entry = reinterpret_cast<Entry>(closure[1]);
    entry(thread->entry);
    if (thread->pinned)
        haze_unpin(thread->entry);
    haze_thread_detach();
}

uint32_t detect_workers() {
    uint64_t configured = env_u64("HAZE_GC_WORKERS", 0);
    if (configured)
        return static_cast<uint32_t>(configured > MAX_WORKERS ? MAX_WORKERS : configured);
#if defined(_WIN32)
    uint32_t cpus = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
#else
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    if (cpus < 1)
        cpus = 1;
    return static_cast<uint32_t>(cpus > MAX_WORKERS ? MAX_WORKERS : cpus);
}

void spin_lock(std::atomic_flag& lock);
void spin_unlock(std::atomic_flag& lock);

struct Heap;

struct MarkWork {
    void** items = nullptr;
    uint32_t capacity = 0;
    uint32_t top = 0;
    uint32_t bottom = 0;
    bool owned = false;
    std::atomic_flag lock = ATOMIC_FLAG_INIT;

    bool grow_locked() {
        uint32_t next = capacity ? capacity * 2 : 1024;
        if (next <= capacity)
            return false;
        void** block =
            static_cast<void**>(os_alloc_zeroed(static_cast<size_t>(next) * sizeof(void*)));
        if (!block)
            return false;
        uint32_t count = bottom - top;
        if (count)
            std::memcpy(block, items + top, static_cast<size_t>(count) * sizeof(void*));
        if (owned)
            os_free(items, static_cast<size_t>(capacity) * sizeof(void*));
        items = block;
        capacity = next;
        top = 0;
        bottom = count;
        owned = true;
        return true;
    }

    bool push(void* item) {
        spin_lock(lock);
        if (bottom >= capacity && !grow_locked()) {
            spin_unlock(lock);
            return false;
        }
        items[bottom++] = item;
        spin_unlock(lock);
        return true;
    }

    void release() {
        if (owned)
            os_free(items, static_cast<size_t>(capacity) * sizeof(void*));
        items = nullptr;
        capacity = top = bottom = 0;
        owned = false;
    }

    bool pop(void*& item) {
        spin_lock(lock);
        if (bottom <= top) {
            spin_unlock(lock);
            return false;
        }
        item = items[--bottom];
        spin_unlock(lock);
        return true;
    }

    bool steal(void*& item) {
        spin_lock(lock);
        if (bottom <= top) {
            spin_unlock(lock);
            return false;
        }
        item = items[top++];
        spin_unlock(lock);
        return true;
    }
};

struct MarkWorkerCtx {
    Heap* heap = nullptr;
    MarkWork* work = nullptr;
    MarkWork* all = nullptr;
    uint32_t count = 0;
    uint32_t index = 0;
    std::atomic<uint32_t>* busy = nullptr;
    bool minor = false;
};

struct SweepCtx {
    Heap* heap = nullptr;
    std::atomic<uint32_t>* next = nullptr;
    std::atomic<uint64_t>* live_total = nullptr;
    uint32_t limit = 0;
};

using PoolTask = void (*)(void*, uint32_t);

struct WorkerPool;

struct PoolStart {
    WorkerPool* pool;
    uint32_t index;
};

struct WorkerPool {
#if defined(_WIN32)
    bool ready = false;
#else
    pthread_t threads[MAX_WORKERS];
    PoolStart starts[MAX_WORKERS];
    pthread_mutex_t mutex;
    pthread_cond_t work_cv;
    pthread_cond_t done_cv;
    uint32_t nworkers = 0;
    uint64_t generation = 0;
    uint32_t done = 0;
    bool shutdown = false;
    bool ready = false;
    PoolTask task = nullptr;
    void* arg = nullptr;
#endif
};

void* g_mark_items[MARK_STACK];

struct Heap {
    uint8_t* base = nullptr;
    size_t size = 0;
    uint32_t nblocks = 0;
    BlockMeta* meta = nullptr;
    uint8_t* line_marks = nullptr;
    uint32_t free_head = NO_BLOCK;
    uint32_t nfree = 0;
    uint32_t recyclable_head = NO_BLOCK;
    // Blocks [0, committed) have been made writable.  Committing in chunks
    // keeps the number of mprotect/VirtualAlloc calls tiny for short runs.
    uint32_t committed = 0;
    // High-water mark of blocks that have ever been handed out.  The block
    // metadata is allocated zeroed, so fresh blocks are FREE without needing
    // an O(nblocks) initialization pass (and a short-lived program never pays
    // for a huge reservation).
    uint32_t fresh_next = 0;

    TypeDesc types[MAX_TYPES];
    uint32_t ntypes = 1;
    // Direct-mapped cache for type_for_size: packs (aligned_size << 32) | id.
    // 512 entries covers every ordinary size class without collisions.
    std::atomic<uint64_t> size_type_cache[SIZE_TYPE_CACHE];

    uint8_t epoch = 1;
    std::atomic<bool> initialized{false};
    bool log = false;
    bool verify_mode = false;
    bool poison = false;
    uint32_t stress_n = 0;
    uint32_t stress_counter = 0;
    uint64_t collections = 0;
    uint64_t live_lines_last = 0;
    uint64_t live_large_last = 0;
    uint64_t minor_collections = 0;
    // Growth budget: collect once this many bytes have been handed out since
    // the previous collection.  Keeps the resident set proportional to the
    // live set instead of consuming the whole reservation.
    std::atomic<uint64_t> bytes_since_gc{0};
    std::atomic<uint64_t> gc_threshold{4ull << 20};
    uint64_t min_gc_threshold = 4ull << 20;

    // Real Immix mode.  Mark-and-sweep (the historical collector) keeps
    // real_mode == false and follows the old code paths exactly.
    bool real_mode = true;
    bool generational = true;
    bool evac_enabled = false;
    bool inline_ok = false;

    Mutator main_mutator = {};
    Mutator* mutator = nullptr;

    // Generational state.
    uint64_t nursery_bytes = 0;
    uint64_t nursery_threshold = 4ull << 20;
    // Large objects are only reclaimed by a full trace, so a steady stream of
    // short-lived large allocations must be able to force one.
    uint64_t large_since_gc = 0;
    uint64_t large_gc_threshold = 32ull << 20;
    uint64_t old_live_bytes = 0;
    uint32_t minors_since_full = 0;

    // Remembered set for mutable old->young stores.  Overflow falls back to a
    // full collection so correctness never depends on the set fitting.
    void* remembered[REMEMBER_CAP];
    std::atomic<uint32_t> remembered_count{0};
    std::atomic<uint32_t> remembered_overflow{0};

    // Large object space.  One contiguous arena is bumped for fresh objects and
    // swept objects are recycled through size-class free lists.
    uint8_t* los_base = nullptr;
    size_t los_size = 0;
    uint8_t* los_cursor = nullptr;
    uint8_t* los_end = nullptr;
    void* los_free[LOS_CLASSES];
    LargeObj large[MAX_LARGE];
    uint32_t nlarge = 0;

    // Opportunistic evacuation state.
    uint32_t evac_candidates[MAX_EVAC_CANDIDATES];
    uint32_t nevac_candidates = 0;
    uint8_t* evac_cursor = nullptr;
    uint8_t* evac_limit = nullptr;
    uint32_t evac_block = NO_BLOCK;
    bool evac_active = false;
    bool in_minor = false;

    void** global_roots[MAX_GLOBAL_ROOTS];
    uint32_t nroots = 0;

    void* pinned[MAX_PINNED];
    uint32_t npinned = 0;

    std::atomic<bool> gc_requested{false};
    std::atomic<uint32_t> safepoint_request{0};
    std::atomic<uint32_t> safepoint_arrived{0};
    std::atomic_flag init_lock = ATOMIC_FLAG_INIT;
    std::atomic_flag collector_lock = ATOMIC_FLAG_INIT;
    std::atomic_flag mutator_lock = ATOMIC_FLAG_INIT;
    std::atomic_flag block_lock = ATOMIC_FLAG_INIT;
    std::atomic_flag type_lock = ATOMIC_FLAG_INIT;
    std::atomic_flag root_lock = ATOMIC_FLAG_INIT;
    std::atomic_flag pinned_lock = ATOMIC_FLAG_INIT;

    uint32_t workers = 1;
    WorkerPool pool;
    // The worker pool is created on the first collection rather than on the
    // first allocation.  Many programs (including short benchmark runs) never
    // collect, and spawning threads during startup would otherwise dominate
    // their whole execution time.
    std::atomic<bool> pool_initialized{false};

    Mutator* mutators[MAX_MUTATORS];
    uint32_t nmutators = 0;

    bool init();
    bool reserve_heap(size_t wanted);
    bool init_metadata();
    bool init_pool();
    void ensure_pool();
    void pool_run(PoolTask task, void* arg);
    static void pool_mark_task(void* arg, uint32_t index);
    static void pool_sweep_task(void* arg, uint32_t index);

    Mutator* current();
    Mutator* attach_current();
    void register_mutator(Mutator* m);
    void unregister_mutator(Mutator* m);
    void enter_safepoint();
    void leave_safepoint();
    void collect_locked();
    uint32_t block_index(const void* p) const {
        return static_cast<uint32_t>((static_cast<const uint8_t*>(p) - base) >> BLOCK_SHIFT);
    }
    bool in_heap(const void* p) const {
        uintptr_t a = reinterpret_cast<uintptr_t>(p);
        uintptr_t b = reinterpret_cast<uintptr_t>(base);
        return p && a >= b && a < b + size;
    }
    bool is_large_object(const void* p) const {
        if (!p)
            return false;
        if (in_heap(p))
            return false;
        uintptr_t a = reinterpret_cast<uintptr_t>(p);
        uintptr_t b = reinterpret_cast<uintptr_t>(los_base);
        if (los_base && a >= b && a < b + los_size)
            return true;
        for (uint32_t i = 0; i < nlarge; i++)
            if (large[i].base == p)
                return true;
        return false;
    }

    uint32_t type_for_size(uint32_t total);
    uint32_t register_type(uint32_t total, uint32_t ptr_count, const uint32_t* offsets);

    void* allocate(uint32_t payload, uint32_t type_id);
    void* allocate_fast(uint32_t payload, uint32_t type_id, Mutator* m);
    void* allocate_ordinary(uint32_t total, uint32_t type_id, Mutator* m);
    void* allocate_large(uint32_t total, uint32_t type_id);
    uint32_t acquire_block(Mutator* m, bool nursery);
    void push_free(uint32_t b);
    void push_recyclable(uint32_t b);
    bool try_alloc(Mutator* m, uint32_t total, uint32_t type_id, void** out);
    bool find_hole(Mutator* m, uint32_t total);

    void remember(void* object);
    void clear_remembered();

    void collect(bool minor = false);
    void collect_minor();
    void minor_collect_locked();
    void parallel_mark(bool minor = false);
    void scan_object(void* obj, MarkWorkerCtx& ctx);
    void scan_object_young(void* obj, MarkWorkerCtx& ctx);
    void scan_fields_only(void* obj, MarkWorkerCtx& ctx);
    void mark_worker(MarkWorkerCtx& ctx);
    void mark_worker_minor(MarkWorkerCtx& ctx);
    static void mark_worker_entry(void* arg);
    void parallel_sweep();
    void minor_sweep();
    void sweep_block(uint32_t block, std::atomic<uint64_t>& live_total);
    void sweep_worker(SweepCtx& ctx);
    static void sweep_worker_entry(void* arg);
    void reset_mutator(Mutator* m);
    void verify(bool after);

    // Evacuation.
    void* evac_alloc(uint32_t total);
    void choose_evac_set();
    void evacuate_mark();
    void* resolve_forward(void* obj);
    void* mark_or_evacuate(void* obj);
    void* evacuate_object(void* obj);
    void collect_candidates();

    bool init_los();

    void report(const char* fmt, ...);
};

Heap g_heap;

void spin_lock(std::atomic_flag& lock) {
    while (lock.test_and_set(std::memory_order_acquire))
        os_yield();
}

void spin_unlock(std::atomic_flag& lock) {
    lock.clear(std::memory_order_release);
}

bool Heap::reserve_heap(size_t wanted) {
    size_t n = wanted;
    for (;;) {
        base = static_cast<uint8_t*>(os_reserve(n));
        if (base) {
            size = n;
            nblocks = static_cast<uint32_t>(n / BLOCK_SIZE);
            return true;
        }
        if (n <= MIN_HEAP)
            return false;
        n /= 2;
    }
}

bool Heap::init_metadata() {
    size_t line_bytes = static_cast<size_t>(nblocks) * LINES_PER_BLOCK;
    line_marks = static_cast<uint8_t*>(os_alloc_zeroed(line_bytes));
    meta =
        static_cast<BlockMeta*>(os_alloc_zeroed(static_cast<size_t>(nblocks) * sizeof(BlockMeta)));
    if (!line_marks || !meta)
        return false;

    // The metadata mappings are freshly zeroed, and BlockState::FREE is zero,
    // so blocks start out free without an O(nblocks) initialization pass.
    free_head = NO_BLOCK;
    nfree = 0;
    recyclable_head = NO_BLOCK;
    fresh_next = 0;
    committed = 0;

    types[0].size = 0;
    types[0].pointer_count = 0;
    types[0].flags = 0;
    types[0].pointer_offsets = nullptr;
    ntypes = 1;
    return true;
}

bool Heap::init_los() {
    uint64_t wanted = size / 4;
    if (wanted < (256ull << 20))
        wanted = 256ull << 20;
    if (wanted > (16ull << 30))
        wanted = 16ull << 30;
    wanted = align_down64(wanted, 1ull << 20);
    los_base = static_cast<uint8_t*>(os_reserve(static_cast<size_t>(wanted)));
    if (!los_base) {
        los_size = 0;
        los_cursor = los_end = nullptr;
        return true;
    }
    los_size = static_cast<size_t>(wanted);
    los_cursor = los_base;
    los_end = los_base + los_size;
    std::memset(los_free, 0, sizeof(los_free));
    return true;
}

#if !defined(_WIN32)
void* pool_worker_entry(void* p) {
    PoolStart* start = static_cast<PoolStart*>(p);
    WorkerPool* pool = start->pool;
    uint32_t index = start->index;
    pthread_mutex_lock(&pool->mutex);
    uint64_t seen = 0;
    for (;;) {
        while (!pool->shutdown && pool->generation == seen)
            pthread_cond_wait(&pool->work_cv, &pool->mutex);
        if (pool->shutdown)
            break;
        seen = pool->generation;
        PoolTask task = pool->task;
        void* arg = pool->arg;
        pthread_mutex_unlock(&pool->mutex);
        task(arg, index);
        pthread_mutex_lock(&pool->mutex);
        pool->done++;
        pthread_cond_broadcast(&pool->done_cv);
    }
    pthread_mutex_unlock(&pool->mutex);
    return nullptr;
}
#endif

bool Heap::init_pool() {
#if defined(_WIN32)
    pool.ready = false;
    return true;
#else
    if (workers <= 1) {
        pool.ready = false;
        return true;
    }
    pthread_mutex_init(&pool.mutex, nullptr);
    pthread_cond_init(&pool.work_cv, nullptr);
    pthread_cond_init(&pool.done_cv, nullptr);
    pool.nworkers = 0;
    pool.generation = 0;
    pool.done = 0;
    pool.shutdown = false;
    for (uint32_t i = 1; i < workers; i++) {
        pool.starts[i].pool = &pool;
        pool.starts[i].index = i;
        if (pthread_create(&pool.threads[i], nullptr, pool_worker_entry, &pool.starts[i]) != 0)
            break;
        pool.nworkers++;
    }
    pool.ready = pool.nworkers + 1 == workers;
    if (!pool.ready) {
        pool.shutdown = true;
        pthread_cond_broadcast(&pool.work_cv);
    }
    return true;
#endif
}

void Heap::ensure_pool() {
    // The mark-and-sweep subset has always collected serially; keep its
    // behavior (and its thread footprint) unchanged.
    if (!real_mode)
        return;
    if (pool_initialized.load(std::memory_order_acquire))
        return;
    spin_lock(init_lock);
    if (!pool_initialized.load(std::memory_order_relaxed)) {
        init_pool();
        pool_initialized.store(true, std::memory_order_release);
    }
    spin_unlock(init_lock);
}

void Heap::pool_run(PoolTask task, void* arg) {
#if defined(_WIN32)
    task(arg, 0);
#else
    ensure_pool();
    if (!pool.ready) {
        task(arg, 0);
        return;
    }
    pthread_mutex_lock(&pool.mutex);
    pool.task = task;
    pool.arg = arg;
    pool.done = 0;
    pool.generation++;
    pthread_cond_broadcast(&pool.work_cv);
    pthread_mutex_unlock(&pool.mutex);

    task(arg, 0);

    pthread_mutex_lock(&pool.mutex);
    while (pool.done < pool.nworkers)
        pthread_cond_wait(&pool.done_cv, &pool.mutex);
    pthread_mutex_unlock(&pool.mutex);
#endif
}

void Heap::pool_mark_task(void* arg, uint32_t index) {
    MarkWorkerCtx* contexts = static_cast<MarkWorkerCtx*>(arg);
    contexts[index].heap->mark_worker(contexts[index]);
}

void Heap::pool_sweep_task(void* arg, uint32_t index) {
    SweepCtx* contexts = static_cast<SweepCtx*>(arg);
    contexts[index].heap->sweep_worker(contexts[index]);
}

bool Heap::init() {
    if (initialized.load(std::memory_order_relaxed))
        return true;

    spin_lock(init_lock);
    if (initialized.load(std::memory_order_relaxed)) {
        spin_unlock(init_lock);
        return true;
    }

    log = env_on("HAZE_GC_LOG");
    verify_mode = env_on("HAZE_GC_VERIFY");
    poison = env_on("HAZE_GC_POISON");
    stress_n = static_cast<uint32_t>(env_u64("HAZE_GC_STRESS", 0));
    {
        const char* mode = std::getenv("HAZE_GC_MODE");
        if (mode && *mode) {
            if (std::strcmp(mode, "ms") == 0)
                real_mode = false;
            else if (std::strcmp(mode, "real") == 0)
                real_mode = true;
        }
    }
    generational = real_mode && env_u64("HAZE_GC_GENERATIONAL", 1) != 0;
    evac_enabled = real_mode && env_on("HAZE_GC_EVAC");
    min_gc_threshold = env_u64("HAZE_GC_HEAP_BUDGET", 4ull << 20);
    if (min_gc_threshold < (1ull << 20))
        min_gc_threshold = 1ull << 20;
    gc_threshold.store(min_gc_threshold, std::memory_order_relaxed);
    workers = detect_workers();
    if (workers < 1)
        workers = 1;

    uint64_t wanted = env_u64("HAZE_HEAP_SIZE", DEFAULT_HEAP);
    if (wanted < MIN_HEAP)
        wanted = MIN_HEAP;
    wanted = align_down64(wanted, BLOCK_SIZE);

    for (;;) {
        if (!reserve_heap(static_cast<size_t>(wanted))) {
            report("could not reserve a %llu-byte heap", static_cast<unsigned long long>(wanted));
            spin_unlock(init_lock);
            return false;
        }
        if (init_metadata())
            break;
        os_free(line_marks, static_cast<size_t>(nblocks) * LINES_PER_BLOCK);
        os_free(meta, static_cast<size_t>(nblocks) * sizeof(BlockMeta));
        line_marks = nullptr;
        meta = nullptr;
        os_free(base, size);
        base = nullptr;
        if (wanted <= MIN_HEAP) {
            report("could not allocate collector side metadata");
            spin_unlock(init_lock);
            return false;
        }
        wanted /= 2;
        wanted = align_down64(wanted, BLOCK_SIZE);
    }

    if (real_mode) {
        if (!init_los()) {
            report("could not reserve large object space");
            spin_unlock(init_lock);
            return false;
        }
    } else {
        los_base = nullptr;
        los_size = 0;
        los_cursor = los_end = nullptr;
    }
    nursery_threshold = env_u64("HAZE_GC_NURSERY", min_gc_threshold);
    if (nursery_threshold < (1ull << 20))
        nursery_threshold = 1ull << 20;
    large_gc_threshold = env_u64("HAZE_GC_LARGE_BUDGET", 32ull << 20);
    if (large_gc_threshold < (1ull << 20))
        large_gc_threshold = 1ull << 20;
    inline_ok = real_mode && stress_n == 0 && !poison;
    haze_gc_inline = inline_ok ? 1u : 0u;

    std::memset(&main_mutator, 0, sizeof(main_mutator));
    main_mutator.current_block = NO_BLOCK;
    main_mutator.overflow_block = NO_BLOCK;
    mutator = &main_mutator;
    set_tls_mutator(&main_mutator);
    register_mutator(&main_mutator);
    initialized = true;
    spin_unlock(init_lock);

    if (gc_requested.load(std::memory_order_relaxed))
        haze_gc_pending.store(1, std::memory_order_release);

    if (log)
        report("heap: %llu bytes, %u blocks, %u lines/block", static_cast<unsigned long long>(size),
               nblocks, LINES_PER_BLOCK);
    return true;
}

void Heap::register_mutator(Mutator* m) {
    spin_lock(mutator_lock);
    if (nmutators < MAX_MUTATORS) {
        mutators[nmutators++] = m;
        m->registered = 1;
    }
    spin_unlock(mutator_lock);
}

void Heap::unregister_mutator(Mutator* m) {
    spin_lock(mutator_lock);
    for (uint32_t i = 0; i < nmutators; i++) {
        if (mutators[i] == m) {
            mutators[i] = mutators[--nmutators];
            m->registered = 0;
            break;
        }
    }
    spin_unlock(mutator_lock);
}

void Heap::enter_safepoint() {
    Mutator* m = current();
    if (!m || m->safepoint_state)
        return;
    m->safepoint_state = 1;
    safepoint_arrived.fetch_add(1, std::memory_order_acq_rel);
}

void Heap::leave_safepoint() {
    Mutator* m = tls_mutator();
    if (!m || !m->safepoint_state)
        return;
    while (safepoint_request.load(std::memory_order_acquire))
        os_yield();
    m->safepoint_state = 0;
    safepoint_arrived.fetch_sub(1, std::memory_order_acq_rel);
}

Mutator* Heap::attach_current() {
    if (tls_mutator())
        return tls_mutator();

    Mutator* m = static_cast<Mutator*>(os_alloc_zeroed(sizeof(Mutator)));
    if (!m) {
        haze_panic("could not allocate mutator");
        return &main_mutator;
    }
    m->current_block = NO_BLOCK;
    m->overflow_block = NO_BLOCK;
    set_tls_mutator(m);
    register_mutator(m);

    if (safepoint_request.load(std::memory_order_acquire)) {
        enter_safepoint();
        leave_safepoint();
    }
    return m;
}

Mutator* Heap::current() {
    Mutator* m = tls_mutator();
    if (m)
        return m;
    if (!initialized.load(std::memory_order_relaxed))
        init();
    return tls_mutator() ? tls_mutator() : attach_current();
}

uint32_t Heap::type_for_size(uint32_t total) {
    total = align_up(total, GRANULE);
    std::atomic<uint64_t>& cached = size_type_cache[(total >> 4) & (SIZE_TYPE_CACHE - 1)];
    uint64_t entry = cached.load(std::memory_order_relaxed);
    if (static_cast<uint32_t>(entry >> 32) == total)
        return static_cast<uint32_t>(entry);

    spin_lock(type_lock);
    for (uint32_t i = 1; i < ntypes; i++) {
        if (types[i].size == total && types[i].pointer_count == 0) {
            spin_unlock(type_lock);
            cached.store((static_cast<uint64_t>(total) << 32) | i, std::memory_order_relaxed);
            return i;
        }
    }
    if (ntypes >= MAX_TYPES) {
        spin_unlock(type_lock);
        report("type table exhausted");
        std::abort();
    }
    uint32_t id = ntypes++;
    types[id].size = total;
    types[id].pointer_count = 0;
    types[id].flags = 0;
    types[id].pointer_offsets = nullptr;
    spin_unlock(type_lock);
    cached.store((static_cast<uint64_t>(total) << 32) | id, std::memory_order_relaxed);
    return id;
}

uint32_t Heap::register_type(uint32_t total, uint32_t ptr_count, const uint32_t* offsets) {
    total = align_up(total, GRANULE);
    spin_lock(type_lock);
    for (uint32_t i = 1; i < ntypes; i++) {
        if (types[i].size == total && types[i].pointer_count == ptr_count &&
            types[i].pointer_offsets == offsets) {
            spin_unlock(type_lock);
            return i;
        }
    }
    if (ntypes >= MAX_TYPES) {
        spin_unlock(type_lock);
        report("type table exhausted");
        std::abort();
    }
    uint32_t id = ntypes++;
    types[id].size = total;
    types[id].pointer_count = static_cast<uint16_t>(ptr_count);
    types[id].flags = 0;
    types[id].pointer_offsets = offsets;
    spin_unlock(type_lock);
    if (ptr_count == 0)
        size_type_cache[(total >> 4) & (SIZE_TYPE_CACHE - 1)].store(
            (static_cast<uint64_t>(total) << 32) | id, std::memory_order_relaxed);
    return id;
}

void Heap::push_free(uint32_t b) {
    spin_lock(block_lock);
    meta[b].next = free_head;
    meta[b].state = static_cast<uint8_t>(BlockState::FREE);
    meta[b].holes = LINES_PER_BLOCK;
    meta[b].marked_lines = 0;
    meta[b].generation = 1;
    free_head = b;
    nfree++;
    spin_unlock(block_lock);
}

void Heap::push_recyclable(uint32_t b) {
    spin_lock(block_lock);
    meta[b].next = recyclable_head;
    meta[b].state = static_cast<uint8_t>(BlockState::RECYCLABLE);
    recyclable_head = b;
    spin_unlock(block_lock);
}

void Heap::remember(void* object) {
    if (!object)
        return;
    Header* h = static_cast<Header*>(object);
    uint8_t flags = AtomicRef<uint8_t>(h->flags).load(std::memory_order_acquire);
    if (flags & REMEMBERED)
        return;
    uint8_t desired = static_cast<uint8_t>(flags | REMEMBERED);
    if (!AtomicRef<uint8_t>(h->flags).compare_exchange_strong(
            flags, desired, std::memory_order_acq_rel, std::memory_order_acquire))
        return;
    uint32_t i = remembered_count.fetch_add(1, std::memory_order_relaxed);
    if (i < REMEMBER_CAP) {
        remembered[i] = object;
    } else {
        remembered_overflow.store(1, std::memory_order_release);
        remembered_count.store(REMEMBER_CAP, std::memory_order_relaxed);
    }
}

void Heap::clear_remembered() {
    uint32_t n = remembered_count.load(std::memory_order_acquire);
    if (n > REMEMBER_CAP)
        n = REMEMBER_CAP;
    for (uint32_t i = 0; i < n; i++) {
        void* p = remembered[i];
        if (!p)
            continue;
        Header* h = static_cast<Header*>(p);
        AtomicRef<uint8_t>(h->flags).fetch_and(static_cast<uint8_t>(~REMEMBERED),
                                               std::memory_order_acq_rel);
        remembered[i] = nullptr;
    }
    remembered_count.store(0, std::memory_order_release);
}

uint32_t Heap::acquire_block(Mutator* m, bool nursery) {
    for (;;) {
        uint32_t b = NO_BLOCK;
        bool from_free = false;
        bool fresh = false;
        spin_lock(block_lock);
        // Nursery allocation may only use wholly-free blocks: a block's
        // generation is a block-level property, so mixing young objects into
        // old blocks would make them invisible to a minor collection.
        bool use_recyclable = !(real_mode && generational && nursery);
        if (use_recyclable && recyclable_head != NO_BLOCK) {
            b = recyclable_head;
            recyclable_head = meta[b].next;
            meta[b].next = NO_BLOCK;
        } else if (free_head != NO_BLOCK) {
            b = free_head;
            free_head = meta[b].next;
            meta[b].next = NO_BLOCK;
            from_free = true;
            if (nfree)
                nfree--;
        } else if (fresh_next < nblocks) {
            b = fresh_next++;
            from_free = true;
            fresh = true;
        }
        if (b == NO_BLOCK) {
            spin_unlock(block_lock);
            return NO_BLOCK;
        }
        meta[b].state = static_cast<uint8_t>(BlockState::ALLOCATING);
        meta[b].owner = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(m) & 0xffffffffu);
        meta[b].age = 0;
        meta[b].generation = nursery ? 0 : 1;
        m->reserved[0] = nursery ? 0 : 1;
        spin_unlock(block_lock);

        if (from_free) {
            if (b >= committed) {
                constexpr uint32_t COMMIT_CHUNK = 128; // 4 MiB
                uint32_t end = b + COMMIT_CHUNK;
                if (end > nblocks || end < b)
                    end = nblocks;
                if (!os_commit(base + static_cast<size_t>(committed) * BLOCK_SIZE,
                               static_cast<size_t>(end - committed) * BLOCK_SIZE)) {
                    report("could not commit blocks %u..%u", committed, end);
                    std::abort();
                }
                committed = end;
            }
            if (!fresh) {
                std::memset(line_marks + static_cast<size_t>(b) * LINES_PER_BLOCK, 0,
                            LINES_PER_BLOCK);
            }
            meta[b].holes = LINES_PER_BLOCK;
            meta[b].marked_lines = 0;
        }
        m->fresh = fresh ? 1 : 0;

        uint8_t* block = base + static_cast<size_t>(b) * BLOCK_SIZE;
        // Allocations initialize every field the collector can observe, so
        // recycled blocks do not need clearing.  Poison mode still wipes them
        // so tests can detect reads of uninitialized memory.
        if (poison && from_free && !fresh)
            std::memset(block, 0, BLOCK_SIZE);
        m->current_block = b;
        m->block_base = block;
        m->line_base = line_marks + static_cast<size_t>(b) * LINES_PER_BLOCK;
        m->cursor = block;
        m->limit = block + BLOCK_SIZE;
        bytes_since_gc.fetch_add(BLOCK_SIZE, std::memory_order_relaxed);
        if (real_mode && generational && nursery)
            nursery_bytes += BLOCK_SIZE;

        if (meta[b].marked_lines == 0 && !from_free) {
            std::memset(line_marks + static_cast<size_t>(b) * LINES_PER_BLOCK, 0, LINES_PER_BLOCK);
        }

        return b;
    }
}

bool Heap::find_hole(Mutator* m, uint32_t total) {
    uint32_t b = m->current_block;
    if (b == NO_BLOCK)
        return false;
    // Nursery blocks are pure bump arenas: their line marks are derived by
    // tracing, so unmarked space is not a reusable hole.
    if (real_mode && generational && meta[b].generation == 0)
        return false;
    uint8_t* block = base + static_cast<size_t>(b) * BLOCK_SIZE;
    size_t off = static_cast<uint8_t*>(m->cursor) - block;
    if (off >= BLOCK_SIZE)
        return false;
    uint32_t line = static_cast<uint32_t>(off) / LINE_SIZE;
    uint32_t base_line = b * LINES_PER_BLOCK;

    while (line < LINES_PER_BLOCK) {
        if (line_marks[base_line + line] == epoch) {
            line++;
            continue;
        }
        uint32_t end = line;
        while (end < LINES_PER_BLOCK && line_marks[base_line + end] != epoch)
            end++;
        uint32_t bytes = (end - line) * LINE_SIZE;
        if (bytes >= total) {
            m->block_base = block;
            m->line_base = line_marks + static_cast<size_t>(b) * LINES_PER_BLOCK;
            m->cursor = block + static_cast<size_t>(line) * LINE_SIZE;
            m->limit = block + static_cast<size_t>(end) * LINE_SIZE;
            // Recycled holes hold stale pointers, so they are cleared outside
            // the allocation fast path before the inline allocator sees them.
            if (real_mode)
                std::memset(m->cursor, 0, bytes);
            return true;
        }
        line = end;
    }
    return false;
}

HAZE_ALWAYS_INLINE bool Heap::try_alloc(Mutator* m, uint32_t total, uint32_t type_id, void** out) {
    uint8_t* p = static_cast<uint8_t*>(m->cursor);
    if (!p || p + total > static_cast<uint8_t*>(m->limit))
        return false;

    uint32_t b = m->current_block;
    if (b == NO_BLOCK)
        return false;

    uint8_t* block = base + static_cast<size_t>(b) * BLOCK_SIZE;
    uint32_t first_line = static_cast<uint32_t>(p - block) / LINE_SIZE;
    uint32_t last_line = static_cast<uint32_t>((p + total - 1) - block) / LINE_SIZE;
    uint32_t base_line = b * LINES_PER_BLOCK;

    m->cursor = p + total;

    Header* h = reinterpret_cast<Header*>(p);
    h->type_id = type_id;
    h->mark = 0;
    h->flags = (real_mode && generational && meta[b].generation != 0) ? OLD : 0;
    h->aux = 0;
    // Mark-and-sweep clears each object as it is handed out.  The real
    // allocator relies on callers initializing the observed fields, so this
    // pass is only needed by the legacy collector.
    if (!real_mode) {
        uint32_t zero_bytes = total - HEADER_SIZE;
        if (zero_bytes <= 128) {
            uint64_t* words = reinterpret_cast<uint64_t*>(p + HEADER_SIZE);
            do {
                *words++ = 0;
                zero_bytes -= 8;
            } while (zero_bytes);
        } else {
            std::memset(p + HEADER_SIZE, 0, zero_bytes);
        }
    }

    for (uint32_t line = first_line; line <= last_line; line++)
        line_marks[base_line + line] = epoch;

    *out = p;
    return true;
}

static uint32_t los_class_for(uint32_t total) {
    uint32_t size = total < LOS_MIN_CLASS ? LOS_MIN_CLASS : total;
    uint32_t cls = 0;
    while (cls + 1 < LOS_CLASSES && (LOS_MIN_CLASS << cls) < size)
        cls++;
    return cls;
}

static uint32_t los_class_size(uint32_t cls) {
    return LOS_MIN_CLASS << cls;
}

void* Heap::allocate_large(uint32_t total, uint32_t type_id) {
    if (nlarge >= MAX_LARGE) {
        report("large object table exhausted");
        std::abort();
    }
    void* p = nullptr;
    if (real_mode && total <= LOS_MAX_OBJECT) {
        uint32_t cls = los_class_for(total);
        p = los_free[cls];
        if (p) {
            los_free[cls] = *static_cast<void**>(p);
            if (poison)
                std::memset(p, 0, total);
        } else {
            uint32_t size = los_class_size(cls);
            if (los_cursor && static_cast<size_t>(los_end - los_cursor) >= size) {
                p = los_cursor;
                los_cursor += size;
            }
        }
        if (!p)
            return nullptr;
    } else {
        p = os_alloc_zeroed(total);
        if (!p)
            return nullptr;
    }
    Header* h = static_cast<Header*>(p);
    h->type_id = type_id;
    h->mark = 0;
    h->flags = LARGE | OLD;
    h->aux = 0;
    large[nlarge].base = p;
    large[nlarge].size = total;
    nlarge++;
    bytes_since_gc.fetch_add(total, std::memory_order_relaxed);
    large_since_gc += total;
    // Large objects are old from birth, so any nursery reference installed
    // while constructing them must be discovered by the next minor collection.
    if (real_mode && generational)
        remember(p);
    return p;
}

void* Heap::allocate_ordinary(uint32_t total, uint32_t type_id, Mutator* m) {
    bool nursery = real_mode && generational;
    for (uint32_t attempt = 0; attempt < 4; attempt++) {
        for (;;) {
            if (m->current_block != NO_BLOCK) {
                void* p = nullptr;
                if (try_alloc(m, total, type_id, &p))
                    return p;
                if (find_hole(m, total) && try_alloc(m, total, type_id, &p))
                    return p;
                meta[m->current_block].state = static_cast<uint8_t>(BlockState::FULL);
                m->current_block = NO_BLOCK;
                m->cursor = m->limit = nullptr;
            }

            uint32_t b = acquire_block(m, nursery);
            if (b == NO_BLOCK)
                break;
            m->current_block = b;
            uint8_t* block = base + static_cast<size_t>(b) * BLOCK_SIZE;
            m->cursor = block;
            m->limit = block + BLOCK_SIZE;

            if (meta[b].marked_lines != 0) {
                void* p = nullptr;
                if (find_hole(m, total) && try_alloc(m, total, type_id, &p))
                    return p;
                meta[b].state = static_cast<uint8_t>(BlockState::FULL);
                m->current_block = NO_BLOCK;
                m->cursor = m->limit = nullptr;
                continue;
            }

            void* p = nullptr;
            if (try_alloc(m, total, type_id, &p))
                return p;
            meta[b].state = static_cast<uint8_t>(BlockState::FULL);
            m->current_block = NO_BLOCK;
            m->cursor = m->limit = nullptr;
        }

        if (real_mode && generational) {
            if (remembered_overflow.load(std::memory_order_acquire)) {
                collect();
                continue;
            }
            if (attempt == 0) {
                collect_minor();
                continue;
            }
            if (attempt == 1) {
                collect();
                continue;
            }
            // A full collection should have produced free nursery blocks.  If
            // not, fall through: acquire_block will hand out fresh blocks.
            break;
        }
        collect();
        if (attempt > 0)
            break;
    }
    return nullptr;
}

HAZE_ALWAYS_INLINE void* Heap::allocate_fast(uint32_t payload, uint32_t type_id, Mutator* m) {
    if (stress_n)
        return nullptr;
    uint32_t total = align_up(HEADER_SIZE + payload, GRANULE);
    uint32_t tid = type_id;
    if (tid == 0) {
        uint64_t entry =
            size_type_cache[(total >> 4) & (SIZE_TYPE_CACHE - 1)].load(std::memory_order_relaxed);
        if (static_cast<uint32_t>(entry >> 32) != total)
            return nullptr;
        tid = static_cast<uint32_t>(entry);
    } else {
        uint32_t known = types[tid].size;
        if (known > total)
            total = known;
    }
    if (total > LARGE_THRESHOLD)
        return nullptr;
    void* p = nullptr;
    if (!try_alloc(m, total, tid, &p))
        return nullptr;
    return p;
}

void* Heap::allocate(uint32_t payload, uint32_t type_id) {
    if (!initialized.load(std::memory_order_relaxed))
        init();

    if (real_mode && generational) {
        if (remembered_overflow.load(std::memory_order_acquire) ||
            nursery_bytes >= nursery_threshold || large_since_gc >= large_gc_threshold)
            collect_minor();
    } else if (bytes_since_gc.load(std::memory_order_relaxed) >=
               gc_threshold.load(std::memory_order_relaxed)) {
        collect();
    }

    if (stress_n) {
        if (++stress_counter >= stress_n) {
            stress_counter = 0;
            collect();
        }
    }

    uint32_t total;
    if (type_id == 0) {
        total = align_up(HEADER_SIZE + payload, GRANULE);
        type_id = type_for_size(total);
    } else {
        total = types[type_id].size;
        if (total < align_up(HEADER_SIZE + payload, GRANULE))
            total = align_up(HEADER_SIZE + payload, GRANULE);
    }

    if (total > LARGE_THRESHOLD) {
        void* p = allocate_large(total, type_id);
        if (!p) {
            collect();
            p = allocate_large(total, type_id);
        }
        return p;
    }

    Mutator* m = current();
    void* p = allocate_ordinary(total, type_id, m);
    if (!p) {
        collect();
        p = allocate_ordinary(total, type_id, m);
    }
    if (!p) {
        report("out of heap after collection");
        std::abort();
    }
    return p;
}

void Heap::scan_fields_only(void* obj, MarkWorkerCtx& ctx) {
    if (!obj)
        return;
    bool large_object = is_large_object(obj);
    if (!in_heap(obj) && !large_object)
        return;
    if (reinterpret_cast<uintptr_t>(obj) & (GRANULE - 1))
        return;
    Header* h = reinterpret_cast<Header*>(obj);
    if (h->type_id >= ntypes)
        return;
    uint8_t header_flags = AtomicRef<uint8_t>(h->flags).load(std::memory_order_acquire);
    const TypeDesc& td = types[h->type_id];
    if (td.pointer_count && td.pointer_offsets) {
        for (uint32_t i = 0; i < td.pointer_count; i++) {
            uint32_t off = td.pointer_offsets[i];
            void* child = nullptr;
            std::memcpy(&child, static_cast<uint8_t*>(obj) + off, sizeof(child));
            if (child && !ctx.work->push(child)) {
                report("mark work queue exhausted");
                std::abort();
            }
        }
    }
    if (header_flags & LIST_PTR) {
        // `aux` is the element stride in bytes.  Slots between the logical
        // length and the capacity are uninitialized, so never trace them.
        uint32_t total = td.size;
        uint32_t limit = total;
        if (h->aux != 0) {
            uint32_t length = *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(obj) + 8);
            uint64_t span = 16ull + static_cast<uint64_t>(length) * h->aux;
            if (span < limit)
                limit = static_cast<uint32_t>(span);
        }
        for (uint32_t off = 16; off + 8 <= limit; off += 8) {
            void* child = nullptr;
            std::memcpy(&child, static_cast<uint8_t*>(obj) + off, sizeof(child));
            if (child && !ctx.work->push(child)) {
                report("mark work queue exhausted");
                std::abort();
            }
        }
    }
}

void Heap::scan_object(void* obj, MarkWorkerCtx& ctx) {
    if (!obj)
        return;
    bool large_object = is_large_object(obj);
    if (!in_heap(obj) && !large_object)
        return;
    if (reinterpret_cast<uintptr_t>(obj) & (GRANULE - 1))
        return;

    Header* h = reinterpret_cast<Header*>(obj);
    uint8_t previous = h->mark;
    if (previous == epoch)
        return;
    AtomicRef<uint8_t> mark(h->mark);
    uint8_t expected = previous;
    if (!mark.compare_exchange_strong(expected, epoch, std::memory_order_acq_rel,
                                      std::memory_order_acquire))
        return;

    if (h->type_id >= ntypes)
        return;
    uint8_t header_flags = AtomicRef<uint8_t>(h->flags).load(std::memory_order_acquire);
    // A full mark refreshes the remembered bit; dead objects that survive in
    // partially live lines keep a stale bit which is harmless.
    if (real_mode && generational)
        AtomicRef<uint8_t>(h->flags).fetch_and(static_cast<uint8_t>(~REMEMBERED),
                                               std::memory_order_acq_rel);
    // Everything marked here lives in an old block after the sweep.
    if (real_mode && generational)
        AtomicRef<uint8_t>(h->flags).fetch_or(OLD, std::memory_order_relaxed);
    if (!(header_flags & LARGE) && !large_object) {
        uint32_t b = block_index(obj);
        uint8_t* block = base + static_cast<size_t>(b) * BLOCK_SIZE;
        uint32_t first = static_cast<uint32_t>(static_cast<uint8_t*>(obj) - block) / LINE_SIZE;
        uint32_t total = types[h->type_id].size;
        if (total == 0)
            return;
        uint32_t last =
            static_cast<uint32_t>((static_cast<uint8_t*>(obj) + total - 1) - block) / LINE_SIZE;
        uint32_t base_line = b * LINES_PER_BLOCK;
        for (uint32_t line = first; line <= last; line++)
            AtomicRef<uint8_t>(line_marks[base_line + line])
                .store(epoch, std::memory_order_relaxed);
    }
    scan_fields_only(obj, ctx);
}

void Heap::scan_object_young(void* obj, MarkWorkerCtx& ctx) {
    if (!obj)
        return;
    if (is_large_object(obj))
        return;
    if (!in_heap(obj))
        return;
    if (reinterpret_cast<uintptr_t>(obj) & (GRANULE - 1))
        return;
    uint32_t b = block_index(obj);
    if (b >= fresh_next || meta[b].generation != 0)
        return;
    Header* h = reinterpret_cast<Header*>(obj);
    if (h->mark == epoch)
        return;
    AtomicRef<uint8_t> mark(h->mark);
    uint8_t expected = h->mark;
    if (!mark.compare_exchange_strong(expected, epoch, std::memory_order_acq_rel,
                                      std::memory_order_acquire))
        return;
    if (h->type_id >= ntypes)
        return;
    if (real_mode && generational)
        AtomicRef<uint8_t>(h->flags).fetch_or(OLD, std::memory_order_relaxed);
    uint32_t total = types[h->type_id].size;
    if (total == 0)
        return;
    uint8_t* block = base + static_cast<size_t>(b) * BLOCK_SIZE;
    uint32_t first = static_cast<uint32_t>(static_cast<uint8_t*>(obj) - block) / LINE_SIZE;
    uint32_t last =
        static_cast<uint32_t>((static_cast<uint8_t*>(obj) + total - 1) - block) / LINE_SIZE;
    uint32_t base_line = b * LINES_PER_BLOCK;
    for (uint32_t line = first; line <= last; line++)
        AtomicRef<uint8_t>(line_marks[base_line + line]).store(epoch, std::memory_order_relaxed);
    scan_fields_only(obj, ctx);
}

void Heap::mark_worker(MarkWorkerCtx& ctx) {
    for (;;) {
        void* obj = nullptr;
        bool got = ctx.work->pop(obj);
        if (!got) {
            for (uint32_t i = 1; i < ctx.count; i++) {
                MarkWork& victim = ctx.all[(ctx.index + i) % ctx.count];
                if (victim.steal(obj)) {
                    got = true;
                    break;
                }
            }
        }
        if (got) {
            ctx.busy->fetch_add(1, std::memory_order_acq_rel);
            if (ctx.minor)
                scan_object_young(obj, ctx);
            else
                scan_object(obj, ctx);
            ctx.busy->fetch_sub(1, std::memory_order_acq_rel);
            continue;
        }
        if (ctx.busy->load(std::memory_order_acquire) == 0)
            break;
        os_yield();
    }
}

void Heap::mark_worker_entry(void* arg) {
    MarkWorkerCtx* ctx = static_cast<MarkWorkerCtx*>(arg);
    ctx->heap->mark_worker(*ctx);
}

void Heap::parallel_mark(bool minor) {
    uint32_t count = workers;
    if (count < 1)
        count = 1;
    if (count > MAX_WORKERS)
        count = MAX_WORKERS;
    // Spawning threads costs more than it saves for small heaps.
    if (fresh_next < 1024 || minor)
        count = 1;

    MarkWork works[MAX_WORKERS];
    MarkWorkerCtx contexts[MAX_WORKERS];
    std::atomic<uint32_t> busy{0};
    const uint32_t chunk = MARK_STACK / count;
    for (uint32_t i = 0; i < count; i++) {
        works[i].items = g_mark_items + i * chunk;
        works[i].capacity = chunk;
        works[i].top = 0;
        works[i].bottom = 0;
        contexts[i].heap = this;
        contexts[i].work = &works[i];
        contexts[i].all = works;
        contexts[i].count = count;
        contexts[i].index = i;
        contexts[i].busy = &busy;
        contexts[i].minor = minor;
    }

    uint32_t seed_index = 0;
    auto seed = [&](void* obj) {
        if (!obj)
            return;
        if (minor)
            scan_object_young(obj, contexts[seed_index]);
        else
            scan_object(obj, contexts[seed_index]);
        seed_index = (seed_index + 1) % count;
    };

    spin_lock(mutator_lock);
    for (uint32_t mi = 0; mi < nmutators; mi++) {
        Mutator* m = mutators[mi];
        for (HazeRootFrame* f = m->root_frame; f; f = f->previous) {
            if (!f->descriptor || !f->slots)
                continue;
            const RootMap* map = reinterpret_cast<const RootMap*>(f->descriptor);
            for (uint32_t i = 0; i < map->count; i++)
                seed(f->slots[i]);
        }
    }
    spin_unlock(mutator_lock);

    spin_lock(root_lock);
    for (uint32_t i = 0; i < nroots; i++)
        if (global_roots[i])
            seed(*global_roots[i]);
    spin_unlock(root_lock);

    spin_lock(pinned_lock);
    for (uint32_t i = 0; i < npinned; i++)
        seed(pinned[i]);
    spin_unlock(pinned_lock);

    if (minor) {
        // Mutable old objects are the roots of the remembered set: scan their
        // fields, but do not trace through the old object itself.
        uint32_t n = remembered_count.load(std::memory_order_acquire);
        if (n > REMEMBER_CAP)
            n = REMEMBER_CAP;
        for (uint32_t i = 0; i < n; i++) {
            void* obj = remembered[i];
            if (obj)
                scan_fields_only(obj, contexts[seed_index]);
        }
    }

    if (count == 1) {
        mark_worker(contexts[0]);
        works[0].release();
        return;
    }

    if (real_mode && pool.ready && count == workers) {
        pool_run(&Heap::pool_mark_task, contexts);
        for (uint32_t i = 0; i < count; i++)
            works[i].release();
        return;
    }

    ThreadStart starts[MAX_WORKERS];
    OsThread threads[MAX_WORKERS];
    bool started[MAX_WORKERS] = {};
    for (uint32_t i = 1; i < count; i++) {
        starts[i].fn = &Heap::mark_worker_entry;
        starts[i].arg = &contexts[i];
        started[i] = os_thread_start(threads[i], &starts[i]);
    }

    mark_worker(contexts[0]);

    for (uint32_t i = 1; i < count; i++)
        if (started[i])
            os_thread_join(threads[i]);
    // A worker that failed to start may still own seeded work.  Drain those
    // queues on this thread so no reachable object is skipped by marking.
    for (uint32_t i = 1; i < count; i++)
        if (!started[i])
            mark_worker(contexts[i]);
    for (uint32_t i = 0; i < count; i++)
        works[i].release();
}

static uint32_t count_live_lines(const uint8_t* marks, uint8_t epoch) {
    uint32_t live = 0;
    uint32_t i = 0;
    const uint64_t target = 0x0101010101010101ull * epoch;
    for (; i + 8 <= LINES_PER_BLOCK; i += 8) {
        uint64_t word = 0;
        std::memcpy(&word, marks + i, sizeof(word));
        // Count the bytes of `word` that equal `epoch`.  `equal` marks every
        // matching byte with its high bit set; there are no inter-byte carries
        // because (x & 0x7f) + 0x7f never overflows a byte.
        uint64_t x = word ^ target;
        uint64_t equal =
            ~(((x & ~0x8080808080808080ull) + 0x7f7f7f7f7f7f7f7full) | x | 0x7f7f7f7f7f7f7f7full);
#if defined(__GNUC__) || defined(__clang__)
        live += static_cast<uint32_t>(__builtin_popcountll(equal));
#else
        while (equal) {
            live += static_cast<uint32_t>(equal & 1);
            equal >>= 1;
        }
#endif
    }
    for (; i < LINES_PER_BLOCK; i++)
        if (marks[i] == epoch)
            live++;
    return live;
}

void Heap::sweep_block(uint32_t b, std::atomic<uint64_t>& live_total) {
    uint8_t state = meta[b].state;
    if (state == static_cast<uint8_t>(BlockState::FREE) ||
        state == static_cast<uint8_t>(BlockState::LOS_RESERVED))
        return;

    uint32_t base_line = b * LINES_PER_BLOCK;
    uint32_t live = count_live_lines(line_marks + base_line, epoch);
    live_total.fetch_add(live, std::memory_order_relaxed);
    if (real_mode && live != 0)
        meta[b].generation = 1;

    if (live == 0) {
        if (poison) {
            uint8_t* block = base + static_cast<size_t>(b) * BLOCK_SIZE;
            std::memset(block, 0xDD, BLOCK_SIZE);
        }
        push_free(b);
    } else if (live == LINES_PER_BLOCK) {
        meta[b].state = static_cast<uint8_t>(BlockState::FULL);
        meta[b].marked_lines = LINES_PER_BLOCK;
        meta[b].holes = 0;
    } else {
        uint32_t holes = 0;
        bool in_hole = false;
        for (uint32_t i = 0; i < LINES_PER_BLOCK; i++) {
            bool dead = line_marks[base_line + i] != epoch;
            if (dead && !in_hole) {
                holes++;
                in_hole = true;
            } else if (!dead) {
                in_hole = false;
            }
        }
        meta[b].marked_lines = static_cast<uint16_t>(live);
        meta[b].holes = static_cast<uint16_t>(holes);
        push_recyclable(b);
    }
}

void Heap::sweep_worker(SweepCtx& ctx) {
    for (;;) {
        uint32_t b = ctx.next->fetch_add(1, std::memory_order_relaxed);
        if (b >= ctx.limit)
            break;
        sweep_block(b, *ctx.live_total);
    }
}

void Heap::sweep_worker_entry(void* arg) {
    SweepCtx* ctx = static_cast<SweepCtx*>(arg);
    ctx->heap->sweep_worker(*ctx);
}

void Heap::parallel_sweep() {
    uint32_t count = workers;
    if (count < 1)
        count = 1;
    if (count > MAX_WORKERS)
        count = MAX_WORKERS;
    if (fresh_next < 1024)
        count = 1;

    std::atomic<uint32_t> next{0};
    std::atomic<uint64_t> live_total{0};
    uint32_t limit = fresh_next;
    SweepCtx contexts[MAX_WORKERS];
    for (uint32_t i = 0; i < count; i++) {
        contexts[i].heap = this;
        contexts[i].next = &next;
        contexts[i].live_total = &live_total;
        contexts[i].limit = limit;
    }

    if (real_mode && pool.ready && count == workers && count > 1) {
        pool_run(&Heap::pool_sweep_task, contexts);
    } else {
        ThreadStart starts[MAX_WORKERS];
        OsThread threads[MAX_WORKERS];
        bool started[MAX_WORKERS] = {};
        for (uint32_t i = 1; i < count; i++) {
            starts[i].fn = &Heap::sweep_worker_entry;
            starts[i].arg = &contexts[i];
            started[i] = os_thread_start(threads[i], &starts[i]);
        }

        sweep_worker(contexts[0]);

        for (uint32_t i = 1; i < count; i++)
            if (started[i])
                os_thread_join(threads[i]);
    }

    uint64_t large_live = 0;
    for (uint32_t i = 0; i < nlarge;) {
        Header* h = static_cast<Header*>(large[i].base);
        if (h->mark != epoch) {
            uint8_t* p = static_cast<uint8_t*>(large[i].base);
            if (real_mode && los_base && p >= los_base && p < los_end) {
                uint32_t cls = los_class_for(static_cast<uint32_t>(large[i].size));
                *reinterpret_cast<void**>(p) = los_free[cls];
                los_free[cls] = p;
            } else {
                os_free(large[i].base, large[i].size);
            }
            large[i] = large[--nlarge];
        } else {
            large_live += large[i].size;
            i++;
        }
    }

    live_lines_last = live_total.load(std::memory_order_relaxed);
    live_large_last = large_live;
}

// Opportunistic evacuation is implemented below.  The selection is driven by
// per-block live-line statistics from the preceding full collection.
void Heap::collect_candidates() {
    nevac_candidates = 0;
    if (!real_mode || !evac_enabled)
        return;
    for (uint32_t b = 0; b < fresh_next && nevac_candidates < MAX_EVAC_CANDIDATES; b++) {
        if (meta[b].state != static_cast<uint8_t>(BlockState::RECYCLABLE))
            continue;
        if (meta[b].generation == 0)
            continue;
        if (meta[b].marked_lines == 0 || meta[b].marked_lines > LINES_PER_BLOCK / 4)
            continue;
        evac_candidates[nevac_candidates++] = b;
    }
}

void Heap::choose_evac_set() {
    evac_active = false;
    if (!evac_enabled || nevac_candidates == 0)
        return;
    // Evacuation only pays off once the heap is large enough for partial-line
    // waste to matter.  Small heaps are fully covered by line recycling.
    if (fresh_next < 1024 || nfree < 16)
        return;
    uint32_t capacity_lines = nfree * (LINES_PER_BLOCK / 2);
    if (capacity_lines == 0)
        return;
    uint32_t chosen = 0;
    uint64_t need = 0;
    spin_lock(pinned_lock);
    for (uint32_t i = 0; i < nevac_candidates && chosen < MAX_EVAC_BLOCKS; i++) {
        uint32_t b = evac_candidates[i];
        if (meta[b].state != static_cast<uint8_t>(BlockState::RECYCLABLE))
            continue;
        bool pinned_block = false;
        for (uint32_t p = 0; p < npinned; p++) {
            if (in_heap(pinned[p]) && block_index(pinned[p]) == b) {
                pinned_block = true;
                break;
            }
        }
        if (pinned_block)
            continue;
        uint64_t live = meta[b].marked_lines;
        if (need + live > capacity_lines)
            break;
        need += live;
        meta[b].state = static_cast<uint8_t>(BlockState::EVAC_SOURCE);
        chosen++;
    }
    spin_unlock(pinned_lock);
    evac_active = chosen > 0;
    evac_cursor = evac_limit = nullptr;
    evac_block = NO_BLOCK;
}

void* Heap::evac_alloc(uint32_t total) {
    for (;;) {
        if (evac_cursor && static_cast<size_t>(evac_limit - evac_cursor) >= total) {
            void* p = evac_cursor;
            evac_cursor += align_up(total, GRANULE);
            return p;
        }
        // Retire the current target block.
        if (evac_block != NO_BLOCK) {
            meta[evac_block].state = static_cast<uint8_t>(BlockState::FULL);
            evac_block = NO_BLOCK;
        }
        spin_lock(block_lock);
        uint32_t b = NO_BLOCK;
        bool from_free = false;
        bool fresh = false;
        if (free_head != NO_BLOCK) {
            b = free_head;
            free_head = meta[b].next;
            meta[b].next = NO_BLOCK;
            from_free = true;
            if (nfree)
                nfree--;
        } else if (fresh_next < nblocks) {
            b = fresh_next++;
            from_free = true;
            fresh = true;
        }
        if (b == NO_BLOCK) {
            spin_unlock(block_lock);
            return nullptr;
        }
        meta[b].state = static_cast<uint8_t>(BlockState::EVAC_TARGET);
        meta[b].generation = 1;
        meta[b].marked_lines = 0;
        meta[b].holes = 0;
        spin_unlock(block_lock);
        uint8_t* block = base + static_cast<size_t>(b) * BLOCK_SIZE;
        if (from_free && !fresh) {
            std::memset(line_marks + static_cast<size_t>(b) * LINES_PER_BLOCK, 0, LINES_PER_BLOCK);
            std::memset(block, 0, BLOCK_SIZE);
        } else {
            std::memset(line_marks + static_cast<size_t>(b) * LINES_PER_BLOCK, 0, LINES_PER_BLOCK);
        }
        evac_block = b;
        evac_cursor = block;
        evac_limit = block + BLOCK_SIZE;
    }
}

void* Heap::resolve_forward(void* obj) {
    if (!obj)
        return nullptr;
    if (!in_heap(obj) && !is_large_object(obj))
        return obj;
    if (reinterpret_cast<uintptr_t>(obj) & (GRANULE - 1))
        return obj;
    Header* h = static_cast<Header*>(obj);
    for (;;) {
        uint8_t flags = AtomicRef<uint8_t>(h->flags).load(std::memory_order_acquire);
        if (flags & FORWARDED) {
            void* dest = nullptr;
            std::memcpy(&dest, reinterpret_cast<uint8_t*>(obj) + 8, sizeof(dest));
            return dest;
        }
        if (!(flags & BUSY))
            return obj;
        os_yield();
    }
}

void* Heap::evacuate_object(void* obj) {
    Header* h = static_cast<Header*>(obj);
    uint8_t flags = AtomicRef<uint8_t>(h->flags).load(std::memory_order_acquire);
    if (flags & PINNED)
        return obj;
    uint32_t type_id = h->type_id;
    if (type_id >= ntypes)
        return obj;
    uint32_t total = types[type_id].size;
    if (total == 0 || total > BLOCK_SIZE)
        return obj;
    uint8_t expected = flags;
    if (!AtomicRef<uint8_t>(h->flags).compare_exchange_strong(
            expected, static_cast<uint8_t>(flags | BUSY), std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        return resolve_forward(obj);
    }
    void* dest = evac_alloc(total);
    if (!dest) {
        // No target space: fall back to marking in place.
        AtomicRef<uint8_t>(h->flags).store(flags, std::memory_order_release);
        return obj;
    }
    std::memcpy(dest, obj, total);
    Header* dh = static_cast<Header*>(dest);
    dh->flags = static_cast<uint8_t>(flags & ~(BUSY | FORWARDED));
    uint32_t b = block_index(dest);
    uint8_t* block = base + static_cast<size_t>(b) * BLOCK_SIZE;
    uint32_t first = static_cast<uint32_t>(static_cast<uint8_t*>(dest) - block) / LINE_SIZE;
    uint32_t last =
        static_cast<uint32_t>((static_cast<uint8_t*>(dest) + total - 1) - block) / LINE_SIZE;
    uint32_t base_line = b * LINES_PER_BLOCK;
    for (uint32_t line = first; line <= last; line++)
        line_marks[base_line + line] = epoch;
    std::memcpy(reinterpret_cast<uint8_t*>(obj) + 8, &dest, sizeof(dest));
    AtomicRef<uint8_t>(h->flags).store(static_cast<uint8_t>(flags | FORWARDED),
                                       std::memory_order_release);
    return dest;
}

void* Heap::mark_or_evacuate(void* obj) {
    if (!obj)
        return nullptr;
    bool large_object = is_large_object(obj);
    if (!in_heap(obj) && !large_object)
        return obj;
    if (reinterpret_cast<uintptr_t>(obj) & (GRANULE - 1))
        return obj;
    Header* h = static_cast<Header*>(obj);
    uint8_t flags = AtomicRef<uint8_t>(h->flags).load(std::memory_order_acquire);
    if (flags & (FORWARDED | BUSY))
        return resolve_forward(obj);
    if (in_heap(obj) && !large_object) {
        uint32_t b = block_index(obj);
        if (meta[b].state == static_cast<uint8_t>(BlockState::EVAC_SOURCE) && !(flags & PINNED))
            return evacuate_object(obj);
    }
    return obj;
}

void Heap::evacuate_mark() {
    // Sequential mark+evacuate.  It is only used when a full collection has
    // selected fragmented source blocks; the common full collection still
    // uses the parallel in-place marker.
    MarkWork work;
    work.items = g_mark_items;
    work.capacity = MARK_STACK;
    MarkWorkerCtx ctx;
    ctx.heap = this;
    ctx.work = &work;
    ctx.all = &work;
    ctx.count = 1;
    ctx.index = 0;
    ctx.busy = nullptr;
    ctx.minor = false;
    auto visit = [&](void*& slot) {
        void* child = slot;
        if (!child)
            return;
        void* resolved = mark_or_evacuate(child);
        slot = resolved;
        if (resolved && resolved != child) {
            // The new copy still needs to be traced below.
        }
        if (resolved && !work.push(resolved)) {
            report("mark work queue exhausted");
            std::abort();
        }
    };
    spin_lock(mutator_lock);
    for (uint32_t mi = 0; mi < nmutators; mi++) {
        Mutator* m = mutators[mi];
        for (HazeRootFrame* f = m->root_frame; f; f = f->previous) {
            if (!f->descriptor || !f->slots)
                continue;
            const RootMap* map = reinterpret_cast<const RootMap*>(f->descriptor);
            for (uint32_t i = 0; i < map->count; i++)
                visit(f->slots[i]);
        }
    }
    spin_unlock(mutator_lock);
    spin_lock(root_lock);
    for (uint32_t i = 0; i < nroots; i++)
        if (global_roots[i])
            visit(*global_roots[i]);
    spin_unlock(root_lock);
    spin_lock(pinned_lock);
    for (uint32_t i = 0; i < npinned; i++)
        visit(pinned[i]);
    spin_unlock(pinned_lock);

    for (;;) {
        void* obj = nullptr;
        if (!work.pop(obj))
            break;
        bool large_object = is_large_object(obj);
        if (!in_heap(obj) && !large_object)
            continue;
        Header* h = static_cast<Header*>(obj);
        uint8_t flags = AtomicRef<uint8_t>(h->flags).load(std::memory_order_acquire);
        if (flags & (FORWARDED | BUSY)) {
            void* resolved = resolve_forward(obj);
            if (resolved != obj && resolved && !work.push(resolved)) {
                report("mark work queue exhausted");
                std::abort();
            }
            continue;
        }
        if (h->mark == epoch)
            continue;
        h->mark = epoch;
        if (h->type_id >= ntypes)
            continue;
        uint32_t total = types[h->type_id].size;
        if (!(flags & LARGE) && !large_object && total != 0) {
            uint32_t b = block_index(obj);
            uint8_t* block = base + static_cast<size_t>(b) * BLOCK_SIZE;
            uint32_t first = static_cast<uint32_t>(static_cast<uint8_t*>(obj) - block) / LINE_SIZE;
            uint32_t last =
                static_cast<uint32_t>((static_cast<uint8_t*>(obj) + total - 1) - block) / LINE_SIZE;
            for (uint32_t line = first; line <= last; line++)
                line_marks[b * LINES_PER_BLOCK + line] = epoch;
        }
        const TypeDesc& td = types[h->type_id];
        if (td.pointer_count && td.pointer_offsets) {
            for (uint32_t i = 0; i < td.pointer_count; i++) {
                void** slot =
                    reinterpret_cast<void**>(static_cast<uint8_t*>(obj) + td.pointer_offsets[i]);
                void* child = *slot;
                void* resolved = mark_or_evacuate(child);
                *slot = resolved;
                if (resolved && !work.push(resolved)) {
                    report("mark work queue exhausted");
                    std::abort();
                }
            }
        }
        if (flags & LIST_PTR) {
            for (uint32_t off = 16; off + 8 <= td.size; off += 8) {
                void** slot = reinterpret_cast<void**>(static_cast<uint8_t*>(obj) + off);
                void* child = *slot;
                void* resolved = mark_or_evacuate(child);
                *slot = resolved;
                if (resolved && !work.push(resolved)) {
                    report("mark work queue exhausted");
                    std::abort();
                }
            }
        }
    }
    work.release();
    // Retire the final target block.
    if (evac_block != NO_BLOCK) {
        meta[evac_block].state = static_cast<uint8_t>(BlockState::FULL);
        evac_block = NO_BLOCK;
    }
}

void Heap::reset_mutator(Mutator* m) {
    m->cursor = nullptr;
    m->limit = nullptr;
    m->ocursor = nullptr;
    m->olimit = nullptr;
    m->block_base = nullptr;
    m->line_base = nullptr;
    m->current_block = NO_BLOCK;
    m->overflow_block = NO_BLOCK;
}

void Heap::minor_sweep() {
    uint64_t promoted = 0;
    for (uint32_t b = 0; b < fresh_next; b++) {
        uint8_t state = meta[b].state;
        if (state == static_cast<uint8_t>(BlockState::FREE) ||
            state == static_cast<uint8_t>(BlockState::LOS_RESERVED))
            continue;
        if (meta[b].generation != 0)
            continue;
        uint32_t base_line = b * LINES_PER_BLOCK;
        uint32_t live = count_live_lines(line_marks + base_line, epoch);
        if (live == 0) {
            if (poison) {
                uint8_t* block = base + static_cast<size_t>(b) * BLOCK_SIZE;
                std::memset(block, 0xDD, BLOCK_SIZE);
            }
            push_free(b);
            continue;
        }
        meta[b].generation = 1;
        promoted += live;
        if (live == LINES_PER_BLOCK) {
            meta[b].state = static_cast<uint8_t>(BlockState::FULL);
            meta[b].marked_lines = LINES_PER_BLOCK;
            meta[b].holes = 0;
        } else {
            uint32_t holes = 0;
            bool in_hole = false;
            for (uint32_t i = 0; i < LINES_PER_BLOCK; i++) {
                bool dead = line_marks[base_line + i] != epoch;
                if (dead && !in_hole) {
                    holes++;
                    in_hole = true;
                } else if (!dead) {
                    in_hole = false;
                }
            }
            meta[b].marked_lines = static_cast<uint16_t>(live);
            meta[b].holes = static_cast<uint16_t>(holes);
            push_recyclable(b);
        }
    }
    live_lines_last = promoted;
    old_live_bytes += promoted * LINE_SIZE;
}

void Heap::minor_collect_locked() {
    if (remembered_overflow.load(std::memory_order_acquire)) {
        // The remembered set did not fit; a full trace is the safe fallback.
        collect_locked();
        return;
    }
    if (verify_mode)
        verify(false);
    minor_collections++;

    // Nursery lines are re-derived from reachability during a minor GC.
    for (uint32_t b = 0; b < fresh_next; b++) {
        uint8_t state = meta[b].state;
        if (state == static_cast<uint8_t>(BlockState::FREE) ||
            state == static_cast<uint8_t>(BlockState::LOS_RESERVED))
            continue;
        if (meta[b].generation == 0)
            std::memset(line_marks + static_cast<size_t>(b) * LINES_PER_BLOCK, 0, LINES_PER_BLOCK);
    }

    spin_lock(mutator_lock);
    for (uint32_t i = 0; i < nmutators; i++)
        reset_mutator(mutators[i]);
    spin_unlock(mutator_lock);

    parallel_mark(true);
    clear_remembered();
    minor_sweep();

    nursery_bytes = 0;
    large_since_gc = 0;
    bytes_since_gc.store(0, std::memory_order_relaxed);
    minors_since_full++;
    gc_requested.store(false, std::memory_order_release);

    if (log)
        report("minor #%llu epoch=%u promoted_lines=%llu old_bytes=%llu free=%u",
               static_cast<unsigned long long>(minor_collections), epoch,
               static_cast<unsigned long long>(live_lines_last),
               static_cast<unsigned long long>(old_live_bytes), nfree);
}

void Heap::collect_locked() {
    if (verify_mode)
        verify(false);

    collections++;

    if (epoch == 255) {
        // Only blocks that have ever been handed out can carry marks.
        std::memset(line_marks, 0, static_cast<size_t>(fresh_next) * LINES_PER_BLOCK);
        epoch = 1;
    } else {
        epoch++;
    }
    haze_epoch = epoch;

    for (uint32_t i = 0; i < nlarge; i++) {
        Header* h = static_cast<Header*>(large[i].base);
        h->mark = 0;
    }

    spin_lock(mutator_lock);
    for (uint32_t i = 0; i < nmutators; i++)
        reset_mutator(mutators[i]);
    spin_unlock(mutator_lock);

    spin_lock(block_lock);
    recyclable_head = NO_BLOCK;
    spin_unlock(block_lock);

    if (evac_enabled)
        choose_evac_set();
    if (evac_active)
        evacuate_mark();
    else
        parallel_mark();
    // Clear remembered bits before sweeping: freed large objects reuse their
    // header word for the free-list link, so no later header write is legal.
    if (real_mode && generational)
        clear_remembered();
    parallel_sweep();

    bytes_since_gc.store(0, std::memory_order_relaxed);
    nursery_bytes = 0;
    large_since_gc = 0;
    minors_since_full = 0;
    if (real_mode && generational)
        old_live_bytes = live_lines_last * LINE_SIZE + live_large_last;
    if (evac_enabled)
        collect_candidates();
    {
        uint64_t live_bytes = live_lines_last * LINE_SIZE + live_large_last;
        uint64_t next = live_bytes + live_bytes / 2;
        if (next < min_gc_threshold)
            next = min_gc_threshold;
        gc_threshold.store(next, std::memory_order_relaxed);
    }

    gc_requested.store(false, std::memory_order_release);

    if (verify_mode)
        verify(true);

    if (log)
        report("gc #%llu epoch=%u live_lines=%llu live_large=%llu large=%u free_head=%u",
               static_cast<unsigned long long>(collections), epoch,
               static_cast<unsigned long long>(live_lines_last),
               static_cast<unsigned long long>(live_large_last), nlarge, free_head);
}

void Heap::collect(bool minor) {
    if (!init())
        return;

    Mutator* self = current();
    while (collector_lock.test_and_set(std::memory_order_acquire)) {
        if (safepoint_request.load(std::memory_order_acquire)) {
            enter_safepoint();
            leave_safepoint();
        }
        os_yield();
    }

    safepoint_request.store(1, std::memory_order_release);
    haze_gc_pending.store(1, std::memory_order_release);
    enter_safepoint();

    for (;;) {
        spin_lock(mutator_lock);
        uint32_t need = 0;
        for (uint32_t i = 0; i < nmutators; i++)
            if (!(AtomicRef<uint32_t>(mutators[i]->flags).load(std::memory_order_acquire) &
                  IN_NATIVE))
                need++;
        spin_unlock(mutator_lock);
        if (safepoint_arrived.load(std::memory_order_acquire) >= need)
            break;
        os_yield();
    }

    if (minor && minors_since_full < FULL_GC_AFTER_MINORS &&
        !remembered_overflow.load(std::memory_order_acquire))
        minor_collect_locked();
    else
        collect_locked();

    safepoint_request.store(0, std::memory_order_release);
    if (!gc_requested.load(std::memory_order_acquire))
        haze_gc_pending.store(0, std::memory_order_release);
    if (self && self->safepoint_state)
        leave_safepoint();
    collector_lock.clear(std::memory_order_release);
}

void Heap::collect_minor() {
    if (!real_mode || !generational) {
        collect(false);
        return;
    }
    // Dead large objects are only found by a full trace.
    collect(large_since_gc < large_gc_threshold);
}

void Heap::verify(bool after) {
    if (!initialized)
        return;

    auto fail = [](const char* what) {
        std::fprintf(stderr, "hazert: heap verification failed: %s\n", what);
        std::abort();
    };

    spin_lock(mutator_lock);
    for (uint32_t mi = 0; mi < nmutators; mi++) {
        Mutator* m = mutators[mi];
        for (HazeRootFrame* f = m->root_frame; f; f = f->previous) {
            if (!f->descriptor || !f->slots)
                fail("root frame has no descriptor or slots");
            const RootMap* map = reinterpret_cast<const RootMap*>(f->descriptor);
            for (uint32_t i = 0; i < map->count; i++) {
                void* p = f->slots[i];
                if (!p)
                    continue;
                // `ptr` locals are rooted so that heap pointers returned by
                // allocation intrinsics stay alive, but the same locals may
                // also hold raw C pointers (FILE*, interior data pointers,
                // ...).  Mirror scan_object and ignore values that cannot be
                // object starts instead of rejecting them.
                if (!in_heap(p) && !is_large_object(p))
                    continue;
                if (reinterpret_cast<uintptr_t>(p) & (GRANULE - 1))
                    continue;
                Header* h = static_cast<Header*>(p);
                if (h->type_id == 0)
                    continue;
                if (after && h->mark != epoch)
                    fail("live root was not marked");
            }
        }
    }
    spin_unlock(mutator_lock);

    spin_lock(root_lock);
    for (uint32_t i = 0; i < nroots; i++) {
        if (!global_roots[i] || !*global_roots[i])
            continue;
        void* p = *global_roots[i];
        if (!in_heap(p) && !is_large_object(p))
            fail("global root points outside the heap");
    }
    spin_unlock(root_lock);

    for (uint32_t i = 0; i < nlarge; i++)
        if (reinterpret_cast<uintptr_t>(large[i].base) & (GRANULE - 1))
            fail("large object is not granule aligned");

    for (uint32_t b = 0; b < fresh_next; b++) {
        uint8_t state = meta[b].state;
        if (state > static_cast<uint8_t>(BlockState::LOS_RESERVED))
            fail("invalid block state");
        if (state != static_cast<uint8_t>(BlockState::FREE) &&
            state != static_cast<uint8_t>(BlockState::LOS_RESERVED) && after &&
            meta[b].marked_lines == 0 && meta[b].holes == LINES_PER_BLOCK)
            fail("allocated block has no marked lines");
    }
}

void Heap::report(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}

volatile sig_atomic_t g_handling_fatal_signal = 0;

const char* fatal_signal_name(int sig) {
    switch (sig) {
#if defined(SIGSEGV)
    case SIGSEGV:
        return "segmentation fault (SIGSEGV)";
#endif
#if defined(SIGBUS)
    case SIGBUS:
        return "bus error (SIGBUS)";
#endif
#if defined(SIGFPE)
    case SIGFPE:
        return "floating point exception (SIGFPE)";
#endif
#if defined(SIGILL)
    case SIGILL:
        return "illegal instruction (SIGILL)";
#endif
#if defined(SIGTRAP)
    case SIGTRAP:
        return "trace/breakpoint trap (SIGTRAP)";
#endif
#if defined(SIGABRT)
    case SIGABRT:
        return "aborted (SIGABRT)";
#endif
#if defined(SIGSYS)
    case SIGSYS:
        return "bad system call (SIGSYS)";
#endif
#if defined(SIGXCPU)
    case SIGXCPU:
        return "CPU time limit exceeded (SIGXCPU)";
#endif
#if defined(SIGXFSZ)
    case SIGXFSZ:
        return "file size limit exceeded (SIGXFSZ)";
#endif
    default:
        return "fatal signal";
    }
}

void write_fatal_signal_message(const char* name) {
#if defined(_WIN32)
    std::fprintf(stderr, "haze: fatal signal: %s\n", name);
    std::fflush(stderr);
#else
    const char prefix[] = "haze: fatal signal: ";
    size_t name_len = 0;
    while (name[name_len])
        name_len++;
    ssize_t written = write(STDERR_FILENO, prefix, sizeof(prefix) - 1);
    written = write(STDERR_FILENO, name, name_len);
    written = write(STDERR_FILENO, "\n", 1);
    (void)written;
#endif
}

void fatal_signal_handler(int sig) {
    if (g_handling_fatal_signal) {
        std::signal(sig, SIG_DFL);
        std::raise(sig);
        std::_Exit(128 + sig);
    }
    g_handling_fatal_signal = 1;
    write_fatal_signal_message(fatal_signal_name(sig));
    std::signal(sig, SIG_DFL);
    std::raise(sig);
    std::_Exit(128 + sig);
}

void install_fatal_signal_handlers() {
    static bool installed = false;
    if (installed)
        return;
    installed = true;
#if defined(_WIN32)
    std::signal(SIGABRT, fatal_signal_handler);
    std::signal(SIGFPE, fatal_signal_handler);
    std::signal(SIGILL, fatal_signal_handler);
    std::signal(SIGSEGV, fatal_signal_handler);
#else
    const int signals[] = {
        SIGABRT,
#if defined(SIGBUS)
        SIGBUS,
#endif
        SIGFPE,  SIGILL, SIGSEGV,
#if defined(SIGTRAP)
        SIGTRAP,
#endif
#if defined(SIGSYS)
        SIGSYS,
#endif
#if defined(SIGXCPU)
        SIGXCPU,
#endif
#if defined(SIGXFSZ)
        SIGXFSZ,
#endif
    };
    for (int sig : signals) {
        struct sigaction action;
        std::memset(&action, 0, sizeof(action));
        action.sa_handler = fatal_signal_handler;
        sigemptyset(&action.sa_mask);
        action.sa_flags = SA_RESETHAND | SA_NODEFER;
        sigaction(sig, &action, nullptr);
    }
#endif
}

constexpr int32_t HAZE_SIGNAL_SLOTS = 128;
volatile sig_atomic_t g_haze_signal_pending[HAZE_SIGNAL_SLOTS] = {};

bool valid_signal_slot(int32_t signum) {
    return signum > 0 && signum < HAZE_SIGNAL_SLOTS;
}

void haze_user_signal_handler(int sig) {
    if (valid_signal_slot(sig))
        g_haze_signal_pending[sig] = 1;
}

int32_t install_user_signal_handler(int32_t signum) {
    if (!valid_signal_slot(signum))
        return -1;
#if defined(SIGKILL)
    if (signum == SIGKILL)
        return -1;
#endif
#if defined(SIGSTOP)
    if (signum == SIGSTOP)
        return -1;
#endif
    g_haze_signal_pending[signum] = 0;
#if defined(_WIN32)
    if (std::signal(signum, haze_user_signal_handler) == SIG_ERR)
        return -1;
#else
    struct sigaction action;
    std::memset(&action, 0, sizeof(action));
    action.sa_handler = haze_user_signal_handler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    if (sigaction(signum, &action, nullptr) != 0)
        return -1;
#endif
    return 0;
}

int32_t set_signal_disposition(int32_t signum, void (*handler)(int)) {
    if (!valid_signal_slot(signum))
        return -1;
#if defined(SIGKILL)
    if (signum == SIGKILL)
        return -1;
#endif
#if defined(SIGSTOP)
    if (signum == SIGSTOP)
        return -1;
#endif
    g_haze_signal_pending[signum] = 0;
#if defined(_WIN32)
    return std::signal(signum, handler) == SIG_ERR ? -1 : 0;
#else
    struct sigaction action;
    std::memset(&action, 0, sizeof(action));
    action.sa_handler = handler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    return sigaction(signum, &action, nullptr) == 0 ? 0 : -1;
#endif
}

constexpr uint64_t kMemoCapacity = 1ull << 18;

struct MemoTable {
    uint64_t* values;
    uint8_t* valid;
};

MemoTable* memo_table(void** slot) {
    AtomicRef<void*> slot_ref(*slot);
    void* current = slot_ref.load(std::memory_order_acquire);
    if (current)
        return static_cast<MemoTable*>(current);

    MemoTable* table = static_cast<MemoTable*>(std::malloc(sizeof(MemoTable)));
    if (!table)
        return nullptr;
    table->values = static_cast<uint64_t*>(std::calloc(kMemoCapacity, sizeof(uint64_t)));
    table->valid = static_cast<uint8_t*>(std::calloc(kMemoCapacity, sizeof(uint8_t)));
    if (!table->values || !table->valid) {
        std::free(table->values);
        std::free(table->valid);
        std::free(table);
        return nullptr;
    }
    void* expected = nullptr;
    if (!slot_ref.compare_exchange_strong(expected, static_cast<void*>(table),
                                          std::memory_order_acq_rel, std::memory_order_acquire)) {
        std::free(table->values);
        std::free(table->valid);
        std::free(table);
        return static_cast<MemoTable*>(expected);
    }
    return table;
}

bool stdout_color_enabled() {
    if (const char* no = std::getenv("NO_COLOR")) {
        if (*no)
            return false;
    }
    if (const char* test = std::getenv("HAZE_TEST_COLOR")) {
        if (*test && std::strcmp(test, "0") != 0)
            return true;
    }
    if (const char* force = std::getenv("CLICOLOR_FORCE")) {
        if (*force && std::strcmp(force, "0") != 0)
            return true;
    }
    if (const char* cli = std::getenv("CLICOLOR")) {
        if (*cli && std::strcmp(cli, "0") == 0)
            return false;
    }
#if defined(_WIN32)
    return _isatty(_fileno(stdout)) != 0;
#else
    return isatty(fileno(stdout)) != 0;
#endif
}

void print_test_line(const char* name, bool ok) {
    bool color = stdout_color_enabled();
    const char* status = ok ? " OK " : "FAIL";
    const char* code = ok ? "\x1b[32m" : "\x1b[31m";

    std::fputs("[", stdout);
    if (color)
        std::fputs(code, stdout);
    std::fputs(status, stdout);
    if (color)
        std::fputs("\x1b[0m", stdout);
    std::fputs("] ", stdout);
    std::fputs(name ? name : "", stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

} // namespace

extern "C" {

void haze_runtime_init(void) {
    install_fatal_signal_handlers();
}

uint64_t haze_memo_get(void** slot, uint64_t key, int32_t* found) {
    if (found)
        *found = 0;
    if (key >= kMemoCapacity)
        return 0;
    MemoTable* table = memo_table(slot);
    if (!table)
        return 0;
    if (!AtomicRef<uint8_t>(table->valid[key]).load(std::memory_order_acquire))
        return 0;
    uint64_t value = AtomicRef<uint64_t>(table->values[key]).load(std::memory_order_relaxed);
    if (found)
        *found = 1;
    return value;
}

void haze_memo_put(void** slot, uint64_t key, uint64_t value) {
    if (key >= kMemoCapacity)
        return;
    MemoTable* table = memo_table(slot);
    if (!table)
        return;
    AtomicRef<uint64_t>(table->values[key]).store(value, std::memory_order_relaxed);
    AtomicRef<uint8_t>(table->valid[key]).store(1, std::memory_order_release);
}

void* haze_alloc_slow(uint32_t payload_size, uint32_t type_id) {
    Mutator* m = tls_mutator();
    if (m) {
        if (void* p = g_heap.allocate_fast(payload_size, type_id, m))
            return p;
    }
    return g_heap.allocate(payload_size, type_id);
}

void* haze_alloc_large(uint32_t payload_size, uint32_t type_id) {
    g_heap.init();
    uint32_t total = align_up(HEADER_SIZE + payload_size, GRANULE);
    if (type_id == 0)
        type_id = g_heap.type_for_size(total);
    return g_heap.allocate_large(total, type_id);
}

void* haze_alloc_typed(uint32_t payload_size, uint32_t pointer_count,
                       const uint32_t* pointer_offsets) {
    g_heap.init();
    uint32_t total = align_up(HEADER_SIZE + payload_size, GRANULE);
    uint32_t type_id = g_heap.register_type(total, pointer_count, pointer_offsets);
    return g_heap.allocate(payload_size, type_id);
}

uint32_t haze_type_for_size(uint32_t total_size) {
    g_heap.init();
    return g_heap.type_for_size(total_size);
}

uint32_t haze_register_type(uint32_t total_size, uint32_t pointer_count,
                            const uint32_t* pointer_offsets) {
    g_heap.init();
    return g_heap.register_type(total_size, pointer_count, pointer_offsets);
}

void haze_gc_request(void) {
    g_heap.gc_requested.store(true, std::memory_order_release);
    haze_gc_pending.store(1, std::memory_order_release);
}

void haze_gc_poll(void) {
    // The heap is initialized on first use.  Programs that never allocate
    // (the overwhelmingly common case for short-lived utilities) must not pay
    // for reserving and initializing the collector.
    if (!g_heap.initialized) {
        haze_gc_pending.store(0, std::memory_order_release);
        return;
    }
    if (g_heap.safepoint_request.load(std::memory_order_acquire)) {
        g_heap.enter_safepoint();
        g_heap.leave_safepoint();
    }
    if (g_heap.gc_requested.load(std::memory_order_acquire))
        g_heap.collect();
    if (!g_heap.gc_requested.load(std::memory_order_acquire) &&
        !g_heap.safepoint_request.load(std::memory_order_acquire))
        haze_gc_pending.store(0, std::memory_order_release);
}

void haze_gc_collect(void) {
    g_heap.collect();
}

void haze_gc_verify(void) {
    g_heap.verify(true);
}

int haze_gc_object_alive(void* object) {
    if (!g_heap.initialized || !object)
        return 0;
    if (!g_heap.in_heap(object) && !g_heap.is_large_object(object))
        return 0;
    Header* h = static_cast<Header*>(object);
    return h->mark == g_heap.epoch;
}

void haze_thread_attach(void) {
    g_heap.init();
    if (!tls_mutator())
        g_heap.attach_current();
}

void haze_thread_detach(void) {
    Mutator* m = tls_mutator();
    if (!m)
        return;
    if (g_heap.safepoint_request.load(std::memory_order_acquire)) {
        g_heap.enter_safepoint();
        g_heap.leave_safepoint();
    }
    g_heap.unregister_mutator(m);
    set_tls_mutator(nullptr);
    if (m != &g_heap.main_mutator)
        os_free(m, sizeof(Mutator));
}

void* haze_thread_spawn(void* entry) {
    if (!entry)
        return nullptr;
    g_heap.init();
    HazeThread* thread = static_cast<HazeThread*>(std::malloc(sizeof(HazeThread)));
    if (!thread)
        return nullptr;
    thread->entry = entry;
    thread->pinned = g_heap.in_heap(entry) || g_heap.is_large_object(entry);
    if (thread->pinned)
        haze_pin(entry);
    thread->start.fn = haze_thread_entry;
    thread->start.arg = thread;
    if (!os_thread_start(thread->thread, &thread->start)) {
        if (thread->pinned)
            haze_unpin(entry);
        std::free(thread);
        return nullptr;
    }
    return thread;
}

int32_t haze_thread_join(void* handle) {
    if (!handle)
        return -1;
    HazeThread* thread = static_cast<HazeThread*>(handle);
    haze_native_enter();
    os_thread_join(thread->thread);
    haze_native_exit();
    std::free(thread);
    return 0;
}

void haze_thread_sleep(int64_t milliseconds) {
    if (milliseconds <= 0) {
        os_yield();
        return;
    }
    haze_native_enter();
#if defined(_WIN32)
    DWORD amount = milliseconds > 0xffffffffll ? 0xffffffffu : static_cast<DWORD>(milliseconds);
    Sleep(amount);
#else
    struct timespec request;
    request.tv_sec = static_cast<time_t>(milliseconds / 1000);
    request.tv_nsec = static_cast<long>((milliseconds % 1000) * 1000000);
    while (nanosleep(&request, &request) != 0 && errno == EINTR) {
    }
#endif
    haze_native_exit();
}

void haze_thread_yield(void) {
    os_yield();
}

void* haze_mutex_new(void) {
    HazeMutex* mutex = static_cast<HazeMutex*>(std::malloc(sizeof(HazeMutex)));
    if (!mutex)
        return nullptr;
#if defined(_WIN32)
    InitializeCriticalSection(&mutex->lock);
#else
    if (pthread_mutex_init(&mutex->lock, nullptr) != 0) {
        std::free(mutex);
        return nullptr;
    }
#endif
    return mutex;
}

void haze_mutex_lock(void* handle) {
    if (!handle)
        return;
    HazeMutex* mutex = static_cast<HazeMutex*>(handle);
    // A thread waiting on an application mutex must not be required to reach a
    // GC safepoint: the holder may itself be paused at one while still owning
    // the mutex. Treat the blocking section as native so collection can finish.
    haze_native_enter();
#if defined(_WIN32)
    EnterCriticalSection(&mutex->lock);
#else
    pthread_mutex_lock(&mutex->lock);
#endif
    haze_native_exit();
}

void haze_mutex_unlock(void* handle) {
    if (!handle)
        return;
    HazeMutex* mutex = static_cast<HazeMutex*>(handle);
#if defined(_WIN32)
    LeaveCriticalSection(&mutex->lock);
#else
    pthread_mutex_unlock(&mutex->lock);
#endif
}

void haze_mutex_free(void* handle) {
    if (!handle)
        return;
    HazeMutex* mutex = static_cast<HazeMutex*>(handle);
#if defined(_WIN32)
    DeleteCriticalSection(&mutex->lock);
#else
    pthread_mutex_destroy(&mutex->lock);
#endif
    std::free(mutex);
}

void haze_root_enter(HazeRootFrame* frame) {
    if (!frame)
        return;
    Mutator* m = g_heap.current();
    frame->previous = m->root_frame;
    m->root_frame = frame;
}

void haze_root_leave(HazeRootFrame* frame) {
    if (!frame)
        return;
    Mutator* m = g_heap.current();
    if (m->root_frame == frame) {
        m->root_frame = frame->previous;
        return;
    }
    for (HazeRootFrame* f = m->root_frame; f; f = f->previous) {
        if (f->previous == frame) {
            f->previous = frame->previous;
            return;
        }
    }
}

void haze_root_add(void** slot) {
    g_heap.init();
    spin_lock(g_heap.root_lock);
    if (g_heap.nroots < MAX_GLOBAL_ROOTS)
        g_heap.global_roots[g_heap.nroots++] = slot;
    spin_unlock(g_heap.root_lock);
}

void haze_root_remove(void** slot) {
    spin_lock(g_heap.root_lock);
    for (uint32_t i = 0; i < g_heap.nroots; i++) {
        if (g_heap.global_roots[i] == slot) {
            g_heap.global_roots[i] = g_heap.global_roots[--g_heap.nroots];
            break;
        }
    }
    spin_unlock(g_heap.root_lock);
}

void haze_native_enter(void) {
    Mutator* m = g_heap.current();
    if (!m)
        return;
    AtomicRef<uint32_t>(m->flags).fetch_or(IN_NATIVE, std::memory_order_acq_rel);
}

void haze_native_exit(void) {
    Mutator* m = g_heap.current();
    if (!m)
        return;
    AtomicRef<uint32_t>(m->flags).fetch_and(~IN_NATIVE, std::memory_order_acq_rel);
    if (g_heap.safepoint_request.load(std::memory_order_acquire)) {
        g_heap.enter_safepoint();
        g_heap.leave_safepoint();
    }
}

void haze_pin(void* object) {
    if (!object || (!g_heap.in_heap(object) && !g_heap.is_large_object(object)))
        return;
    Header* h = static_cast<Header*>(object);
    spin_lock(g_heap.pinned_lock);
    uint8_t flags = AtomicRef<uint8_t>(h->flags).load(std::memory_order_acquire);
    if (!(flags & PINNED)) {
        AtomicRef<uint8_t>(h->flags).fetch_or(PINNED, std::memory_order_acq_rel);
        if (g_heap.npinned < MAX_PINNED)
            g_heap.pinned[g_heap.npinned++] = object;
    }
    spin_unlock(g_heap.pinned_lock);
}

void haze_unpin(void* object) {
    if (!object)
        return;
    Header* h = static_cast<Header*>(object);
    spin_lock(g_heap.pinned_lock);
    AtomicRef<uint8_t>(h->flags).fetch_and(~PINNED, std::memory_order_acq_rel);
    for (uint32_t i = 0; i < g_heap.npinned; i++) {
        if (g_heap.pinned[i] == object) {
            g_heap.pinned[i] = g_heap.pinned[--g_heap.npinned];
            break;
        }
    }
    spin_unlock(g_heap.pinned_lock);
}

void haze_wb(void* object, void** slot, void* value) {
    if (!object || !slot)
        return;
    *slot = value;
    if (!g_heap.real_mode || !g_heap.generational)
        return;
    if (!g_heap.in_heap(object) && !g_heap.is_large_object(object))
        return;
    Header* h = static_cast<Header*>(object);
    if (AtomicRef<uint8_t>(h->flags).load(std::memory_order_acquire) & OLD)
        g_heap.remember(object);
}

void haze_gc_configure(uint32_t mode) {
    g_heap.real_mode = mode != 0;
    if (!g_heap.real_mode)
        g_heap.generational = false;
}

void haze_print_i32(int32_t value) {
    std::printf("%d\n", value);
}

void haze_print_i64(int64_t value) {
    std::printf("%lld\n", static_cast<long long>(value));
}

void haze_print_u32(uint32_t value) {
    std::printf("%u\n", value);
}

void haze_print_u64(uint64_t value) {
    std::printf("%llu\n", static_cast<unsigned long long>(value));
}

void haze_print_f64(double value) {
    std::printf("%g\n", value);
}

uint64_t haze_str_len(const char* value) {
    return str_len(value);
}

static const char* alloc_str(uint64_t len) {
    if (len == 0)
        return empty_str();
    if (len > 0xffffffffull - 16)
        std::abort();
    char* out = static_cast<char*>(haze_alloc_slow(static_cast<uint32_t>(8 + len + 1), 0));
    *reinterpret_cast<uint64_t*>(out + 8) = len;
    out[16 + len] = '\0';
    return out;
}

const char* haze_str_data(const char* value) {
    return str_data(value);
}

int32_t haze_str_cmp(const char* a, const char* b) {
    uint64_t an = str_len(a);
    uint64_t bn = str_len(b);
    uint64_t n = an < bn ? an : bn;
    if (n) {
        int cmp = std::memcmp(str_data(a), str_data(b), static_cast<size_t>(n));
        if (cmp)
            return cmp < 0 ? -1 : 1;
    }
    if (an == bn)
        return 0;
    return an < bn ? -1 : 1;
}

const char* haze_str_concat(const char* a, const char* b) {
    uint64_t an = str_len(a);
    uint64_t bn = str_len(b);
    const char* out = alloc_str(an + bn);
    if (an + bn == 0)
        return out;
    char* data = str_data_mut(const_cast<char*>(out));
    if (an)
        std::memcpy(data, str_data(a), static_cast<size_t>(an));
    if (bn)
        std::memcpy(data + an, str_data(b), static_cast<size_t>(bn));
    data[an + bn] = '\0';
    return out;
}

static size_t str_builder_capacity(size_t needed) {
    size_t cap = 64;
    while (cap < needed) {
        if (cap > static_cast<size_t>(-1) / 2)
            std::abort();
        cap *= 2;
    }
    return cap;
}

static const char* alloc_builder(uint64_t len, uint64_t cap) {
    if (cap > 0xffffffffull - 24)
        std::abort();
    char* out = static_cast<char*>(haze_alloc_slow(static_cast<uint32_t>(16 + cap), 0));
    reinterpret_cast<Header*>(out)->flags |= STR_BUILDER;
    *reinterpret_cast<uint64_t*>(out + 8) = len;
    *reinterpret_cast<uint64_t*>(out + 16) = cap;
    out[24 + len] = '\0';
    return out;
}

const char* haze_str_builder_new(const char* init) {
    uint64_t len = str_len(init);
    size_t cap = str_builder_capacity(static_cast<size_t>(len) + 1);
    const char* out = alloc_builder(len, cap);
    if (len)
        std::memcpy(str_data_mut(const_cast<char*>(out)), str_data(init), static_cast<size_t>(len));
    return out;
}

const char* haze_str_builder_append(const char* value, const char* suffix) {
    if (!str_is_builder(value))
        return haze_str_concat(value, suffix);
    char* header = const_cast<char*>(value);
    uint64_t len = *reinterpret_cast<uint64_t*>(header + 8);
    uint64_t cap = *reinterpret_cast<uint64_t*>(header + 16);
    uint64_t n = str_len(suffix);
    uint64_t needed = len + n + 1;
    if (needed > cap) {
        uint64_t next = cap ? cap : 64;
        while (next < needed) {
            if (next > 0x7fffffffull)
                std::abort();
            next *= 2;
        }
        const char* grown = alloc_builder(len, next);
        if (len)
            std::memcpy(str_data_mut(const_cast<char*>(grown)), str_data(value),
                        static_cast<size_t>(len));
        header = const_cast<char*>(grown);
        len = *reinterpret_cast<uint64_t*>(header + 8);
        cap = *reinterpret_cast<uint64_t*>(header + 16);
    }
    char* data = str_data_mut(header);
    const char* src = str_data(suffix);
    if (n)
        std::memmove(data + len, src, static_cast<size_t>(n));
    *reinterpret_cast<uint64_t*>(header + 8) = len + n;
    data[len + n] = '\0';
    return header;
}

const char* haze_str_slice(const char* value, uint64_t start, uint64_t end) {
    uint64_t len = str_len(value);
    if (start > len)
        start = len;
    if (end > len)
        end = len;
    if (end < start)
        end = start;
    uint64_t n = end - start;
    const char* out = alloc_str(n);
    if (n)
        std::memcpy(str_data_mut(const_cast<char*>(out)), str_data(value) + start,
                    static_cast<size_t>(n));
    return out;
}

static uint8_t* haze_bytes_data(void* object) {
    return static_cast<uint8_t*>(object) + 24;
}

static void* bytes_alloc(uint64_t len, bool zeroed) {
    if (len > 0xffffffffu)
        std::abort();
    uint8_t* object = static_cast<uint8_t*>(haze_alloc_slow(static_cast<uint32_t>(16 + len), 0));
    *reinterpret_cast<uint64_t*>(object + 8) = len;
    *reinterpret_cast<uint64_t*>(object + 16) = len;
    if (zeroed && len)
        std::memset(object + 24, 0, static_cast<size_t>(len));
    return object;
}

void* haze_bytes_new(uint64_t len) {
    return bytes_alloc(len, true);
}

void* haze_bytes_from_str(const char* value) {
    uint64_t len = str_len(value);
    uint8_t* object = static_cast<uint8_t*>(bytes_alloc(len, false));
    if (len)
        std::memcpy(haze_bytes_data(object), str_data(value), static_cast<size_t>(len));
    return object;
}

void* haze_bytes_from_ptr(const void* value, uint64_t len) {
    uint8_t* object = static_cast<uint8_t*>(bytes_alloc(len, false));
    if (len && value)
        std::memcpy(haze_bytes_data(object), value, static_cast<size_t>(len));
    return object;
}

struct HazeBuf {
    uint8_t* data;
    uint64_t len;
    uint64_t cap;
};

void* haze_buf_new(void) {
    HazeBuf* buffer = static_cast<HazeBuf*>(std::malloc(sizeof(HazeBuf)));
    if (!buffer)
        return nullptr;
    buffer->data = nullptr;
    buffer->len = 0;
    buffer->cap = 0;
    return buffer;
}

int32_t haze_buf_append(void* handle, const void* data, uint64_t len) {
    if (!handle || (len && !data))
        return -1;
    HazeBuf* buffer = static_cast<HazeBuf*>(handle);
    if (len > 0x7fffffffull - buffer->len)
        return -1;
    uint64_t needed = buffer->len + len;
    if (needed > buffer->cap) {
        uint64_t cap = buffer->cap ? buffer->cap : 256;
        while (cap < needed) {
            if (cap > 0x7fffffffull / 2)
                return -1;
            cap *= 2;
        }
        void* grown = std::realloc(buffer->data, static_cast<size_t>(cap));
        if (!grown)
            return -1;
        buffer->data = static_cast<uint8_t*>(grown);
        buffer->cap = cap;
    }
    if (len)
        std::memcpy(buffer->data + buffer->len, data, static_cast<size_t>(len));
    buffer->len = needed;
    return 0;
}

uint64_t haze_buf_len(const void* handle) {
    const HazeBuf* buffer = static_cast<const HazeBuf*>(handle);
    return buffer ? buffer->len : 0;
}

const void* haze_buf_data(const void* handle) {
    const HazeBuf* buffer = static_cast<const HazeBuf*>(handle);
    return buffer ? buffer->data : nullptr;
}

void haze_buf_free(void* handle) {
    if (!handle)
        return;
    HazeBuf* buffer = static_cast<HazeBuf*>(handle);
    std::free(buffer->data);
    std::free(buffer);
}

const char* haze_bytes_to_str(void* object) {
    uint64_t len = *reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(object) + 8);
    const char* out = alloc_str(len);
    if (len)
        std::memcpy(str_data_mut(const_cast<char*>(out)), haze_bytes_data(object),
                    static_cast<size_t>(len));
    return out;
}

void* haze_bytes_append(void* object, uint32_t byte) {
    uint8_t* bytes = static_cast<uint8_t*>(object);
    uint64_t len = *reinterpret_cast<uint64_t*>(bytes + 8);
    uint64_t cap = *reinterpret_cast<uint64_t*>(bytes + 16);
    if (len < cap) {
        haze_bytes_data(object)[len] = static_cast<uint8_t>(byte);
        *reinterpret_cast<uint64_t*>(bytes + 8) = len + 1;
        return object;
    }
    uint64_t next_cap = cap ? cap * 2 : 8;
    uint8_t* grown = static_cast<uint8_t*>(bytes_alloc(next_cap, false));
    if (len)
        std::memcpy(haze_bytes_data(grown), haze_bytes_data(object), static_cast<size_t>(len));
    haze_bytes_data(grown)[len] = static_cast<uint8_t>(byte);
    *reinterpret_cast<uint64_t*>(grown + 8) = len + 1;
    return grown;
}

HAZE_ALWAYS_INLINE void note_store(void* owner) {
    if (!owner || !g_heap.real_mode || !g_heap.generational)
        return;
    if (!g_heap.in_heap(owner) && !g_heap.is_large_object(owner))
        return;
    Header* h = static_cast<Header*>(owner);
    if (AtomicRef<uint8_t>(h->flags).load(std::memory_order_acquire) & OLD)
        g_heap.remember(owner);
}

static void* haze_list_alloc(uint32_t capacity, uint32_t stride, int32_t scan) {
    uint64_t payload = 8 + static_cast<uint64_t>(capacity) * stride;
    payload = (payload + 7) & ~static_cast<uint64_t>(7);
    if (payload > 0xffffffffu)
        std::abort();
    uint8_t* list = static_cast<uint8_t*>(haze_alloc_slow(static_cast<uint32_t>(payload), 0));
    *reinterpret_cast<uint32_t*>(list + 8) = 0;
    *reinterpret_cast<uint32_t*>(list + 12) = capacity;
    if (scan) {
        Header* header = reinterpret_cast<Header*>(list);
        header->flags |= LIST_PTR;
        header->aux = stride == 8 ? 8 : 0;
    }
    return list;
}

void haze_list_set_scan(void* list, int32_t scan) {
    if (!list)
        return;
    if (scan)
        reinterpret_cast<Header*>(list)->flags |= LIST_PTR;
    else
        reinterpret_cast<Header*>(list)->flags &= static_cast<uint8_t>(~LIST_PTR);
}

static uint32_t haze_list_growth(uint32_t capacity, uint32_t needed) {
    uint32_t next = capacity ? capacity : 4;
    while (next < needed) {
        if (next > 0x7fffffffu)
            return needed;
        next *= 2;
    }
    return next;
}

void* haze_list_extend_scan(void* dest, void* src, uint32_t stride, int32_t scan) {
    uint8_t* d = static_cast<uint8_t*>(dest);
    uint8_t* s = static_cast<uint8_t*>(src);
    uint32_t dlen = *reinterpret_cast<uint32_t*>(d + 8);
    uint32_t slen = *reinterpret_cast<uint32_t*>(s + 8);
    uint64_t needed = static_cast<uint64_t>(dlen) + slen;
    if (needed > 0xffffffffu)
        std::abort();
    if (!slen)
        return dest;

    uint32_t capacity = *reinterpret_cast<uint32_t*>(d + 12);
    if (needed <= capacity) {
        std::memmove(d + 16 + static_cast<size_t>(dlen) * stride, s + 16,
                     static_cast<size_t>(slen) * stride);
        *reinterpret_cast<uint32_t*>(d + 8) = static_cast<uint32_t>(needed);
        if (scan) {
            reinterpret_cast<Header*>(d)->flags |= LIST_PTR;
            note_store(d);
        }
        return dest;
    }

    uint32_t next_capacity = haze_list_growth(capacity, static_cast<uint32_t>(needed));
    uint8_t* grown = static_cast<uint8_t*>(haze_list_alloc(next_capacity, stride, scan));
    if (dlen)
        std::memcpy(grown + 16, d + 16, static_cast<size_t>(dlen) * stride);
    std::memcpy(grown + 16 + static_cast<size_t>(dlen) * stride, s + 16,
                static_cast<size_t>(slen) * stride);
    *reinterpret_cast<uint32_t*>(grown + 8) = static_cast<uint32_t>(needed);
    return grown;
}

void* haze_list_extend(void* dest, void* src, uint32_t stride) {
    return haze_list_extend_scan(dest, src, stride, 0);
}

void* haze_list_push_scan(void* dest, uint64_t bits, uint32_t stride, int32_t scan) {
    uint8_t* d = static_cast<uint8_t*>(dest);
    uint32_t len = *reinterpret_cast<uint32_t*>(d + 8);
    uint32_t capacity = *reinterpret_cast<uint32_t*>(d + 12);
    uint8_t* slot = nullptr;
    bool in_place = len < capacity;
    if (in_place) {
        slot = d + 16 + static_cast<size_t>(len) * stride;
        if (scan)
            reinterpret_cast<Header*>(d)->flags |= LIST_PTR;
    } else {
        uint32_t next_capacity = haze_list_growth(capacity, len + 1);
        uint8_t* grown = static_cast<uint8_t*>(haze_list_alloc(next_capacity, stride, scan));
        if (len)
            std::memcpy(grown + 16, d + 16, static_cast<size_t>(len) * stride);
        d = grown;
        slot = d + 16 + static_cast<size_t>(len) * stride;
    }
    if (stride == 4) {
        uint32_t value = static_cast<uint32_t>(bits);
        std::memcpy(slot, &value, sizeof(value));
    } else if (stride == 8) {
        std::memcpy(slot, &bits, sizeof(bits));
    } else {
        std::memcpy(slot, &bits, stride);
    }
    *reinterpret_cast<uint32_t*>(d + 8) = len + 1;
    if (in_place && scan)
        note_store(d);
    return d;
}

void* haze_list_push(void* dest, uint64_t bits, uint32_t stride) {
    return haze_list_push_scan(dest, bits, stride, 0);
}

static void haze_list_fill(uint8_t* list, uint32_t from, uint32_t to, uint64_t bits,
                           uint32_t stride) {
    uint8_t* slot = list + 16 + static_cast<size_t>(from) * stride;
    if (stride == 1) {
        std::memset(slot, static_cast<int>(bits & 0xffu), static_cast<size_t>(to - from));
    } else if (stride == 4) {
        uint32_t value = static_cast<uint32_t>(bits);
        for (uint32_t i = from; i < to; i++) {
            std::memcpy(slot, &value, sizeof(value));
            slot += 4;
        }
    } else if (stride == 8) {
        for (uint32_t i = from; i < to; i++) {
            std::memcpy(slot, &bits, sizeof(bits));
            slot += 8;
        }
    } else {
        for (uint32_t i = from; i < to; i++) {
            std::memcpy(slot, &bits, stride);
            slot += stride;
        }
    }
}

void* haze_list_reserve(void* dest, uint64_t capacity, uint32_t stride, int32_t scan) {
    uint8_t* d = static_cast<uint8_t*>(dest);
    if (!d)
        return nullptr;
    uint32_t len = *reinterpret_cast<uint32_t*>(d + 8);
    uint32_t current = *reinterpret_cast<uint32_t*>(d + 12);
    if (capacity <= current)
        return dest;
    uint64_t max_capacity = (0xffffffffull - 8) / (stride ? stride : 1);
    if (capacity > max_capacity || capacity > 0x7fffffffu)
        return nullptr;

    uint8_t* grown = static_cast<uint8_t*>(
        haze_list_alloc(static_cast<uint32_t>(capacity), stride, scan ? 1 : 0));
    if (len)
        std::memcpy(grown + 16, d + 16, static_cast<size_t>(len) * stride);
    *reinterpret_cast<uint32_t*>(grown + 8) = len;
    return grown;
}

void* haze_list_resize(void* dest, uint64_t length, uint64_t bits, uint32_t stride, int32_t scan) {
    uint8_t* d = static_cast<uint8_t*>(dest);
    if (!d || length > 0x7fffffffu)
        return nullptr;
    uint32_t len = *reinterpret_cast<uint32_t*>(d + 8);
    uint32_t capacity = *reinterpret_cast<uint32_t*>(d + 12);
    uint32_t wanted = static_cast<uint32_t>(length);
    if (wanted <= capacity) {
        if (wanted > len)
            haze_list_fill(d, len, wanted, bits, stride);
        *reinterpret_cast<uint32_t*>(d + 8) = wanted;
        if (scan) {
            reinterpret_cast<Header*>(d)->flags |= LIST_PTR;
            if (wanted > len)
                note_store(d);
        }
        return d;
    }

    uint32_t next_capacity = haze_list_growth(capacity, wanted);
    uint64_t max_capacity = (0xffffffffull - 8) / (stride ? stride : 1);
    if (next_capacity > max_capacity || next_capacity > 0x7fffffffu)
        return nullptr;
    uint8_t* grown = static_cast<uint8_t*>(haze_list_alloc(next_capacity, stride, scan ? 1 : 0));
    if (len)
        std::memcpy(grown + 16, d + 16, static_cast<size_t>(len) * stride);
    if (wanted > len)
        haze_list_fill(grown, len, wanted, bits, stride);
    *reinterpret_cast<uint32_t*>(grown + 8) = wanted;
    return grown;
}

void* haze_bytes_slice(void* object, uint64_t start, uint64_t end) {
    uint8_t* bytes = static_cast<uint8_t*>(object);
    uint64_t len = *reinterpret_cast<uint64_t*>(bytes + 8);
    if (start > len)
        start = len;
    if (end > len)
        end = len;
    if (end < start)
        end = start;
    uint64_t n = end - start;
    uint8_t* out = static_cast<uint8_t*>(bytes_alloc(n, false));
    if (n)
        std::memcpy(haze_bytes_data(out), haze_bytes_data(object) + start, static_cast<size_t>(n));
    return out;
}

void* haze_bytes_ptr(void* object) {
    return haze_bytes_data(object);
}

static void* haze_result_ok_w(uint32_t value) {
    uint8_t* object = static_cast<uint8_t*>(haze_alloc_slow(16, 0));
    *reinterpret_cast<uint32_t*>(object + 8) = 0;
    *reinterpret_cast<uint32_t*>(object + 16) = value;
    return object;
}

static void* haze_result_ok_l(uint64_t value) {
    uint8_t* object = static_cast<uint8_t*>(haze_alloc_slow(16, 0));
    *reinterpret_cast<uint32_t*>(object + 8) = 0;
    *reinterpret_cast<uint64_t*>(object + 16) = value;
    return object;
}

static void* haze_result_ok_managed(void* value) {
    static const uint32_t offsets[] = {16};
    uint8_t* object = static_cast<uint8_t*>(haze_alloc_typed(16, 1, offsets));
    *reinterpret_cast<uint32_t*>(object + 8) = 0;
    *reinterpret_cast<uint64_t*>(object + 16) = reinterpret_cast<uint64_t>(value);
    return object;
}

static void* haze_result_error(uint32_t tag) {
    uint8_t* object = static_cast<uint8_t*>(haze_alloc_slow(16, 0));
    *reinterpret_cast<uint32_t*>(object + 8) = 1;
    *reinterpret_cast<uint32_t*>(object + 16) = tag;
    return object;
}

static bool haze_valid_scalar(uint32_t cp) {
    return cp <= 0x10ffff && !(cp >= 0xd800 && cp <= 0xdfff);
}

static bool haze_utf8_next(const uint8_t* s, size_t len, size_t& index, uint32_t& cp) {
    if (index >= len)
        return false;
    uint8_t b0 = s[index];
    if (b0 < 0x80) {
        cp = b0;
        index += 1;
        return true;
    }
    int extra = 0;
    uint32_t value = 0;
    uint32_t minimum = 0;
    if (b0 >= 0xc2 && b0 <= 0xdf) {
        extra = 1;
        value = b0 & 0x1f;
        minimum = 0x80;
    } else if (b0 >= 0xe0 && b0 <= 0xef) {
        extra = 2;
        value = b0 & 0x0f;
        minimum = 0x800;
    } else if (b0 >= 0xf0 && b0 <= 0xf4) {
        extra = 3;
        value = b0 & 0x07;
        minimum = 0x10000;
    } else {
        return false;
    }
    if (index + static_cast<size_t>(extra) >= len)
        return false;
    for (int i = 1; i <= extra; i++) {
        uint8_t b = s[index + static_cast<size_t>(i)];
        if ((b & 0xc0) != 0x80)
            return false;
        value = (value << 6) | (b & 0x3f);
    }
    if (value < minimum || !haze_valid_scalar(value))
        return false;
    cp = value;
    index += static_cast<size_t>(extra + 1);
    return true;
}

void* haze_rune_from_u32(uint32_t value) {
    if (!haze_valid_scalar(value))
        return haze_result_error(0);
    return haze_result_ok_w(value);
}

uint32_t haze_rune_to_u32(uint32_t rune) {
    return rune;
}

void* haze_str_rune_count(const char* text) {
    if (!text)
        return haze_result_ok_l(0);
    const uint8_t* s = reinterpret_cast<const uint8_t*>(str_data(text));
    size_t len = str_len(text);
    size_t index = 0;
    uint64_t count = 0;
    while (index < len) {
        uint32_t cp = 0;
        if (!haze_utf8_next(s, len, index, cp))
            return haze_result_error(0);
        count++;
    }
    return haze_result_ok_l(count);
}

uint64_t haze_str_rune_count_lossy(const char* text) {
    if (!text)
        return 0;
    const uint8_t* s = reinterpret_cast<const uint8_t*>(str_data(text));
    size_t len = str_len(text);
    size_t index = 0;
    uint64_t count = 0;
    while (index < len) {
        uint32_t cp = 0;
        if (!haze_utf8_next(s, len, index, cp))
            index++;
        count++;
    }
    return count;
}

void* haze_str_rune_at(const char* text, uint64_t target) {
    if (!text)
        return haze_result_error(1);
    const uint8_t* s = reinterpret_cast<const uint8_t*>(str_data(text));
    size_t len = str_len(text);
    size_t index = 0;
    uint64_t ordinal = 0;
    while (index < len) {
        uint32_t cp = 0;
        if (!haze_utf8_next(s, len, index, cp))
            return haze_result_error(0);
        if (ordinal == target)
            return haze_result_ok_w(cp);
        ordinal++;
    }
    return haze_result_error(1);
}

static void* haze_rune_list(const uint8_t* s, size_t len, bool lossy) {
    if (lossy) {
        uint64_t count = 0;
        size_t index = 0;
        while (index < len) {
            uint32_t cp = 0;
            if (!haze_utf8_next(s, len, index, cp))
                index++;
            count++;
        }
        uint8_t* list =
            static_cast<uint8_t*>(haze_alloc_slow(static_cast<uint32_t>(8 + count * 4), 0));
        *reinterpret_cast<uint32_t*>(list + 8) = static_cast<uint32_t>(count);
        *reinterpret_cast<uint32_t*>(list + 12) = static_cast<uint32_t>(count);
        index = 0;
        uint32_t slot = 0;
        while (index < len) {
            uint32_t cp = 0;
            if (!haze_utf8_next(s, len, index, cp)) {
                cp = 0xfffd;
                index++;
            }
            *reinterpret_cast<uint32_t*>(list + 16 + slot * 4) = cp;
            slot++;
        }
        return list;
    }

    uint64_t count = 0;
    size_t index = 0;
    while (index < len) {
        uint32_t cp = 0;
        if (!haze_utf8_next(s, len, index, cp))
            return nullptr;
        count++;
    }
    uint8_t* list = static_cast<uint8_t*>(haze_alloc_slow(static_cast<uint32_t>(8 + count * 4), 0));
    *reinterpret_cast<uint32_t*>(list + 8) = static_cast<uint32_t>(count);
    *reinterpret_cast<uint32_t*>(list + 12) = static_cast<uint32_t>(count);
    index = 0;
    for (uint64_t i = 0; i < count; i++) {
        uint32_t cp = 0;
        haze_utf8_next(s, len, index, cp);
        *reinterpret_cast<uint32_t*>(list + 16 + i * 4) = cp;
    }
    return list;
}

void* haze_str_runes(const char* text) {
    const uint8_t* s = reinterpret_cast<const uint8_t*>(str_data(text));
    size_t len = text ? str_len(text) : 0;
    void* list = haze_rune_list(s, len, false);
    if (!list)
        return haze_result_error(0);
    return haze_result_ok_managed(list);
}

void* haze_str_runes_lossy(const char* text) {
    const uint8_t* s = reinterpret_cast<const uint8_t*>(str_data(text));
    size_t len = text ? str_len(text) : 0;
    return haze_rune_list(s, len, true);
}

void* haze_str_slice_runes(const char* text, uint64_t start, uint64_t end) {
    const uint8_t* s = reinterpret_cast<const uint8_t*>(str_data(text));
    size_t len = text ? str_len(text) : 0;
    size_t index = 0;
    uint64_t count = 0;
    while (index < len) {
        uint32_t cp = 0;
        if (!haze_utf8_next(s, len, index, cp))
            return haze_result_error(0);
        count++;
    }
    if (start > end || end > count)
        return haze_result_error(1);

    index = 0;
    uint64_t ordinal = 0;
    size_t begin_byte = 0;
    size_t end_byte = len;
    while (index < len) {
        if (ordinal == start)
            begin_byte = index;
        if (ordinal == end) {
            end_byte = index;
            break;
        }
        uint32_t cp = 0;
        haze_utf8_next(s, len, index, cp);
        ordinal++;
    }
    if (ordinal == start)
        begin_byte = index;
    if (ordinal == end)
        end_byte = index;
    return haze_result_ok_managed(const_cast<char*>(haze_str_slice(text, begin_byte, end_byte)));
}

const char* haze_str_slice_runes_lossy(const char* text, uint64_t start, uint64_t end) {
    const uint8_t* s = reinterpret_cast<const uint8_t*>(str_data(text));
    size_t len = text ? str_len(text) : 0;
    if (start > end)
        return empty_str();
    size_t index = 0;
    uint64_t ordinal = 0;
    size_t begin_byte = len;
    size_t end_byte = len;
    while (index < len) {
        if (ordinal == start && begin_byte == len)
            begin_byte = index;
        if (ordinal == end) {
            end_byte = index;
            break;
        }
        uint32_t cp = 0;
        if (!haze_utf8_next(s, len, index, cp))
            index++;
        ordinal++;
    }
    if (ordinal == start && begin_byte == len)
        begin_byte = index;
    if (ordinal == end)
        end_byte = index;
    if (begin_byte > end_byte)
        begin_byte = end_byte;
    return haze_str_slice(text ? text : empty_str(), begin_byte, end_byte);
}

void* haze_cstr_to_str(const char* value) {
    if (!value)
        return haze_result_error(0);
    const uint8_t* s = reinterpret_cast<const uint8_t*>(value);
    size_t len = std::strlen(value);
    size_t index = 0;
    while (index < len) {
        uint32_t cp = 0;
        if (!haze_utf8_next(s, len, index, cp))
            return haze_result_error(1);
    }
    const char* copy = alloc_str(len);
    std::memcpy(str_data_mut(const_cast<char*>(copy)), value, len);
    return haze_result_ok_managed(const_cast<char*>(copy));
}

void* haze_cstr_to_bytes(const char* value) {
    if (!value)
        return haze_result_error(0);
    size_t len = std::strlen(value);
    uint8_t* object = static_cast<uint8_t*>(bytes_alloc(len, false));
    if (len)
        std::memcpy(haze_bytes_data(object), value, len);
    return haze_result_ok_managed(object);
}

uint64_t haze_hash_u64(uint64_t value) {
    // A 64-bit avalanche mix.  Unlike byte-at-a-time FNV this hashes an
    // integer key in a handful of instructions, which matters because every
    // map probe starts here.
    value ^= value >> 33;
    value *= 0xff51afd7ed558ccdULL;
    value ^= value >> 33;
    value *= 0xc4ceb9fe1a85ec53ULL;
    value ^= value >> 33;
    return value;
}

uint64_t haze_hash_str(const char* text) {
    uint64_t hash = 1469598103934665603ULL;
    const unsigned char* p = reinterpret_cast<const unsigned char*>(str_data(text));
    uint64_t n = str_len(text);
    for (uint64_t i = 0; i < n; i++) {
        hash ^= p[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static uint32_t map_u32(const void* map, uint32_t offset) {
    return *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(map) + offset);
}

static void map_store_u32(void* map, uint32_t offset, uint32_t value) {
    *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(map) + offset) = value;
}

static void* map_ptr(const void* map, uint32_t offset) {
    void* value = nullptr;
    std::memcpy(&value, static_cast<const uint8_t*>(map) + offset, sizeof(value));
    return value;
}

static void map_store_ptr(void* map, uint32_t offset, void* value) {
    std::memcpy(static_cast<uint8_t*>(map) + offset, &value, sizeof(value));
}

static uint64_t* map_slots(void* array) {
    return reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(array) + 16);
}

static int32_t* map_table(void* table) {
    return reinterpret_cast<int32_t*>(static_cast<uint8_t*>(table) + 16);
}

static uint64_t map_hash_key(uint64_t key, uint32_t kind) {
    if (kind == MAP_KEY_STR)
        return haze_hash_str(reinterpret_cast<const char*>(key));
    if (kind == MAP_KEY_F64) {
        double number = 0.0;
        std::memcpy(&number, &key, sizeof(number));
        if (number == 0.0)
            key = 0;
        return haze_hash_u64(key);
    }
    return haze_hash_u64(key);
}

static bool map_key_equal(uint64_t a, uint64_t b, uint32_t kind) {
    if (kind == MAP_KEY_STR) {
        const char* left = reinterpret_cast<const char*>(a);
        const char* right = reinterpret_cast<const char*>(b);
        if (!left || !right)
            return left == right;
        return haze_str_cmp(left, right) == 0;
    }
    if (kind == MAP_KEY_F64) {
        double left = 0.0;
        double right = 0.0;
        std::memcpy(&left, &a, sizeof(left));
        std::memcpy(&right, &b, sizeof(right));
        return left == right;
    }
    return a == b;
}

static void* map_alloc_slots(uint32_t capacity, uint32_t slot_size, bool scan) {
    uint64_t payload = 8ull + static_cast<uint64_t>(capacity) * slot_size;
    if (payload > 0xffffffffull)
        std::abort();
    uint8_t* object = static_cast<uint8_t*>(haze_alloc_slow(static_cast<uint32_t>(payload), 0));
    if (scan) {
        Header* header = reinterpret_cast<Header*>(object);
        header->flags |= LIST_PTR;
        header->aux = slot_size == 8 ? 8 : 0;
    }
    *reinterpret_cast<uint32_t*>(object + 8) = capacity;
    // The index table must start zeroed to mean "empty".  Arrays that the
    // collector traces are zeroed so their uninitialized tail is safe.
    if (slot_size == 4 || scan)
        std::memset(object + 16, 0, static_cast<size_t>(capacity) * slot_size);
    return object;
}

static uint32_t map_trim(void* map) {
    uint32_t used = map_u32(map, MAP_USED_OFF);
    uint64_t* hashes = map_slots(map_ptr(map, MAP_HASHES_OFF));
    if (hashes) {
        while (used > 0 && hashes[used - 1] == 0)
            used--;
    }
    map_store_u32(map, MAP_USED_OFF, used);
    return used;
}

HAZE_ALWAYS_INLINE int32_t map_lookup(void* map, uint64_t key, uint32_t kind, uint64_t* hash_out,
                                      uint32_t* insert_out = nullptr) {
    uint64_t hash = map_hash_key(key, kind);
    if (hash == 0)
        hash = 1;
    if (hash_out)
        *hash_out = hash;
    uint32_t capacity = map_u32(map, MAP_TABLE_CAP_OFF);
    uint8_t* table = static_cast<uint8_t*>(map_ptr(map, MAP_TABLE_OFF));
    if (!table || capacity == 0)
        return -1;
    uint32_t mask = capacity - 1;
    uint32_t pos = static_cast<uint32_t>(hash) & mask;
    int32_t* slots = map_table(table);
    uint32_t used = map_u32(map, MAP_USED_OFF);
    // String keys need the hash filter to avoid comparing every probed key.
    // Integer and float keys compare directly, which skips one random access.
    bool hash_filter = kind == MAP_KEY_STR;
    uint64_t* keys = map_slots(map_ptr(map, MAP_KEYS_OFF));
    uint64_t* hashes = hash_filter ? map_slots(map_ptr(map, MAP_HASHES_OFF)) : nullptr;
    // Remember the first reusable slot so an insertion does not have to walk
    // the probe sequence a second time.
    uint32_t reusable = UINT32_MAX;
    // map_ensure_table keeps at least a quarter of the table empty, so an
    // empty slot always terminates the probe sequence.
    for (;;) {
        int32_t slot = slots[pos];
        if (slot == 0) {
            if (insert_out)
                *insert_out = reusable != UINT32_MAX ? reusable : pos;
            return -1;
        }
        if (slot < 0) {
            if (reusable == UINT32_MAX)
                reusable = pos;
        } else {
            uint32_t entry = static_cast<uint32_t>(slot - 1);
            if (entry < used &&
                (hash_filter ? (hashes[entry] == hash && map_key_equal(keys[entry], key, kind))
                             : map_key_equal(keys[entry], key, kind)))
                return static_cast<int32_t>(entry);
        }
        pos = (pos + 1) & mask;
    }
}

static void map_grow_entries(void* map, uint32_t needed) {
    uint32_t old_capacity = map_u32(map, MAP_ENTRY_CAP_OFF);
    uint32_t used = map_u32(map, MAP_USED_OFF);
    uint32_t capacity = old_capacity ? old_capacity : 4;
    while (capacity < needed) {
        if (capacity > 0x3fffffffu)
            std::abort();
        capacity *= 2;
    }
    if (capacity <= old_capacity)
        return;

    bool key_scan = (map_u32(map, MAP_FLAGS_OFF) & MAP_KEY_SCAN) != 0;
    uint8_t* old_keys = static_cast<uint8_t*>(map_ptr(map, MAP_KEYS_OFF));
    uint8_t* new_keys = static_cast<uint8_t*>(map_alloc_slots(capacity, 8, key_scan));
    if (old_keys && used)
        std::memcpy(new_keys + 16, old_keys + 16, static_cast<size_t>(used) * 8);
    map_store_ptr(map, MAP_KEYS_OFF, new_keys);

    uint8_t* old_values = static_cast<uint8_t*>(map_ptr(map, MAP_VALUES_OFF));
    bool scan = (map_u32(map, MAP_FLAGS_OFF) & MAP_VALUE_SCAN) != 0;
    uint8_t* new_values = static_cast<uint8_t*>(map_alloc_slots(capacity, 8, scan));
    if (old_values && used)
        std::memcpy(new_values + 16, old_values + 16, static_cast<size_t>(used) * 8);
    map_store_ptr(map, MAP_VALUES_OFF, new_values);

    uint8_t* old_hashes = static_cast<uint8_t*>(map_ptr(map, MAP_HASHES_OFF));
    uint8_t* new_hashes = static_cast<uint8_t*>(map_alloc_slots(capacity, 8, false));
    if (old_hashes && used)
        std::memcpy(new_hashes + 16, old_hashes + 16, static_cast<size_t>(used) * 8);
    map_store_ptr(map, MAP_HASHES_OFF, new_hashes);

    map_store_u32(map, MAP_ENTRY_CAP_OFF, capacity);
}

static void map_rehash(void* map, uint32_t capacity) {
    if (capacity < 8)
        capacity = 8;
    uint32_t rounded = 8;
    while (rounded < capacity) {
        if (rounded > 0x3fffffffu)
            std::abort();
        rounded *= 2;
    }
    capacity = rounded;

    uint8_t* table = static_cast<uint8_t*>(map_alloc_slots(capacity, 4, false));
    int32_t* slots = map_table(table);
    uint32_t used = map_u32(map, MAP_USED_OFF);
    uint64_t* hashes = map_slots(map_ptr(map, MAP_HASHES_OFF));
    uint32_t mask = capacity - 1;
    uint32_t count = 0;
    for (uint32_t i = 0; i < used; i++) {
        uint64_t hash = hashes[i];
        if (!hash)
            continue;
        uint32_t pos = static_cast<uint32_t>(hash) & mask;
        while (slots[pos] != 0)
            pos = (pos + 1) & mask;
        slots[pos] = static_cast<int32_t>(i + 1);
        count++;
    }
    map_store_ptr(map, MAP_TABLE_OFF, table);
    map_store_u32(map, MAP_TABLE_CAP_OFF, capacity);
    map_store_u32(map, MAP_TABLE_USED_OFF, count);
}

static bool map_ensure_table(void* map, uint32_t extra) {
    uint32_t capacity = map_u32(map, MAP_TABLE_CAP_OFF);
    uint32_t used = map_u32(map, MAP_TABLE_USED_OFF);
    if (capacity == 0) {
        map_rehash(map, 8);
        return true;
    }
    uint64_t need = static_cast<uint64_t>(used + extra) * 4;
    if (need < static_cast<uint64_t>(capacity))
        return false;
    uint32_t next = capacity;
    while (need >= static_cast<uint64_t>(next)) {
        if (next > 0x3fffffffu)
            std::abort();
        next *= 2;
    }
    map_rehash(map, next);
    return true;
}

void* haze_map_new(uint32_t value_scan, uint32_t key_scan) {
    static const uint32_t offsets[] = {MAP_KEYS_OFF, MAP_VALUES_OFF, MAP_HASHES_OFF, MAP_TABLE_OFF};
    uint8_t* map = static_cast<uint8_t*>(haze_alloc_typed(MAP_PAYLOAD, 4, offsets));
    std::memset(map + 8, 0, MAP_PAYLOAD);
    uint32_t flags = 0;
    if (value_scan)
        flags |= MAP_VALUE_SCAN;
    if (key_scan)
        flags |= MAP_KEY_SCAN;
    map_store_u32(map, MAP_FLAGS_OFF, flags);
    return map;
}

void haze_map_put(void* map, uint64_t key, uint64_t value, uint32_t kind) {
    if (!map)
        return;
    uint32_t used = map_trim(map);
    uint64_t hash = 0;
    uint32_t insert_pos = UINT32_MAX;
    int32_t existing = map_lookup(map, key, kind, &hash, &insert_pos);
    uint32_t flags = map_u32(map, MAP_FLAGS_OFF);
    uint64_t* values = map_slots(map_ptr(map, MAP_VALUES_OFF));
    if (existing >= 0) {
        values[existing] = value;
        if (flags & MAP_VALUE_SCAN)
            note_store(map_ptr(map, MAP_VALUES_OFF));
        note_store(map);
        return;
    }

    uint32_t entry_capacity = map_u32(map, MAP_ENTRY_CAP_OFF);
    if (used >= entry_capacity) {
        map_grow_entries(map, used + 1);
        used = map_u32(map, MAP_USED_OFF);
    }
    // A rehash invalidates the probe position found above.
    if (map_ensure_table(map, 1))
        insert_pos = UINT32_MAX;

    uint64_t* keys = map_slots(map_ptr(map, MAP_KEYS_OFF));
    values = map_slots(map_ptr(map, MAP_VALUES_OFF));
    uint64_t* hashes = map_slots(map_ptr(map, MAP_HASHES_OFF));
    keys[used] = key;
    values[used] = value;
    hashes[used] = hash;
    if (flags & MAP_KEY_SCAN)
        note_store(map_ptr(map, MAP_KEYS_OFF));
    map_store_u32(map, MAP_USED_OFF, used + 1);
    map_store_u32(map, MAP_LEN_OFF, map_u32(map, MAP_LEN_OFF) + 1);

    uint32_t capacity = map_u32(map, MAP_TABLE_CAP_OFF);
    int32_t* slots = map_table(map_ptr(map, MAP_TABLE_OFF));
    uint32_t mask = capacity - 1;
    uint32_t pos;
    if (insert_pos != UINT32_MAX) {
        pos = insert_pos;
        if (slots[pos] == 0)
            map_store_u32(map, MAP_TABLE_USED_OFF, map_u32(map, MAP_TABLE_USED_OFF) + 1);
        slots[pos] = static_cast<int32_t>(used + 1);
    } else {
        pos = static_cast<uint32_t>(hash) & mask;
        int32_t tombstone = -1;
        for (uint32_t probe = 0; probe < capacity; probe++) {
            int32_t slot = slots[pos];
            if (slot == 0) {
                if (tombstone >= 0) {
                    slots[tombstone] = static_cast<int32_t>(used + 1);
                } else {
                    slots[pos] = static_cast<int32_t>(used + 1);
                    map_store_u32(map, MAP_TABLE_USED_OFF, map_u32(map, MAP_TABLE_USED_OFF) + 1);
                }
                break;
            }
            if (slot < 0 && tombstone < 0)
                tombstone = static_cast<int32_t>(pos);
            pos = (pos + 1) & mask;
        }
    }
    if (flags & MAP_VALUE_SCAN)
        note_store(map_ptr(map, MAP_VALUES_OFF));
    note_store(map);
}

uint64_t haze_map_get(void* map, uint64_t key, uint32_t kind, int32_t* found) {
    if (found)
        *found = 0;
    int32_t index = map_lookup(map, key, kind, nullptr);
    if (index < 0)
        return 0;
    uint64_t* values = map_slots(map_ptr(map, MAP_VALUES_OFF));
    if (found)
        *found = 1;
    return values[index];
}

int32_t haze_map_has(void* map, uint64_t key, uint32_t kind) {
    return map_lookup(map, key, kind, nullptr) >= 0 ? 1 : 0;
}

uint64_t haze_map_remove(void* map, uint64_t key, uint32_t kind, int32_t* found) {
    if (found)
        *found = 0;
    uint64_t hash = 0;
    int32_t index = map_lookup(map, key, kind, &hash);
    if (index < 0)
        return 0;

    uint64_t* values = map_slots(map_ptr(map, MAP_VALUES_OFF));
    uint64_t value = values[index];
    uint64_t* hashes = map_slots(map_ptr(map, MAP_HASHES_OFF));
    hashes[index] = 0;
    map_store_u32(map, MAP_LEN_OFF, map_u32(map, MAP_LEN_OFF) - 1);

    uint32_t capacity = map_u32(map, MAP_TABLE_CAP_OFF);
    int32_t* slots = map_table(map_ptr(map, MAP_TABLE_OFF));
    uint32_t mask = capacity - 1;
    uint32_t pos = static_cast<uint32_t>(hash) & mask;
    for (uint32_t probe = 0; probe < capacity; probe++) {
        int32_t slot = slots[pos];
        if (slot == 0)
            break;
        if (slot > 0 && static_cast<uint32_t>(slot - 1) == static_cast<uint32_t>(index)) {
            slots[pos] = -1;
            break;
        }
        pos = (pos + 1) & mask;
    }

    map_trim(map);
    if (found)
        *found = 1;
    return value;
}

static void* map_collect(void* map, uint32_t stride, int32_t scan, bool keys) {
    uint32_t length = map_u32(map, MAP_LEN_OFF);
    uint8_t* list = static_cast<uint8_t*>(haze_list_alloc(length, stride, scan));
    uint32_t used = map_u32(map, MAP_USED_OFF);
    uint64_t* hashes = map_slots(map_ptr(map, MAP_HASHES_OFF));
    uint64_t* source = map_slots(map_ptr(map, keys ? MAP_KEYS_OFF : MAP_VALUES_OFF));
    uint32_t count = 0;
    for (uint32_t i = 0; i < used; i++) {
        if (!hashes[i])
            continue;
        uint8_t* slot = list + 16 + static_cast<size_t>(count) * stride;
        if (stride == 1) {
            uint8_t bits = static_cast<uint8_t>(source[i]);
            std::memcpy(slot, &bits, sizeof(bits));
        } else if (stride == 4) {
            uint32_t bits = static_cast<uint32_t>(source[i]);
            std::memcpy(slot, &bits, sizeof(bits));
        } else {
            std::memcpy(slot, &source[i], sizeof(uint64_t));
        }
        count++;
    }
    *reinterpret_cast<uint32_t*>(list + 8) = count;
    return list;
}

void* haze_map_keys(void* map, uint32_t stride, int32_t scan) {
    return map_collect(map, stride, scan, true);
}

void* haze_map_values(void* map, uint32_t stride, int32_t scan) {
    return map_collect(map, stride, scan, false);
}

int32_t haze_signal_watch(int32_t signum) {
    return install_user_signal_handler(signum);
}

int32_t haze_signal_ignore(int32_t signum) {
    return set_signal_disposition(signum, SIG_IGN);
}

int32_t haze_signal_reset(int32_t signum) {
    return set_signal_disposition(signum, SIG_DFL);
}

int32_t haze_signal_pending(int32_t signum) {
    if (!valid_signal_slot(signum))
        return 0;
    return g_haze_signal_pending[signum] != 0 ? 1 : 0;
}

int32_t haze_signal_take(int32_t signum) {
    if (!valid_signal_slot(signum))
        return 0;
    if (g_haze_signal_pending[signum] == 0)
        return 0;
    g_haze_signal_pending[signum] = 0;
    return 1;
}

int32_t haze_signal_raise(int32_t signum) {
    if (!valid_signal_slot(signum))
        return -1;
    return std::raise(signum) == 0 ? 0 : -1;
}

int64_t haze_process_spawn(const char* command) {
#if defined(_WIN32)
    (void)command;
    return -1;
#else
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        execl("/bin/sh", "sh", "-c", command ? command : "", (char*)nullptr);
        _exit(127);
    }
    return static_cast<int64_t>(pid);
#endif
}

int32_t haze_process_wait(int64_t pid) {
#if defined(_WIN32)
    (void)pid;
    return -1;
#else
    int status = 0;
    if (waitpid(static_cast<pid_t>(pid), &status, 0) < 0)
        return -1;
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    if (WIFSIGNALED(status))
        return 128 + WTERMSIG(status);
    return -1;
#endif
}

int32_t haze_process_kill(int64_t pid, int32_t signal_number) {
#if defined(_WIN32)
    (void)pid;
    (void)signal_number;
    return -1;
#else
    return kill(static_cast<pid_t>(pid), signal_number);
#endif
}

static int g_argc = 0;
static char** g_argv = nullptr;

void haze_set_args(int32_t argc, char** argv) {
    g_argc = argc;
    g_argv = argv;
}

int32_t haze_argc(void) {
    return g_argc;
}

const char* haze_arg(int32_t index) {
    if (index < 0 || index >= g_argc || !g_argv)
        return nullptr;
    return g_argv[index];
}

namespace {

struct DefineEntry {
    char* name;
    char* value;
};

DefineEntry* g_defines = nullptr;
size_t g_define_count = 0;
size_t g_define_cap = 0;

char* copy_cstr(const char* text) {
    size_t len = std::strlen(text);
    char* out = static_cast<char*>(std::malloc(len + 1));
    if (!out)
        return nullptr;
    std::memcpy(out, text, len + 1);
    return out;
}

char* copy_str(const char* text) {
    uint64_t len = str_len(text);
    char* out = static_cast<char*>(std::malloc(static_cast<size_t>(len) + 1));
    if (!out)
        return nullptr;
    if (len)
        std::memcpy(out, str_data(text), static_cast<size_t>(len));
    out[len] = '\0';
    return out;
}

} // namespace

void haze_define(const char* name, const char* value) {
    if (!name || !value)
        return;
    for (size_t i = 0; i < g_define_count; i++) {
        if (std::strcmp(g_defines[i].name, str_data(name)) == 0) {
            char* copy = copy_str(value);
            if (!copy)
                return;
            std::free(g_defines[i].value);
            g_defines[i].value = copy;
            return;
        }
    }
    if (g_define_count == g_define_cap) {
        size_t cap = g_define_cap ? g_define_cap * 2 : 8;
        DefineEntry* next =
            static_cast<DefineEntry*>(std::realloc(g_defines, cap * sizeof(DefineEntry)));
        if (!next)
            return;
        g_defines = next;
        g_define_cap = cap;
    }
    char* name_copy = copy_str(name);
    char* value_copy = copy_str(value);
    if (!name_copy || !value_copy) {
        std::free(name_copy);
        std::free(value_copy);
        return;
    }
    g_defines[g_define_count].name = name_copy;
    g_defines[g_define_count].value = value_copy;
    g_define_count++;
}

const char* haze_define_get(const char* name) {
    if (!name)
        return nullptr;
    for (size_t i = 0; i < g_define_count; i++) {
        if (std::strcmp(g_defines[i].name, name) == 0)
            return g_defines[i].value;
    }
    return nullptr;
}

int32_t haze_define_emit(const char* name, const char* value) {
    if (!name || !value)
        return 1;
    const char* path = haze_define_get("HAZE_BUILD_DEFINES");
    if (!path || !*path)
        return 1;
    std::FILE* out = std::fopen(path, "ab");
    if (!out)
        return 1;
    size_t name_len = std::strlen(name);
    size_t value_len = std::strlen(value);
    bool ok =
        std::fwrite(name, 1, name_len, out) == name_len && std::fwrite("\0", 1, 1, out) == 1 &&
        std::fwrite(value, 1, value_len, out) == value_len && std::fwrite("\0", 1, 1, out) == 1;
    if (std::fclose(out) != 0)
        ok = false;
    return ok ? 0 : 1;
}

struct FmtBuilder {
    char* data = nullptr;
    size_t len = 0;
    size_t cap = 0;
};

struct FmtSpec {
    char fill = ' ';
    char align = '<';
    bool zero = false;
    int width = 0;
    int precision = -1;
    char type = 0;
};

static void haze_fmt_reserve(FmtBuilder* b, size_t extra) {
    if (extra > static_cast<size_t>(-1) - b->len - 1)
        std::abort();
    size_t needed = b->len + extra + 1;
    if (needed <= b->cap)
        return;
    size_t cap = b->cap ? b->cap : 64;
    while (cap < needed) {
        if (cap > static_cast<size_t>(-1) / 2)
            std::abort();
        cap *= 2;
    }
    char* data = static_cast<char*>(std::realloc(b->data, cap));
    if (!data)
        std::abort();
    b->data = data;
    b->cap = cap;
}

static void haze_fmt_append_n(FmtBuilder* b, const char* text, size_t len) {
    haze_fmt_reserve(b, len);
    if (len)
        std::memcpy(b->data + b->len, text, len);
    b->len += len;
}

static FmtSpec haze_parse_fmt_spec(const char* spec) {
    FmtSpec out;
    if (!spec)
        return out;
    size_t n = static_cast<size_t>(str_len(spec));
    spec = str_data(spec);
    size_t i = 0;
    auto align = [](char c) { return c == '<' || c == '^' || c == '>'; };
    if (i + 1 < n && align(spec[i + 1])) {
        out.fill = spec[i];
        out.align = spec[i + 1];
        i += 2;
    } else if (i < n && align(spec[i])) {
        out.align = spec[i++];
    }
    if (i < n && spec[i] == '0') {
        out.zero = true;
        out.align = '>';
        i++;
    }
    int width = 0;
    while (i < n && std::isdigit(static_cast<unsigned char>(spec[i]))) {
        width = width * 10 + (spec[i++] - '0');
        if (width > 65536)
            width = 65536;
    }
    out.width = width;
    if (i < n && spec[i] == '.') {
        i++;
        int precision = 0;
        while (i < n && std::isdigit(static_cast<unsigned char>(spec[i])))
            precision = precision * 10 + (spec[i++] - '0');
        out.precision = precision;
    }
    if (i < n)
        out.type = spec[i];
    return out;
}

static void haze_fmt_padded(FmtBuilder* b, const char* value, size_t len, const FmtSpec& spec,
                            bool numeric) {
    if (spec.width <= 0 || static_cast<int>(len) >= spec.width) {
        haze_fmt_append_n(b, value, len);
        return;
    }
    size_t pad = static_cast<size_t>(spec.width) - len;
    char fill[1] = {spec.fill};
    if (numeric && spec.zero) {
        if (len > 0 && value[0] == '-') {
            haze_fmt_append_n(b, "-", 1);
            for (size_t k = 0; k < pad; k++)
                haze_fmt_append_n(b, "0", 1);
            haze_fmt_append_n(b, value + 1, len - 1);
        } else {
            for (size_t k = 0; k < pad; k++)
                haze_fmt_append_n(b, "0", 1);
            haze_fmt_append_n(b, value, len);
        }
        return;
    }
    if (spec.align == '>') {
        for (size_t k = 0; k < pad; k++)
            haze_fmt_append_n(b, fill, 1);
        haze_fmt_append_n(b, value, len);
    } else if (spec.align == '^') {
        size_t left = pad / 2;
        size_t right = pad - left;
        for (size_t k = 0; k < left; k++)
            haze_fmt_append_n(b, fill, 1);
        haze_fmt_append_n(b, value, len);
        for (size_t k = 0; k < right; k++)
            haze_fmt_append_n(b, fill, 1);
    } else {
        haze_fmt_append_n(b, value, len);
        for (size_t k = 0; k < pad; k++)
            haze_fmt_append_n(b, fill, 1);
    }
}

static size_t haze_format_uint(unsigned long long value, int base, bool upper, char* buffer,
                               size_t cap) {
    const char* lower = "0123456789abcdef";
    const char* upper_digits = "0123456789ABCDEF";
    const char* digits = upper ? upper_digits : lower;
    if (value == 0) {
        if (cap)
            buffer[0] = '0';
        return 1;
    }
    char tmp[65];
    size_t at = sizeof(tmp);
    while (value) {
        tmp[--at] = digits[value % static_cast<unsigned>(base)];
        value /= static_cast<unsigned>(base);
    }
    size_t n = sizeof(tmp) - at;
    if (n > cap)
        n = cap;
    std::memcpy(buffer, tmp + at, n);
    return n;
}

static void haze_fmt_int(FmtBuilder* b, long long value, bool is_signed, const FmtSpec& spec) {
    int base = 10;
    if (spec.type == 'x' || spec.type == 'X')
        base = 16;
    else if (spec.type == 'b')
        base = 2;
    else if (spec.type == 'o')
        base = 8;
    unsigned long long magnitude;
    bool negative = false;
    if (is_signed && value < 0) {
        negative = true;
        magnitude = 0ULL - static_cast<unsigned long long>(value);
    } else {
        magnitude = static_cast<unsigned long long>(value);
    }
    char buffer[80];
    size_t at = 0;
    if (negative)
        buffer[at++] = '-';
    at += haze_format_uint(magnitude, base, spec.type == 'X', buffer + at, sizeof(buffer) - at);
    haze_fmt_padded(b, buffer, at, spec, true);
}

static void haze_fmt_float(FmtBuilder* b, double value, const FmtSpec& spec) {
    char pattern[16];
    char type = spec.type ? spec.type : 'g';
    int precision = spec.precision >= 0 ? spec.precision : 6;
    if (type == 'f')
        std::snprintf(pattern, sizeof(pattern), "%%.%df", precision);
    else if (type == 'e')
        std::snprintf(pattern, sizeof(pattern), "%%.%de", precision);
    else
        std::snprintf(pattern, sizeof(pattern), "%%.%dg", precision);
    char buffer[16384];
    int n = std::snprintf(buffer, sizeof(buffer), pattern, value);
    if (n < 0)
        return;
    if (static_cast<size_t>(n) >= sizeof(buffer))
        n = static_cast<int>(sizeof(buffer) - 1);
    haze_fmt_padded(b, buffer, static_cast<size_t>(n), spec, true);
}

void* haze_fmt_new(void) {
    FmtBuilder* b = static_cast<FmtBuilder*>(std::malloc(sizeof(FmtBuilder)));
    if (!b)
        std::abort();
    b->data = nullptr;
    b->len = 0;
    b->cap = 0;
    return b;
}

void haze_fmt_text(void* handle, const char* text, uint64_t len) {
    FmtBuilder* b = static_cast<FmtBuilder*>(handle);
    haze_fmt_append_n(b, str_data(text), static_cast<size_t>(len));
}

void haze_fmt_i64(void* handle, int64_t value, const char* spec) {
    haze_fmt_int(static_cast<FmtBuilder*>(handle), value, true, haze_parse_fmt_spec(spec));
}

void haze_fmt_u64(void* handle, uint64_t value, const char* spec) {
    haze_fmt_int(static_cast<FmtBuilder*>(handle), static_cast<long long>(value), false,
                 haze_parse_fmt_spec(spec));
}

void haze_fmt_bool(void* handle, int32_t value, const char* spec) {
    FmtBuilder* b = static_cast<FmtBuilder*>(handle);
    const char* text = value ? "true" : "false";
    haze_fmt_padded(b, text, std::strlen(text), haze_parse_fmt_spec(spec), false);
}

void haze_fmt_f64(void* handle, double value, const char* spec) {
    haze_fmt_float(static_cast<FmtBuilder*>(handle), value, haze_parse_fmt_spec(spec));
}

void haze_fmt_str(void* handle, const char* value, const char* spec) {
    FmtBuilder* b = static_cast<FmtBuilder*>(handle);
    haze_fmt_padded(b, str_data(value), static_cast<size_t>(str_len(value)),
                    haze_parse_fmt_spec(spec), false);
}

void haze_fmt_rune(void* handle, uint32_t value, const char* spec) {
    FmtBuilder* b = static_cast<FmtBuilder*>(handle);
    FmtSpec parsed = haze_parse_fmt_spec(spec);
    if (parsed.type == 'x' || parsed.type == 'X' || parsed.type == 'b' || parsed.type == 'o' ||
        parsed.type == 'u') {
        if (parsed.type == 'u')
            parsed.type = 0;
        haze_fmt_int(b, value, false, parsed);
        return;
    }
    char bytes[4];
    size_t n = 0;
    if (value < 0x80) {
        bytes[n++] = static_cast<char>(value);
    } else if (value < 0x800) {
        bytes[n++] = static_cast<char>(0xc0 | (value >> 6));
        bytes[n++] = static_cast<char>(0x80 | (value & 0x3f));
    } else if (value < 0x10000) {
        bytes[n++] = static_cast<char>(0xe0 | (value >> 12));
        bytes[n++] = static_cast<char>(0x80 | ((value >> 6) & 0x3f));
        bytes[n++] = static_cast<char>(0x80 | (value & 0x3f));
    } else {
        bytes[n++] = static_cast<char>(0xf0 | (value >> 18));
        bytes[n++] = static_cast<char>(0x80 | ((value >> 12) & 0x3f));
        bytes[n++] = static_cast<char>(0x80 | ((value >> 6) & 0x3f));
        bytes[n++] = static_cast<char>(0x80 | (value & 0x3f));
    }
    haze_fmt_padded(b, bytes, n, parsed, false);
}

void haze_fmt_enum(void* handle, uint32_t tag, const char** names, uint32_t count,
                   const char* spec) {
    FmtBuilder* b = static_cast<FmtBuilder*>(handle);
    const char* name = tag < count && names[tag] ? names[tag] : empty_str();
    haze_fmt_padded(b, str_data(name), static_cast<size_t>(str_len(name)),
                    haze_parse_fmt_spec(spec), false);
}

const char* haze_fmt_finish(void* handle) {
    FmtBuilder* b = static_cast<FmtBuilder*>(handle);
    haze_fmt_reserve(b, 0);
    b->data[b->len] = '\0';
    const char* result = alloc_str(b->len);
    if (b->len)
        std::memcpy(str_data_mut(const_cast<char*>(result)), b->data, static_cast<size_t>(b->len));
    std::free(b->data);
    std::free(b);
    return result;
}

void haze_print_bool(int32_t value) {
    std::fputs(value ? "true\n" : "false\n", stdout);
}

void haze_print_str(const char* value) {
    uint64_t len = str_len(value);
    if (len)
        std::fwrite(str_data(value), 1, static_cast<size_t>(len), stdout);
    std::fputc('\n', stdout);
}

void haze_test_ok(const char* name) {
    print_test_line(str_data(name), true);
}

void haze_test_fail(const char* name) {
    print_test_line(str_data(name), false);
}

void haze_panic(const char* message) {
    std::fprintf(stderr, "haze: %s\n", message ? message : "panic");
    std::fflush(stderr);
    std::exit(1);
}

void haze_panic_str(const char* message) {
    haze_panic(str_data(message));
}

} // extern "C"
