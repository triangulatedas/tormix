#pragma once
// Multi-producer queue drained in bulk by one consumer. A mutex is plenty at
// mixer event rates; swap for a lock-free queue if meters ever need it.

#include <mutex>
#include <utility>
#include <vector>

namespace tormix {

template <typename T>
class EventQueue {
 public:
  void push(T item) {
    std::scoped_lock lock(mutex_);
    items_.push_back(std::move(item));
  }

  void drainInto(std::vector<T>& out) {
    std::vector<T> taken;
    {
      std::scoped_lock lock(mutex_);
      taken.swap(items_);
    }
    for (auto& item : taken) out.push_back(std::move(item));
  }

 private:
  std::mutex mutex_;
  std::vector<T> items_;
};

}  // namespace tormix
