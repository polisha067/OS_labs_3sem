#pragma once

#include <array>
#include <cstddef>
#include <limits>

class FirstFit {
  public:
    FirstFit(void *memory, std::size_t bytes);
    void *alloc(std::size_t bytes);
    void free(void *pointer);

  private:
    struct alignas(std::max_align_t) Block {
        std::size_t size;
        Block *next;
    };

    Block *head_ = nullptr;
};

class Buddy {
  public:
    Buddy(void *memory, std::size_t bytes);
    void *alloc(std::size_t bytes);
    void free(void *pointer);

  private:
    struct alignas(std::max_align_t) Block {
        unsigned order;
        bool available;
        Block *previous;
        Block *next;
    };

    static constexpr unsigned levels = std::numeric_limits<std::size_t>::digits;
    static constexpr unsigned minOrder = 6;
    static_assert(sizeof(Block) < (std::size_t{1} << minOrder));

    void add(std::size_t offset, unsigned order);
    void remove(Block *block);

    std::byte *memory_;
    unsigned maxOrder_ = 0;
    std::array<Block *, levels> lists_{};
};
