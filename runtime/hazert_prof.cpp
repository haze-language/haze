#include "hazert.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <new>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach/mach_time.h>
#endif

namespace {

struct ProfEntry {
    char* name = nullptr;
    std::atomic<uint64_t> calls{0};
    std::atomic<uint64_t> nanos{0};
};

struct ProfCall {
    uint32_t id = 0;
    uint64_t start = 0;
};

struct ProfState {
    bool active;
    char* output;
    uint64_t start;
    ProfEntry** entries;
    size_t count;
    size_t capacity;
};

ProfState g_prof = {};
constexpr size_t kProfMaxDepth = 4096;
thread_local ProfCall g_prof_stack[kProfMaxDepth];
thread_local size_t g_prof_depth = 0;
thread_local uint32_t g_prof_overflow = 0;

uint64_t prof_now_ns() {
#if defined(_WIN32)
    static uint64_t frequency = 0;
    if (frequency == 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        frequency = static_cast<uint64_t>(f.QuadPart);
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<uint64_t>(static_cast<long double>(now.QuadPart) * 1000000000.0L /
                                 static_cast<long double>(frequency));
#elif defined(__APPLE__)
    static mach_timebase_info_data_t info = {};
    if (info.denom == 0)
        mach_timebase_info(&info);
    uint64_t ticks = mach_absolute_time();
    return ticks * static_cast<uint64_t>(info.numer) / static_cast<uint64_t>(info.denom);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
#endif
}

char* prof_copy(const char* data, size_t len) {
    char* copy = static_cast<char*>(std::malloc(len + 1));
    if (!copy)
        return nullptr;
    if (len)
        std::memcpy(copy, data, len);
    copy[len] = '\0';
    return copy;
}

std::FILE* prof_open(const char* path) {
#if defined(_WIN32)
    int wide_len = MultiByteToWideChar(CP_UTF8, 0, path, -1, nullptr, 0);
    if (wide_len <= 0)
        return nullptr;
    wchar_t* wide = static_cast<wchar_t*>(std::malloc(sizeof(wchar_t) * wide_len));
    if (!wide)
        return nullptr;
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, wide_len);
    std::FILE* out = _wfopen(wide, L"wb");
    std::free(wide);
    return out;
#else
    return std::fopen(path, "wb");
#endif
}

void prof_dump() {
    if (!g_prof.active || !g_prof.output)
        return;
    std::FILE* out = prof_open(g_prof.output);
    if (!out)
        return;
    const char magic[8] = {'H', 'Z', 'P', 'R', 'O', 'F', '0', '1'};
    uint64_t duration = prof_now_ns() - g_prof.start;
    uint64_t count = static_cast<uint64_t>(g_prof.count);
    std::fwrite(magic, 1, sizeof(magic), out);
    std::fwrite(&duration, sizeof(duration), 1, out);
    std::fwrite(&count, sizeof(count), 1, out);
    for (size_t i = 0; i < g_prof.count; i++) {
        ProfEntry* entry = g_prof.entries ? g_prof.entries[i] : nullptr;
        uint32_t id = static_cast<uint32_t>(i);
        uint32_t name_len =
            entry && entry->name ? static_cast<uint32_t>(std::strlen(entry->name)) : 0;
        uint64_t calls = entry ? entry->calls.load(std::memory_order_relaxed) : 0;
        uint64_t nanos = entry ? entry->nanos.load(std::memory_order_relaxed) : 0;
        std::fwrite(&id, sizeof(id), 1, out);
        std::fwrite(&name_len, sizeof(name_len), 1, out);
        std::fwrite(&calls, sizeof(calls), 1, out);
        std::fwrite(&nanos, sizeof(nanos), 1, out);
        if (name_len)
            std::fwrite(entry->name, 1, name_len, out);
    }
    std::fclose(out);
}

void prof_start(const char* path) {
    if (g_prof.active)
        return;
    if (path && !g_prof.output) {
        const char* data = haze_str_data(path);
        g_prof.output = prof_copy(data, static_cast<size_t>(haze_str_len(path)));
    }
    g_prof.start = prof_now_ns();
    g_prof.active = true;
    std::atexit(prof_dump);
}

void prof_register(uint32_t id, const char* name) {
    if (!g_prof.active)
        return;
    if (id >= g_prof.capacity) {
        size_t capacity = g_prof.capacity ? g_prof.capacity : 16;
        while (capacity <= id)
            capacity *= 2;
        ProfEntry** next =
            static_cast<ProfEntry**>(std::realloc(g_prof.entries, capacity * sizeof(ProfEntry*)));
        if (!next)
            return;
        std::memset(next + g_prof.capacity, 0,
                    (capacity - g_prof.capacity) * sizeof(ProfEntry*));
        g_prof.entries = next;
        g_prof.capacity = capacity;
    }
    if (id >= g_prof.count)
        g_prof.count = static_cast<size_t>(id) + 1;
    if (g_prof.entries[id])
        return;
    ProfEntry* entry = static_cast<ProfEntry*>(std::malloc(sizeof(ProfEntry)));
    if (!entry)
        return;
    new (entry) ProfEntry();
    if (name) {
        const char* data = haze_str_data(name);
        entry->name = prof_copy(data, static_cast<size_t>(haze_str_len(name)));
    }
    g_prof.entries[id] = entry;
}

void prof_enter(uint32_t id) {
    if (!g_prof.active)
        return;
    if (g_prof_depth >= kProfMaxDepth) {
        g_prof_overflow++;
        return;
    }
    g_prof_stack[g_prof_depth++] = ProfCall{id, prof_now_ns()};
}

void prof_leave(uint32_t id) {
    if (!g_prof.active)
        return;
    if (g_prof_overflow) {
        g_prof_overflow--;
        return;
    }
    if (g_prof_depth == 0)
        return;
    uint64_t end = prof_now_ns();
    ProfCall call = g_prof_stack[--g_prof_depth];
    while (call.id != id && g_prof_depth > 0)
        call = g_prof_stack[--g_prof_depth];
    if (call.id != id)
        return;
    if (call.id < g_prof.count) {
        ProfEntry* entry = g_prof.entries[call.id];
        if (entry) {
            entry->calls.fetch_add(1, std::memory_order_relaxed);
            entry->nanos.fetch_add(end - call.start, std::memory_order_relaxed);
        }
    }
}

} // namespace

extern "C" {

void haze_prof_start(const char* path) {
    prof_start(path);
}

void haze_prof_register(uint32_t id, const char* name) {
    prof_register(id, name);
}

void haze_prof_enter(uint32_t id) {
    prof_enter(id);
}

void haze_prof_leave(uint32_t id) {
    prof_leave(id);
}

} // extern "C"
