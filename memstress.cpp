// main.cpp
// Visual Studio 2022 compatible memory stress / bit-flip detector
// Build: Console App, C++20, x64 or ARM64

#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <thread>
#include <atomic>
#include <mutex>
#include <chrono>

struct Options {
    size_t allocMB = 65536;   // default to 64 GB memory stress size
    size_t allocReserve = 256;// minimal physical reserved
    int threads = 0;          // 0 = auto
    int seconds = 300;
};

struct Shared {
    size_t allocMB = 4096; // default memory size
    uint64_t* buffer = nullptr;
    size_t words = 0;

    std::atomic<uint64_t> errors{ 0 };
    std::atomic<bool> stop{ false };

    std::mutex logLock;
    FILE* log = nullptr;
};

static uint64_t expected(uint64_t index, uint64_t pass, uint64_t seed) {
    // Deterministic pattern: address + pass + seed
    uint64_t v = index ^ (pass * 0x9E3779B97F4A7C15ULL) ^ seed;
    v ^= v >> 33;
    v *= 0xff51afd7ed558ccdULL;
    v ^= v >> 33;
    return v;
}

static void worker(int tid, int tcount, Shared* sh, uint64_t seed) {
    // split the memory range divided evenly amoung all threads
    // for example, if 8 threads, split 8BG memory allocations into 8 banks
    // 0 ~ 1 GB: thread 0
    // 1 ~ 2 GB: thread 1
    // 2 ~ 3 GB: thread 2
    // 3 ~ 4 GB: thread 3
    // 4 ~ 5 GB: thread 4
    // 5 ~ 6 GB: thread 5
    // 6 ~ 7 GB: thread 6
    // 7 ~ 8 GB: thread 7
    size_t start = (sh->words * tid) / tcount;
    size_t end = (sh->words * (tid + 1)) / tcount;

    uint64_t pass = 0;
    // 
    printf("  Thread : [%.2d] %d threads, 0x%llu seed\n", tid, tcount, seed);
    printf("         : %.04llu ~ %.04llu MB\n", (sh->allocMB * tid)/tcount, (sh->allocMB * (tid + 1)) / tcount);
    while (!sh->stop.load(std::memory_order_relaxed)) {
        // Write phase
        for (size_t i = start; i < end; ++i) {
            sh->buffer[i] = expected(i, pass, seed);
        }

        FlushProcessWriteBuffers();

        // Verify phase
        for (size_t i = start; i < end; ++i) {
            uint64_t exp = expected(i, pass, seed);
            uint64_t got = sh->buffer[i];

            if (got != exp) {
                sh->errors.fetch_add(1, std::memory_order_relaxed);

                std::lock_guard<std::mutex> g(sh->logLock);
                std::fprintf(
                    sh->log,
                    "BIT FLIP: pass=%llu index=%zu exp=0x%016llx got=0x%016llx diff=0x%016llx\n",
                    (unsigned long long)pass,
                    i,
                    (unsigned long long)exp,
                    (unsigned long long)got,
                    (unsigned long long)(exp ^ got)
                );
                std::fflush(sh->log);
            }
        }

        pass++;
    }
}

int main(int argc, char** argv) {
    Options opt;

    if (argc > 1) opt.allocMB = std::strtoull(argv[1], nullptr, 0);
    if (argc > 2) opt.seconds = std::atoi(argv[2]);

    SYSTEM_INFO si{};
    GetSystemInfo(&si);

    if (opt.threads <= 0)
        opt.threads = (int)si.dwNumberOfProcessors;
    //
    /* 
    typedef struct _MEMORYSTATUSEX {
    DWORD dwLength;
    DWORD dwMemoryLoad;
    DWORDLONG ullTotalPhys;
    DWORDLONG ullAvailPhys;
    DWORDLONG ullTotalPageFile;
    DWORDLONG ullAvailPageFile;
    DWORDLONG ullTotalVirtual;
    DWORDLONG ullAvailVirtual;
    DWORDLONG ullAvailExtendedVirtual;
    } MEMORYSTATUSEX, * LPMEMORYSTATUSEX;
    */ 
    //
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms))
    {
        return 0;
    }
    size_t ullTotalPhysMB = ms.ullTotalPhys / (1024 * 1024);
    size_t ullAvialPhysMB = ms.ullAvailPhys / (1024 * 1024);
    printf("MEMORYSTATUSEX.ullTotalPhys      : %.06llu MB\n", ullTotalPhysMB);
    printf("MEMORYSTATUSEX.ullAvailPhys      : %.06llu MB\n", ullAvialPhysMB);
    // if round to the maximize allcMB is it's over physical memory available
    if (opt.allocMB > ullAvialPhysMB)
    {
        size_t tempAvailPhysMB = (ullAvialPhysMB - opt.allocReserve);
        printf("tempAvailPhysMB                  : %.06llu MB\n", tempAvailPhysMB);
        tempAvailPhysMB -= (tempAvailPhysMB % opt.threads);
        printf("tempAvailPhysMB round up         : %.06llu MB\n", tempAvailPhysMB);
        printf("memory allocation per thread     : %.06llu MB\n", tempAvailPhysMB/opt.threads);
        opt.allocMB = tempAvailPhysMB;
    }
    
    // Total bytes of memory allocations
    size_t bytes = opt.allocMB * 1024ULL * 1024ULL;
    // Total uint64_t (8-bytes) from memory allocations
    size_t words = bytes / sizeof(uint64_t);

    printf("MemStress (VS2022)\n");
    printf("  Memory : %zu MB\n", opt.allocMB);
    printf("  Byte   : %zu Bytes\n", bytes);
    printf("  Threads: %d\n", opt.threads);
    printf("  Time   : %d sec\n\n", opt.seconds);

    uint64_t* buffer = (uint64_t*)VirtualAlloc(
        nullptr,
        bytes,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_READWRITE
    );

    if (!buffer) {
        printf("VirtualAlloc failed (GLE=%lu)\n", GetLastError());
        return 1;
    }

    // Touch pages
    for (size_t i = 0; i < words; i += 4096 / sizeof(uint64_t))
        buffer[i] = 0;

    Shared sh{};
    sh.allocMB = opt.allocMB;
    sh.buffer = buffer;
    sh.words = words;
    errno_t err = fopen_s(&(sh.log), "memstress_errors.log", "w");

    if (!sh.log) {
        printf("Failed to open log file\n");
        return 1;
    }

    uint64_t seed = GetTickCount64() ^ (uint64_t)GetCurrentProcessId();

    std::vector<std::thread> workers;
    for (int i = 0; i < opt.threads; ++i)
        workers.emplace_back(worker, i, opt.threads, &sh, seed);

    auto start = std::chrono::steady_clock::now();

    while (true) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        auto now = std::chrono::steady_clock::now();
        auto elapse = std::chrono::duration_cast<std::chrono::seconds>(now - start).count();
        if (elapse >= opt.seconds)
            break;
        
        printf("Errors so far: %llu, %llu seconds\r", (unsigned long long)sh.errors.load(), elapse+1);
    }

    sh.stop.store(true);
    for (auto& t : workers) t.join();

    printf("\nDONE\nTotal Errors: %llu\n",
        (unsigned long long)sh.errors.load());

    fclose(sh.log);
    VirtualFree(buffer, 0, MEM_RELEASE);
    return 0;
}