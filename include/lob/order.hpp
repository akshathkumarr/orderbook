#pragma once

#include <cassert>
#include <cstddef>
#include <memory>
#include <vector>

#include "lob/types.hpp"

namespace lob {

struct PriceLevel;

// A resting order. Orders at the same price form an intrusive doubly linked
// list, so cancelling an order from the middle of a queue is O(1) once the
// order has been found through the id index. No separate list nodes, no
// extra allocations.
struct Order {
    OrderId     id        = 0;
    Side        side      = Side::Buy;
    Price       price     = 0;
    Quantity    remaining = 0;
    SeqNum      seq       = 0;  // arrival sequence; defines time priority
    Order*      prev      = nullptr;
    Order*      next      = nullptr;
    PriceLevel* level     = nullptr;
};

// All orders resting at one price, in time priority (head = oldest).
struct PriceLevel {
    Price         price     = 0;
    Quantity      total_qty = 0;
    std::uint32_t count     = 0;
    Order*        head      = nullptr;
    Order*        tail      = nullptr;

    explicit PriceLevel(Price p) noexcept : price(p) {}

    bool empty() const noexcept { return head == nullptr; }

    void push_back(Order* o) noexcept {
        o->level = this;
        o->prev  = tail;
        o->next  = nullptr;
        if (tail) {
            tail->next = o;
        } else {
            head = o;
        }
        tail = o;
        total_qty += o->remaining;
        ++count;
    }

    void erase(Order* o) noexcept {
        assert(o->level == this);
        if (o->prev) o->prev->next = o->next; else head = o->next;
        if (o->next) o->next->prev = o->prev; else tail = o->prev;
        total_qty -= o->remaining;
        --count;
        o->prev = o->next = nullptr;
        o->level = nullptr;
    }
};

// Fixed-size object pool with an intrusive free list. After warm-up, adding
// and removing orders never touches the general-purpose allocator, which
// removes malloc/free from the hot path and its tail-latency spikes.
class OrderPool {
public:
    explicit OrderPool(std::size_t chunk_size = 4096) : chunk_size_(chunk_size) {}

    OrderPool(const OrderPool&)            = delete;
    OrderPool& operator=(const OrderPool&) = delete;

    Order* acquire() {
        if (!free_) grow();
        Order* o = free_;
        free_    = o->next;
        *o       = Order{};
        ++live_;
        return o;
    }

    void release(Order* o) noexcept {
        o->next = free_;
        free_   = o;
        --live_;
    }

    void reserve(std::size_t n) {
        while (capacity_ < n) grow();
    }

    std::size_t live() const noexcept { return live_; }
    std::size_t capacity() const noexcept { return capacity_; }

private:
    void grow() {
        auto chunk = std::make_unique<Order[]>(chunk_size_);
        for (std::size_t i = 0; i < chunk_size_; ++i) {
            chunk[i].next = free_;
            free_         = &chunk[i];
        }
        chunks_.push_back(std::move(chunk));
        capacity_ += chunk_size_;
    }

    std::size_t                           chunk_size_;
    std::vector<std::unique_ptr<Order[]>> chunks_;
    Order*                                free_     = nullptr;
    std::size_t                           live_     = 0;
    std::size_t                           capacity_ = 0;
};

}  // namespace lob
