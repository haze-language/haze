#ifndef XYZRT_H
#define XYZRT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct XyzRootMap {
    uint32_t count;
    uint32_t frame_size;
    const uint32_t* offsets;
} XyzRootMap;

typedef struct XyzRootFrame {
    struct XyzRootFrame* previous;
    const XyzRootMap* descriptor;
    void** slots;
} XyzRootFrame;

/* Collector entry points.  All of these use the C ABI. */
void xyz_runtime_init(void);
void* xyz_alloc_slow(uint32_t payload_size, uint32_t type_id);
void* xyz_alloc_large(uint32_t payload_size, uint32_t type_id);
uint32_t xyz_type_for_size(uint32_t total_size);
uint32_t xyz_register_type(uint32_t total_size, uint32_t pointer_count,
                           const uint32_t* pointer_offsets);

void xyz_gc_poll(void);
void xyz_gc_request(void);
void xyz_gc_collect(void);
void xyz_gc_verify(void);
int xyz_gc_object_alive(void* object);

void xyz_thread_attach(void);
void xyz_thread_detach(void);

void xyz_root_enter(XyzRootFrame* frame);
void xyz_root_leave(XyzRootFrame* frame);
void xyz_root_add(void** slot);
void xyz_root_remove(void** slot);

void xyz_native_enter(void);
void xyz_native_exit(void);
void xyz_pin(void* object);
void xyz_unpin(void* object);
void xyz_wb(void* object, void** slot, void* value);

/* Small runtime used by generated programs. */
void xyz_print_i32(int32_t value);
void xyz_print_i64(int64_t value);
void xyz_print_bool(int32_t value);
void xyz_print_str(const char* value);
void xyz_panic(const char* message);

#ifdef __cplusplus
}
#endif

#endif
