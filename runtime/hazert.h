#ifndef HAZERT_H
#define HAZERT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HazeRootMap {
    uint32_t count;
    uint32_t frame_size;
    const uint32_t* offsets;
} HazeRootMap;

typedef struct HazeRootFrame {
    struct HazeRootFrame* previous;
    const HazeRootMap* descriptor;
    void** slots;
} HazeRootFrame;

/* Collector entry points.  All of these use the C ABI. */
void haze_runtime_init(void);
void haze_prof_start(const char* path);
void haze_prof_register(uint32_t id, const char* name);
void haze_prof_enter(uint32_t id);
void haze_prof_leave(uint32_t id);
void* haze_alloc_slow(uint32_t payload_size, uint32_t type_id);
void* haze_alloc_large(uint32_t payload_size, uint32_t type_id);
void* haze_alloc_typed(uint32_t payload_size, uint32_t pointer_count,
                       const uint32_t* pointer_offsets);
uint32_t haze_type_for_size(uint32_t total_size);
uint32_t haze_register_type(uint32_t total_size, uint32_t pointer_count,
                           const uint32_t* pointer_offsets);

void* haze_list_extend(void* dest, void* src, uint32_t stride);
void* haze_list_push(void* dest, uint64_t bits, uint32_t stride);
void* haze_list_extend_scan(void* dest, void* src, uint32_t stride, int32_t scan);
void* haze_list_push_scan(void* dest, uint64_t bits, uint32_t stride, int32_t scan);
void* haze_list_reserve(void* dest, uint64_t capacity, uint32_t stride, int32_t scan);
void* haze_list_resize(void* dest, uint64_t length, uint64_t bits, uint32_t stride, int32_t scan);
void haze_list_set_scan(void* list, int32_t scan);

void* haze_map_new(uint32_t value_scan, uint32_t key_scan);
void haze_map_put(void* map, uint64_t key, uint64_t value, uint32_t key_kind);
uint64_t haze_map_get(void* map, uint64_t key, uint32_t key_kind, int32_t* found);
uint64_t haze_map_remove(void* map, uint64_t key, uint32_t key_kind, int32_t* found);
int32_t haze_map_has(void* map, uint64_t key, uint32_t key_kind);
void* haze_map_keys(void* map, uint32_t stride, int32_t scan);
void* haze_map_values(void* map, uint32_t stride, int32_t scan);

void haze_gc_configure(uint32_t mode);
void haze_gc_poll(void);
void haze_gc_request(void);
void haze_gc_collect(void);
void haze_gc_verify(void);
int haze_gc_object_alive(void* object);

void haze_thread_attach(void);
void haze_thread_detach(void);
void* haze_thread_spawn(void* entry);
int32_t haze_thread_join(void* thread);
void haze_thread_sleep(int64_t milliseconds);
void haze_thread_yield(void);

int32_t haze_signal_watch(int32_t signum);
int32_t haze_signal_ignore(int32_t signum);
int32_t haze_signal_reset(int32_t signum);
int32_t haze_signal_pending(int32_t signum);
int32_t haze_signal_take(int32_t signum);
int32_t haze_signal_raise(int32_t signum);

void* haze_mutex_new(void);
void haze_mutex_lock(void* mutex);
void haze_mutex_unlock(void* mutex);
void haze_mutex_free(void* mutex);

void haze_root_enter(HazeRootFrame* frame);
void haze_root_leave(HazeRootFrame* frame);
void haze_root_add(void** slot);
void haze_root_remove(void** slot);

void haze_native_enter(void);
void haze_native_exit(void);
void haze_pin(void* object);
void haze_unpin(void* object);
void haze_wb(void* object, void** slot, void* value);

/* Small runtime used by generated programs. */
uint64_t haze_memo_get(void** slot, uint64_t key, int32_t* found);
void haze_memo_put(void** slot, uint64_t key, uint64_t value);

uint64_t haze_str_len(const char* value);
const char* haze_str_data(const char* value);
int32_t haze_str_cmp(const char* a, const char* b);
const char* haze_str_concat(const char* a, const char* b);
const char* haze_str_slice(const char* value, uint64_t start, uint64_t end);
const char* haze_str_builder_new(const char* init);
const char* haze_str_builder_append(const char* value, const char* suffix);
void* haze_bytes_from_ptr(const void* value, uint64_t len);

/* Growable native buffer used to receive data from C callbacks. */
void* haze_buf_new(void);
int32_t haze_buf_append(void* buffer, const void* data, uint64_t len);
uint64_t haze_buf_len(const void* buffer);
const void* haze_buf_data(const void* buffer);
void haze_buf_free(void* buffer);
void haze_print_i32(int32_t value);
void haze_print_i64(int64_t value);
void haze_print_bool(int32_t value);
void haze_print_str(const char* value);
void haze_test_ok(const char* name);
void haze_test_fail(const char* name);
void haze_panic(const char* message);
void haze_panic_str(const char* message);
void haze_define(const char* name, const char* value);
const char* haze_define_get(const char* name);
int32_t haze_define_emit(const char* name, const char* value);

#ifdef __cplusplus
}
#endif

#endif
