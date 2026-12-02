#include "hazert.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

} // namespace

int main() {
    haze_runtime_init();

    /* A descriptor with two managed pointer fields. */
    static const uint32_t offsets[] = {8, 16};
    uint32_t parent_type = haze_register_type(32, 2, offsets);

    void* child = haze_alloc_slow(16, 0);
    void* parent = haze_alloc_slow(16, parent_type);
    check(child && parent, "allocation");
    *reinterpret_cast<void**>(static_cast<unsigned char*>(parent) + 8) = child;

    void* root = parent;
    haze_root_add(&root);
    haze_gc_collect();
    haze_gc_verify();
    check(haze_gc_object_alive(parent), "parent kept by global root");
    check(haze_gc_object_alive(child), "child traced through descriptor");

    haze_root_remove(&root);
    parent = nullptr;
    child = nullptr;
    haze_gc_collect();
    haze_gc_verify();

    /* Medium object. */
    void* medium = haze_alloc_slow(4000, 0);
    check(medium != nullptr, "medium allocation");
    root = medium;
    haze_root_add(&root);
    haze_gc_collect();
    check(haze_gc_object_alive(medium), "medium object survives");
    haze_root_remove(&root);

    /* Large object space. */
    void* large = haze_alloc_large(10000, 0);
    check(large != nullptr, "large allocation");
    root = large;
    haze_root_add(&root);
    haze_gc_collect();
    check(haze_gc_object_alive(large), "large object survives");
    haze_root_remove(&root);
    haze_gc_collect();
    check(!haze_gc_object_alive(large), "large object reclaimed");

    /* Shadow-stack frame. */
    void* slot[1] = {nullptr};
    static const uint32_t root_offsets[] = {0};
    HazeRootMap map = {1, 24, root_offsets};
    HazeRootFrame frame = {nullptr, &map, slot};
    slot[0] = haze_alloc_slow(64, 0);
    haze_root_enter(&frame);
    haze_gc_collect();
    haze_gc_verify();
    check(haze_gc_object_alive(slot[0]), "object kept by root frame");
    haze_root_leave(&frame);
    haze_gc_collect();
    check(!haze_gc_object_alive(slot[0]), "object collected after root leave");

    /* M2: roots from another attached mutator and safepoint rendezvous. */
    {
        static const uint32_t thread_offsets[] = {0};
        HazeRootMap thread_map = {1, 24, thread_offsets};
        void* thread_slot[1] = {nullptr};
        HazeRootFrame thread_frame = {nullptr, &thread_map, thread_slot};
        std::atomic<bool> ready{false};
        std::atomic<bool> stop{false};

        std::thread worker([&] {
            haze_thread_attach();
            thread_slot[0] = haze_alloc_slow(64, 0);
            haze_root_enter(&thread_frame);
            ready.store(true, std::memory_order_release);
            while (!stop.load(std::memory_order_acquire))
                haze_gc_poll();
            haze_root_leave(&thread_frame);
            haze_thread_detach();
        });

        while (!ready.load(std::memory_order_acquire))
            std::this_thread::yield();

        for (int i = 0; i < 10; i++) {
            haze_gc_collect();
            check(haze_gc_object_alive(thread_slot[0]), "object kept by other mutator root");
        }

        stop.store(true, std::memory_order_release);
        worker.join();
        void* detached = thread_slot[0];
        thread_slot[0] = nullptr;
        haze_gc_collect();
        check(!haze_gc_object_alive(detached), "object collected after other mutator detach");
    }

    /* M5: pinned object in a native region survives while the thread is parked. */
    {
        std::atomic<bool> ready{false};
        std::atomic<bool> release{false};
        void* pinned_object = nullptr;

        std::thread worker([&] {
            haze_thread_attach();
            pinned_object = haze_alloc_slow(64, 0);
            haze_pin(pinned_object);
            haze_native_enter();
            ready.store(true, std::memory_order_release);
            while (!release.load(std::memory_order_acquire))
                std::this_thread::yield();
            haze_native_exit();
            haze_unpin(pinned_object);
            haze_thread_detach();
        });

        while (!ready.load(std::memory_order_acquire))
            std::this_thread::yield();

        haze_gc_collect();
        haze_gc_verify();
        check(haze_gc_object_alive(pinned_object), "pinned native object survived collection");

        release.store(true, std::memory_order_release);
        worker.join();
        void* detached = pinned_object;
        pinned_object = nullptr;
        haze_gc_collect();
        check(!haze_gc_object_alive(detached), "unpinned native object reclaimed");
    }

    /* Epoch wraparound smoke test. */
    void* stable = haze_alloc_slow(32, 0);
    root = stable;
    haze_root_add(&root);
    for (int i = 0; i < 300; i++) {
        haze_gc_collect();
        if (!haze_gc_object_alive(stable)) {
            check(false, "stable object survived epoch wrap");
            break;
        }
    }
    haze_root_remove(&root);
    haze_gc_collect();
    check(!haze_gc_object_alive(stable), "stable object reclaimed");

    if (failures) {
        std::fprintf(stderr, "%d runtime test(s) failed\n", failures);
        return 1;
    }
    std::puts("runtime tests passed");
    return 0;
}
