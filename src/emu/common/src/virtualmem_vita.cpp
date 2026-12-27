#include <psp2/kernel/sysmem.h>
#include <unordered_map>
#include <mutex>
#include <limits>
#include <common/virtualmem.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

namespace eka2l1::common {
    static constexpr std::size_t VITA_PAGE_SIZE = 4096;


    static constexpr std::size_t SYS_THRESHOLD = 1024 * 1024;

    static std::mutex blocks_mutex;
    static std::unordered_map<void *, SceUID> system_blocks;

    static void memory_trace(const char *event,
                             std::size_t size,
                             int result) {
        SceKernelFreeMemorySizeInfo info{};
        info.size = sizeof(info);

        int status = sceKernelGetFreeMemorySize(&info);

        if (FILE *f = fopen("ux0:data/eka2l1/core.log", "a")) {
            fprintf(f,
                "[RAM] %s size=%lu result=0x%08x query=%d user=%d KiB cdram=%d KiB phycont=%d KiB\n",
                event,
                static_cast<unsigned long>(size),
                static_cast<unsigned>(result),
                status,
                info.size_user / 1024,
                info.size_cdram / 1024,
                info.size_phycont / 1024);
            const auto heap = mallinfo();
            fprintf(f,
                "[HEAP] arena=%lu KiB used=%lu KiB free=%lu KiB\\n",
                (unsigned long)(heap.arena / 1024),
                (unsigned long)(heap.uordblks / 1024),
                (unsigned long)(heap.fordblks / 1024));
            fclose(f);
        }
    }

    void *map_memory(const std::size_t size) {
        if (size > std::numeric_limits<std::size_t>::max()
                   - VITA_PAGE_SIZE)
            return nullptr;

        const std::size_t aligned = size
            ? (size + VITA_PAGE_SIZE - 1) & ~(VITA_PAGE_SIZE - 1)
            : VITA_PAGE_SIZE;

        if (aligned >= SYS_THRESHOLD) {
            const bool use_cdram = aligned >= 32 * 1024 * 1024;

            const std::size_t block_size = use_cdram
                ? (aligned + 0x3FFFF) & ~std::size_t(0x3FFFF)
                : aligned;

            SceUID uid = sceKernelAllocMemBlock(
                "EKA2L1Guest",
                use_cdram
                    ? SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW
                    : SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
                block_size,
                nullptr
            );

            memory_trace(
                use_cdram ? "CDRAM allocation" : "USER_RW allocation",
                block_size, uid);

            if (uid >= 0) {
                void *base = nullptr;
                int result = sceKernelGetMemBlockBase(uid, &base);

                if (result >= 0 && base) {
                    bool registered = false;

                    try {
                        std::lock_guard<std::mutex> lock(blocks_mutex);
                        registered = system_blocks.emplace(base, uid).second;
                    } catch (...) {
                        registered = false;
                    }

                    if (registered) {
                        std::memset(base, 0, aligned);
                        memory_trace("Sysmem OK", aligned, uid);
                        return base;
                    }
                }

                sceKernelFreeMemBlock(uid);
            }

            memory_trace("Sysmem FAILED, trying heap", aligned, uid);
        }

        void *ptr = memalign(VITA_PAGE_SIZE, aligned);

        if (ptr) {
            std::memset(ptr, 0, aligned);

            if (aligned >= SYS_THRESHOLD)
                memory_trace("Heap fallback OK", aligned, 0);
        } else {
            memory_trace("Heap FAILED", aligned, -1);
        }

        return ptr;
    }

    bool unmap_memory(void *ptr, const std::size_t) {
        if (!ptr)
            return false;

        {
            std::lock_guard<std::mutex> lock(blocks_mutex);
            auto it = system_blocks.find(ptr);

            if (it != system_blocks.end()) {
                int result = sceKernelFreeMemBlock(it->second);

                if (result >= 0)
                    system_blocks.erase(it);

                return result >= 0;
            }
        }

        std::free(ptr);
        return true;
    }

    bool commit(void *ptr, const std::size_t, const prot) {
        return ptr != nullptr;
    }

    bool decommit(void *ptr, const std::size_t) {
        return ptr != nullptr;
    }

    bool change_protection(void *ptr, const std::size_t, const prot) {
        return ptr != nullptr;
    }

    int get_host_page_size() {
        return static_cast<int>(VITA_PAGE_SIZE);
    }

    void *map_file(const host_path &path, const prot, const std::size_t size, const bool) {
        const std::string p = path.utf8();
        FILE *f = std::fopen(p.c_str(), "rb");
        if (!f) {
            return nullptr;
        }
        std::size_t map_size = size;
        if (map_size == 0) {
            std::fseek(f, 0, SEEK_END);
            long len = std::ftell(f);
            std::fseek(f, 0, SEEK_SET);
            if (len <= 0) {
                std::fclose(f);
                return nullptr;
            }
            map_size = static_cast<std::size_t>(len);
        }
        void *buf = map_memory(map_size);
        if (!buf) {
            std::fclose(f);
            return nullptr;
        }
        std::fread(buf, 1, map_size, f);
        std::fclose(f);
        return buf;
    }

    bool unmap_file(void *ptr) {
        return unmap_memory(ptr, 0);
    }

    void *align_address_to_host_page(void *original) {
        const std::uintptr_t addr = reinterpret_cast<std::uintptr_t>(original);
        return reinterpret_cast<void *>(addr & ~(VITA_PAGE_SIZE - 1));
    }

    bool is_memory_wx_exclusive() {
        return true;
    }
}


namespace eka2l1::common {
    struct vita_jit_block {
        std::size_t size;
        SceUID uid;
    };

    static std::mutex jit_mutex;
    static std::unordered_map<void *, vita_jit_block> jit_blocks;

    void vita_jit_register(void *base, std::size_t size, SceUID uid) {
        std::lock_guard<std::mutex> lock(jit_mutex);
        jit_blocks[base] = {size, uid};

        if (FILE *f = fopen("ux0:data/eka2l1/core.log", "a")) {
            fprintf(f, "[JIT] Registered base=%p size=%lu uid=0x%08X\n",
                base, (unsigned long)size, (unsigned)uid);
            fclose(f);
        }
    }

    void vita_jit_unregister(void *base) {
        std::lock_guard<std::mutex> lock(jit_mutex);
        jit_blocks.erase(base);
    }

    void vita_jit_sync(void *start, std::size_t size) {
        if (!size)
            return;

        std::lock_guard<std::mutex> lock(jit_mutex);

        const auto addr = reinterpret_cast<std::uintptr_t>(start);

        for (const auto &entry : jit_blocks) {
            const auto base =
                reinterpret_cast<std::uintptr_t>(entry.first);

            if (addr < base)
                continue;

            const auto offset = addr - base;

            if (offset >= entry.second.size ||
                size > entry.second.size - offset)
                continue;

            int rc = sceKernelSyncVMDomain(
                entry.second.uid, start, size);

            if (rc >= 0)
                return;

            if (FILE *f = fopen("ux0:data/eka2l1/core.log", "a")) {
                fprintf(f,
                    "[JIT] Sync FAILED uid=0x%08X addr=%p size=%lu rc=0x%08X\n",
                    (unsigned)entry.second.uid, start,
                    (unsigned long)size, (unsigned)rc);
                fclose(f);
            }

            std::abort();
        }

        if (FILE *f = fopen("ux0:data/eka2l1/core.log", "a")) {
            fprintf(f, "[JIT] Unknown block addr=%p size=%lu\n",
                start, (unsigned long)size);
            fclose(f);
        }

        std::abort();
    }
}
