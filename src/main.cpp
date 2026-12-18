#include "allocators.hpp"

#include <sys/mman.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
constexpr std::size_t arenaSize = 1 << 20;
constexpr std::size_t slots = 2048;
constexpr int repetitions = 20;
using Clock = std::chrono::steady_clock;
using Nanoseconds = std::chrono::duration<double, std::nano>;

class Arena {
public:
    Arena() : memory_(mmap(nullptr, arenaSize, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)) {
        if (memory_ == MAP_FAILED) {
            throw std::runtime_error(std::strerror(errno));
        }
        // Загружаем страницы до начала замеров
        auto* bytes = static_cast<volatile unsigned char*>(memory_);
        for (std::size_t i = 0; i < arenaSize; ++i) {
            bytes[i] = 0;
        }
    }

    ~Arena() {
        if (munmap(memory_, arenaSize) == -1) {
            std::cerr << "munmap: " << std::strerror(errno) << '\n';
        }
    }

    void* data() const {
        return memory_;
    }

private:
    void* memory_;
};

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template<class Allocator>
void checkAllocator() {
    Arena arena;
    Allocator allocator(arena.data(), arenaSize);
    require(!allocator.alloc(0), "zero-size request");
    require(!allocator.alloc(arenaSize), "oversized request");
    require(!allocator.alloc(SIZE_MAX), "overflow request");
    allocator.free(nullptr);

    std::vector<void*> blocks;
    for (std::size_t i = 0; i < slots; ++i) {
        void* block = allocator.alloc(250);
        if (!block) {
            break;
        }
        require(reinterpret_cast<std::uintptr_t>(block) % alignof(std::max_align_t) == 0,
                "misaligned block");
        std::memset(block, static_cast<int>(i % 251), 250);
        blocks.push_back(block);
    }
    require(blocks.size() > 2, "too few allocated blocks");
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        auto* bytes = static_cast<unsigned char*>(blocks[i]);
        for (int j = 0; j < 250; ++j) {
            require(bytes[j] == i % 251, "overlapping allocations");
        }
    }
    for (std::size_t parity = 0; parity < 2; ++parity) {
        for (std::size_t i = parity; i < blocks.size(); i += 2) {
            allocator.free(blocks[i]);
        }
    }
    void* whole = allocator.alloc(arenaSize - 64);
    require(whole != nullptr, "free blocks did not merge");
    require(!allocator.alloc(64), "exhaustion");
    allocator.free(whole);
}

struct Result {
    double allocNs = 0;
    double freeNs = 0;
    std::size_t requests = 0;
    std::size_t successes = 0;
    std::size_t frees = 0;
    std::size_t peak = 0;
};

template<class Allocator>
void allocateBlocks(Allocator& allocator, const std::vector<std::size_t>& sizes,
                    std::vector<void*>& blocks, std::size_t step, Result& result) {
    const auto start = Clock::now();
    for (std::size_t i = 0; i < slots; i += step) {
        blocks[i] = allocator.alloc(sizes[i]);
    }
    result.allocNs += Nanoseconds(Clock::now() - start).count();

    for (std::size_t i = 0; i < slots; i += step) {
        ++result.requests;
        if (blocks[i]) {
            ++result.successes;
        }
    }
}

template<class Allocator>
void freeBlocks(Allocator& allocator, std::vector<void*>& blocks, std::size_t step,
                std::vector<void*>& toFree, Result& result) {
    toFree.clear();
    for (std::size_t i = 0; i < slots; i += step) {
        if (blocks[i]) {
            toFree.push_back(blocks[i]);
            blocks[i] = nullptr;
        }
    }

    const auto start = Clock::now();
    for (void* block : toFree) {
        allocator.free(block);
    }
    result.freeNs += Nanoseconds(Clock::now() - start).count();
    result.frees += toFree.size();
}

std::size_t usedBytes(const std::vector<void*>& blocks,
                      const std::vector<std::size_t>& firstSizes,
                      const std::vector<std::size_t>& evenSizes) {
    std::size_t bytes = 0;
    for (std::size_t i = 0; i < slots; ++i) {
        if (blocks[i]) {
            bytes += (i % 2 == 0 ? evenSizes : firstSizes)[i];
        }
    }
    return bytes;
}

template<class Allocator>
Result measure(const std::vector<std::size_t>& firstSizes,
               const std::vector<std::size_t>& refillSizes = {}) {
    Arena arena;
    Allocator allocator(arena.data(), arenaSize);
    Result result;
    std::vector<void*> blocks(slots);
    std::vector<void*> toFree;
    toFree.reserve(slots);

    for (int repeat = 0; repeat < repetitions; ++repeat) {
        allocateBlocks(allocator, firstSizes, blocks, 1, result);
        result.peak = std::max(result.peak, usedBytes(blocks, firstSizes, firstSizes));

        if (!refillSizes.empty()) {
            // Освобождаем чётные позиции и выделяем на них блоки новых размеров
            freeBlocks(allocator, blocks, 2, toFree, result);
            allocateBlocks(allocator, refillSizes, blocks, 2, result);
            result.peak = std::max(result.peak, usedBytes(blocks, firstSizes, refillSizes));
        }

        freeBlocks(allocator, blocks, 1, toFree, result);
    }
    return result;
}

void print(std::string_view scenario, std::string_view allocator, const Result& result) {
    std::cout << "| " << scenario << " | " << allocator
              << " | " << result.requests << " | " << result.successes
              << " | " << 100.0 * result.peak / arenaSize
              << " | " << result.allocNs / result.requests
              << " | " << result.freeNs / result.frees << " |\n";
}
}

int main() {
    try {
        checkAllocator<FirstFit>();
        checkAllocator<Buddy>();
        std::cout << "Проверки аллокаторов пройдены\n\n";

        std::vector<std::size_t> uniform(slots, 250);
        std::vector<std::size_t> mixed(slots);
        std::vector<std::size_t> refill(slots);
        std::mt19937 engine(15);
        for (std::size_t& size : mixed) {
            size = 16 + engine() % 1009;
        }

        for (std::size_t& size : refill) {
            size = 16 + engine() % 1009;
        }

        std::cout << std::fixed << std::setprecision(3);
        std::cout << "| Нагрузка | Аллокатор | Запросы | Успехи | Использование, % "
                     "| alloc, нс/запрос | free, нс/блок |\n"
                     "|---|---|---:|---:|---:|---:|---:|\n";
        print("250 байт", "First Fit", measure<FirstFit>(uniform));
        print("250 байт", "Buddy", measure<Buddy>(uniform));
        print("16–1024 байта", "First Fit", measure<FirstFit>(mixed, refill));
        print("16–1024 байта", "Buddy", measure<Buddy>(mixed, refill));
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
