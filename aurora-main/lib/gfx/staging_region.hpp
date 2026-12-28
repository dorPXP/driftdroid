#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

namespace aurora::gfx {

// What one frame appends to one of the shared GPU buffers (vertices, uniforms, indices, storage).
//
// The bytes go straight into mapped upload memory. The first segment is a slice of the frame's own staging buffer, sized
// for an ordinary frame. A frame that needs more continues in extra segments, each a buffer of its own, instead of every
// phone reserving the worst case for every frame in flight. Offsets stay consecutive across segments (merged draws rely
// on that), and one allocation never spans two segments, so callers can write through a plain pointer.
template <typename Buffer>
class StagingRegion {
public:
  struct Segment {
    Buffer buffer{};          // empty: the frame's own staging buffer
    uint64_t sourceOffset = 0; // of `base` inside that buffer
    uint8_t* data = nullptr;
    size_t base = 0; // offset in the GPU buffer; a multiple of 4
    size_t capacity = 0;
  };

  void begin(uint8_t* data, size_t capacity, uint64_t sourceOffset, size_t limit) {
    m_segments.clear();
    m_unmapped.clear();
    m_segments.push_back({.sourceOffset = sourceOffset, .data = data, .base = 0, .capacity = capacity});
    m_size = 0;
    m_limit = limit;
  }

  void release() noexcept {
    m_segments.clear();
    m_unmapped.clear();
    m_size = 0;
    m_limit = 0;
  }

  [[nodiscard]] size_t size() const noexcept { return m_size; }
  [[nodiscard]] size_t limit() const noexcept { return m_limit; }
  [[nodiscard]] bool fits(size_t length) const noexcept { return m_size + length <= m_limit; }
  [[nodiscard]] const std::vector<Segment>& segments() const noexcept { return m_segments; }

  // End of what `segments()[index]` holds, as an offset in the GPU buffer. Not rounded up for the last one.
  [[nodiscard]] size_t segment_end(size_t index) const noexcept {
    return index + 1 < m_segments.size() ? m_segments[index + 1].base : m_size;
  }

  // Memory for the next `length` bytes. `makeSegment(bytes)` returns {buffer, mapped pointer} for an extra segment.
  // The process ends if the hard limit is passed or the memory cannot be mapped, as an overfull staging buffer always
  // did. Between frames the bytes go to ordinary memory that nothing uploads.
  template <typename MakeSegment>
  uint8_t* append(size_t length, MakeSegment&& makeSegment) {
    if (m_segments.empty()) [[unlikely]] {
      m_unmapped.resize(m_size + length);
      return m_unmapped.data() + std::exchange(m_size, m_size + length);
    }
    if (!fits(length)) {
      std::abort();
    }
    const Segment& last = m_segments.back();
    size_t at = m_size - last.base;
    uint8_t* data = last.data;
    if (at + length > last.capacity) [[unlikely]] {
      // Copies between GPU buffers work in multiples of 4, so up to 3 bytes move into the new segment.
      const size_t base = m_size & ~size_t{3};
      const size_t carried = m_size - base;
      const size_t bytes = std::min(std::bit_ceil(std::max(length + carried, kMinExtraSegment)), align4(m_limit));
      auto [buffer, mapped] = makeSegment(bytes);
      if (mapped == nullptr || bytes < length + carried) {
        std::abort();
      }
      std::memcpy(mapped, last.data + (base - last.base), carried);
      m_segments.push_back({.buffer = std::move(buffer), .data = mapped, .base = base, .capacity = bytes});
      data = mapped;
      at = carried;
    }
    m_size += length;
    return data + at;
  }

  // Memory of an earlier allocation, by its offset.
  [[nodiscard]] uint8_t* at(size_t offset) noexcept {
    if (m_segments.empty()) {
      return m_unmapped.data() + offset;
    }
    for (auto it = m_segments.rbegin(); it != m_segments.rend(); ++it) {
      if (offset >= it->base) {
        return it->data + (offset - it->base);
      }
    }
    return nullptr;
  }

private:
  static constexpr size_t kMinExtraSegment = 512 * 1024;
  static constexpr size_t align4(size_t value) noexcept { return (value + 3) & ~size_t{3}; }

  std::vector<Segment> m_segments;
  std::vector<uint8_t> m_unmapped;
  size_t m_size = 0;
  size_t m_limit = 0;
};

// The size to use from now on after a frame needed `used` bytes: a power of two with a quarter to spare, never smaller
// than before and never above `limit`.
inline uint64_t grown_staging_size(uint64_t current, uint64_t used, uint64_t limit) noexcept {
  if (used <= current) {
    return current;
  }
  return std::min(std::max(current, std::bit_ceil(used + used / 4)), limit);
}

} // namespace aurora::gfx
