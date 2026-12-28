#include "../lib/gfx/staging_region.hpp"

#include <array>
#include <memory>
#include <numeric>

#include <gtest/gtest.h>

namespace {
using aurora::gfx::grown_staging_size;
using Region = aurora::gfx::StagingRegion<std::shared_ptr<std::vector<uint8_t>>>;

const auto makeSegment = [](size_t bytes) {
  auto buffer = std::make_shared<std::vector<uint8_t>>(bytes, uint8_t{0xEE});
  auto* const data = buffer->data();
  return std::pair{std::move(buffer), data};
};

// What the GPU buffer holds after the copies end_batch_impl encodes.
std::vector<uint8_t> uploaded(const Region& region, const std::vector<uint8_t>& staging) {
  std::vector<uint8_t> out(region.size() + 4, 0xCC);
  for (size_t i = 0; i < region.segments().size(); ++i) {
    const auto& segment = region.segments()[i];
    const size_t length = (region.segment_end(i) - segment.base + 3) & ~size_t{3};
    EXPECT_EQ(segment.base % 4, 0u);
    EXPECT_LE(length, segment.capacity);
    const uint8_t* const source = segment.buffer ? segment.buffer->data() : staging.data();
    std::copy_n(source + segment.sourceOffset, length, out.begin() + static_cast<std::ptrdiff_t>(segment.base));
  }
  out.resize(region.size());
  return out;
}

TEST(StagingRegion, OffsetsAndBytesStayConsecutiveAcrossSegments) {
  std::vector<uint8_t> staging(256, 0xDD);
  Region region;
  region.begin(staging.data() + 64, 128, 64, 4u << 20);
  std::vector<uint8_t> expected;
  uint8_t value = 0;
  // Odd lengths, so a segment is left at every alignment.
  for (const size_t length : {101u, 25u, 3u, 7u, 600'001u, 500'003u, 1u, 0u, 1'000'002u}) {
    const size_t offset = region.size();
    EXPECT_EQ(offset, expected.size());
    uint8_t* const data = region.append(length, makeSegment);
    for (size_t i = 0; i < length; ++i) {
      data[i] = ++value;
      expected.push_back(value);
    }
    if (length > 0) {
      EXPECT_EQ(region.at(offset), data);
    }
  }
  EXPECT_GT(region.segments().size(), 2u);
  EXPECT_EQ(uploaded(region, staging), expected);
}

TEST(StagingRegion, StaysInTheFrameBufferWhenItFits) {
  std::vector<uint8_t> staging(128);
  Region region;
  region.begin(staging.data(), 128, 0, 128);
  EXPECT_EQ(region.append(100, makeSegment), staging.data());
  EXPECT_TRUE(region.fits(28));
  EXPECT_FALSE(region.fits(29));
  EXPECT_EQ(region.append(28, makeSegment), staging.data() + 100);
  EXPECT_EQ(region.segments().size(), 1u);
}

TEST(StagingRegion, KeepsBytesWrittenBetweenFramesOutOfTheUpload) {
  Region region;
  *region.append(1, makeSegment) = 7;
  EXPECT_EQ(*region.at(0), 7);
  EXPECT_TRUE(region.segments().empty());
  std::vector<uint8_t> staging(16);
  region.begin(staging.data(), 16, 0, 16);
  EXPECT_EQ(region.size(), 0u);
}

TEST(StagingRegion, GrowsWithRoomToSpareUpToTheLimit) {
  EXPECT_EQ(grown_staging_size(1024, 1024, 8192), 1024u);
  EXPECT_EQ(grown_staging_size(1024, 1025, 8192), 2048u);
  EXPECT_EQ(grown_staging_size(1024, 2000, 8192), 4096u);
  EXPECT_EQ(grown_staging_size(1024, 7000, 8192), 8192u);
}
} // namespace
