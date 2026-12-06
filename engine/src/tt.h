#pragma once

#include "move.h"
#include "types.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <tuple>
#include <vector>

namespace zugzwang {

// Exact sets both bits, so a test for either bound also accepts an exact score.
enum Bound : std::uint8_t { kNoBound, kUpperBound, kLowerBound, kExactBound };

inline constexpr std::size_t kHashMegabytes = 64;

class TranspositionTable {
  public:
    struct Entry {
        Key key = 0;
        std::int16_t score = 0;
        std::uint8_t depth = 0;
        Bound bound = kNoBound;
        Move move = kNoMove;
        // The search that last wrote it, counted modulo 256 since the last clear.
        std::uint8_t generation = 0;
    };
    static constexpr int kBucketSize = 4;

    // Rounded down to a power of two buckets, so the bucket is the low bits of the key.
    explicit TranspositionTable(std::size_t megabytes)
        : buckets_(std::bit_floor(megabytes * 1024 * 1024 / sizeof(Bucket))) {}

    // The full key is stored, so positions that only share a bucket are never confused.
    std::optional<Entry> probe(Key key) const {
        for (const Entry& entry : buckets_[index(key)].entries)
            if (entry.key == key) return entry;
        return std::nullopt;
    }

    // A new position takes an empty slot, else the shallowest entry, earlier searches' first.
    void store(Key key, int score, int depth, Bound bound, Move move) {
        auto& entries = buckets_[index(key)].entries;
        auto value = [&](const Entry& e) {
            return std::tuple(e.key != 0, e.generation == generation_, e.depth);
        };
        Entry* replace = &entries[0];
        for (Entry& entry : entries) {
            if (entry.key == key) {
                replace = &entry;
                break;
            }
            if (value(entry) < value(*replace)) replace = &entry;
        }

        if (replace->key == key) {
            // A bound much shallower than this search's entry would discard more than it adds.
            if (bound != kExactBound && replace->generation == generation_ &&
                depth < replace->depth - kOverwriteMargin)
                return;
            // A node that failed low found no best move, so the one known for its position stays.
            if (move == kNoMove) move = replace->move;
        }
        *replace = {key, std::int16_t(score), std::uint8_t(depth), bound, move, generation_};
    }

    void newSearch() { ++generation_; }

    void clear() {
        std::ranges::fill(buckets_, Bucket{});
        generation_ = 0;
    }

  private:
    static constexpr int kOverwriteMargin = 3;

    // Four entries fill a cache line, and the alignment keeps each bucket within one.
    struct alignas(64) Bucket {
        std::array<Entry, kBucketSize> entries;
    };
    static_assert(sizeof(Entry) == 16 && sizeof(Bucket) == 64);

    std::size_t index(Key key) const { return key & (buckets_.size() - 1); }

    std::vector<Bucket> buckets_;
    std::uint8_t generation_ = 0;
};

} // namespace zugzwang
