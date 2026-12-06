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

    /* List append grows in place and preserves existing elements. */
    {
        auto make_list = [](uint32_t capacity) {
            uint8_t* list = static_cast<uint8_t*>(
                haze_alloc_slow(8 + capacity * 4, 0));
            *reinterpret_cast<uint32_t*>(list + 8) = 0;
            *reinterpret_cast<uint32_t*>(list + 12) = capacity;
            return list;
        };
        auto list_len = [](void* list) {
            return *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(list) + 8);
        };
        auto list_at = [](void* list, uint32_t index) {
            return *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(list) + 16 +
                                                index * 4);
        };

        void* list = make_list(4);
        for (uint32_t i = 1; i <= 4; i++)
            list = haze_list_push(list, i, 4);
        check(list_len(list) == 4, "list push fills capacity");
        check(list_at(list, 0) == 1 && list_at(list, 3) == 4, "list push values");

        list = haze_list_push(list, 5, 4);
        check(list_len(list) == 5, "list push grows");
        check(list_at(list, 0) == 1 && list_at(list, 4) == 5,
              "list growth preserves values");

        void* extra = make_list(2);
        extra = haze_list_push(extra, 6, 4);
        extra = haze_list_push(extra, 7, 4);
        list = haze_list_extend(list, extra, 4);
        check(list_len(list) == 7, "list extend length");
        check(list_at(list, 0) == 1 && list_at(list, 6) == 7,
              "list extend values");

        void* self = make_list(3);
        for (uint32_t i = 1; i <= 3; i++)
            self = haze_list_push(self, i, 4);
        self = haze_list_extend(self, self, 4);
        check(list_len(self) == 6, "list self extend length");
        check(list_at(self, 0) == 1 && list_at(self, 3) == 1 &&
                  list_at(self, 5) == 3,
              "list self extend values");
    }

    /* Concatenating empty strings stays zero-length and does not write to the
       shared immutable empty string. */
    {
        static const struct {
            uint64_t header;
            uint64_t length;
            char terminator;
        } empty_literal = {0, 0, 0};
        const char* empty =
            reinterpret_cast<const char*>(&empty_literal);
        const char* joined = haze_str_concat(empty, empty);
        check(haze_str_len(joined) == 0, "empty string concatenation");
    }

    if (failures) {
        std::fprintf(stderr, "%d runtime test(s) failed\n", failures);
        return 1;
    }
    std::puts("runtime tests passed");
    return 0;
}
