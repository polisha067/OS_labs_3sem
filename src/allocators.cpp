#include "allocators.hpp"

#include <bit>
#include <new>
#include <stdexcept>

namespace {
constexpr std::size_t alignment = alignof(std::max_align_t);

std::size_t blockSize(unsigned order) { return std::size_t{1} << order; }
} // namespace

FirstFit::FirstFit(void *memory, std::size_t bytes) {
    bytes -= bytes % alignment;
    if (bytes >= sizeof(Block) + alignment) {
        head_ = new (memory) Block{bytes, nullptr};
    }
}

void *FirstFit::alloc(std::size_t bytes) {
    if (bytes == 0 || bytes > std::numeric_limits<std::size_t>::max() -
                                  sizeof(Block) - alignment) {
        return nullptr;
    }
    const std::size_t needed =
        sizeof(Block) + (bytes + alignment - 1) / alignment * alignment;
    Block *previous = nullptr;
    Block *block = head_;
    while (block && block->size < needed) {
        previous = block;
        block = block->next;
    }
    if (!block) {
        return nullptr;
    }

    Block *next = block->next;
    const std::size_t remaining = block->size - needed;
    if (remaining >= sizeof(Block) + alignment) {
        auto *tail = reinterpret_cast<std::byte *>(block) + needed;
        next = new (tail) Block{remaining, next};
        block->size = needed;
    }
    if (previous) {
        previous->next = next;
    } else {
        head_ = next;
    }
    return block + 1;
}

void FirstFit::free(void *pointer) {
    if (!pointer) {
        return;
    }
    auto *block = static_cast<Block *>(pointer) - 1;
    auto *address = reinterpret_cast<std::byte *>(block);
    Block *previous = nullptr;
    Block *current = head_;
    while (current && reinterpret_cast<std::byte *>(current) < address) {
        previous = current;
        current = current->next;
    }
    block->next = current;
    if (previous) {
        previous->next = block;
    } else {
        head_ = block;
    }
    if (block->next &&
        address + block->size == reinterpret_cast<std::byte *>(block->next)) {
        block->size += block->next->size;
        block->next = block->next->next;
    }
    if (previous &&
        reinterpret_cast<std::byte *>(previous) + previous->size == address) {
        previous->size += block->size;
        previous->next = block->next;
    }
}

Buddy::Buddy(void *memory, std::size_t bytes)
    : memory_(static_cast<std::byte *>(memory)) {
    if (!std::has_single_bit(bytes) || bytes < blockSize(minOrder)) {
        throw std::invalid_argument(
            "Buddy requires a power-of-two arena of at least 64 bytes");
    }
    maxOrder_ = static_cast<unsigned>(std::bit_width(bytes) - 1);
    add(0, maxOrder_);
}

void Buddy::add(std::size_t offset, unsigned order) {
    Block *&head = lists_[order];
    auto *block = new (memory_ + offset) Block{order, true, nullptr, head};
    if (head) {
        head->previous = block;
    }
    head = block;
}

void Buddy::remove(Block *block) {
    if (block->previous) {
        block->previous->next = block->next;
    } else {
        lists_[block->order] = block->next;
    }
    if (block->next) {
        block->next->previous = block->previous;
    }
}

void *Buddy::alloc(std::size_t bytes) {
    if (bytes == 0 || bytes > blockSize(maxOrder_) - sizeof(Block)) {
        return nullptr;
    }
    unsigned order = minOrder;
    while (blockSize(order) < bytes + sizeof(Block)) {
        ++order;
    }
    unsigned available = order;
    while (available <= maxOrder_ && !lists_[available]) {
        ++available;
    }
    if (available > maxOrder_) {
        return nullptr;
    }
    Block *block = lists_[available];
    const auto offset = static_cast<std::size_t>(
        reinterpret_cast<std::byte *>(block) - memory_);
    remove(block);
    while (available > order) {
        --available;
        add(offset + blockSize(available), available);
    }
    block = new (memory_ + offset) Block{order, false, nullptr, nullptr};
    return block + 1;
}

void Buddy::free(void *pointer) {
    if (!pointer) {
        return;
    }
    auto *block = static_cast<Block *>(pointer) - 1;
    unsigned order = block->order;
    auto offset = static_cast<std::size_t>(
        reinterpret_cast<std::byte *>(block) - memory_);
    while (order < maxOrder_) {
        const std::size_t other = offset ^ blockSize(order);
        auto *twin = reinterpret_cast<Block *>(memory_ + other);
        if (!twin->available || twin->order != order) {
            break;
        }
        remove(twin);
        if (other < offset) {
            offset = other;
        }
        ++order;
    }
    add(offset, order);
}
