#include "tt.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <initializer_list>
#include <optional>

using namespace zugzwang;

namespace {

using Entry = TranspositionTable::Entry;

constexpr Key kKey = 0x9e3779b97f4a7c15;
constexpr int kBucketSize = TranspositionTable::kBucketSize;
// 1 MB holds 2^14 buckets, so keys this far apart share a bucket.
constexpr Key kBucketStride = (1 << 20) / (kBucketSize * sizeof(Entry));

constexpr Key sharer(int i) {
    return kKey + i * kBucketStride;
}

Entry found(const TranspositionTable& tt, Key key) {
    std::optional<Entry> entry = tt.probe(key);
    REQUIRE(entry);
    return *entry;
}

} // namespace

TEST_CASE("a probe returns what was stored under the same key", "[tt]") {
    TranspositionTable tt(1);
    tt.store(kKey, -31990, 7, kLowerBound, Move(kE2, kE4));
    Entry entry = found(tt, kKey);
    CHECK(entry.score == -31990);
    CHECK(entry.depth == 7);
    CHECK(entry.bound == kLowerBound);
    CHECK(entry.move == Move(kE2, kE4));
    CHECK_FALSE(tt.probe(kKey + 1));
}

TEST_CASE("a probe finds a position in any slot of its bucket", "[tt]") {
    TranspositionTable tt(1);
    for (int i = 0; i < kBucketSize; ++i)
        tt.store(sharer(i), 10 * i, i + 1, kExactBound, kNoMove);
    for (int i = 0; i < kBucketSize; ++i) {
        CAPTURE(i);
        CHECK(found(tt, sharer(i)).score == 10 * i);
    }
    CHECK_FALSE(tt.probe(sharer(kBucketSize)));
}

TEST_CASE("a key that only shares the bucket misses, and evicting for it keeps no move", "[tt]") {
    TranspositionTable tt(1);
    for (int i = 0; i < kBucketSize; ++i)
        tt.store(sharer(i), 50, i + 1, kExactBound, Move(kE2, kE4));
    CHECK_FALSE(tt.probe(sharer(4)));

    tt.store(sharer(4), -50, 1, kUpperBound, kNoMove);
    Entry entry = found(tt, sharer(4));
    CHECK(entry.score == -50);
    // The move belonged to the evicted position, so it goes with it.
    CHECK(entry.move == kNoMove);
}

TEST_CASE("storing a position already in its bucket updates its own entry", "[tt]") {
    TranspositionTable tt(1);
    SECTION("with slots still empty") {
        tt.store(sharer(0), 0, 5, kExactBound, kNoMove);
        tt.store(sharer(1), 10, 2, kExactBound, kNoMove);
        tt.store(sharer(1), 20, 3, kExactBound, kNoMove);
        CHECK(found(tt, sharer(1)).score == 20);
    }
    SECTION("with the bucket full") {
        // The updated position is the deepest, so a second entry for it would evict another.
        constexpr std::array kDepths{1, 2, 10, 4};
        for (int i = 0; i < kBucketSize; ++i)
            tt.store(sharer(i), 0, kDepths[i], kExactBound, kNoMove);
        tt.store(sharer(2), 77, 12, kLowerBound, kNoMove);
        Entry entry = found(tt, sharer(2));
        CHECK(entry.score == 77);
        CHECK(entry.depth == 12);
        for (int i = 0; i < kBucketSize; ++i)
            CHECK(tt.probe(sharer(i)));
    }
}

TEST_CASE("a store with no move keeps the move already stored for the position", "[tt]") {
    TranspositionTable tt(1);
    tt.store(sharer(0), 0, 1, kExactBound, Move(kG1, kF3));
    tt.store(sharer(1), 0, 1, kExactBound, Move(kB1, kC3));
    tt.store(sharer(2), 50, 3, kExactBound, Move(kE2, kE4));
    tt.store(sharer(2), -20, 5, kUpperBound, kNoMove);
    Entry entry = found(tt, sharer(2));
    CHECK(entry.score == -20);
    CHECK(entry.depth == 5);
    CHECK(entry.bound == kUpperBound);
    CHECK(entry.move == Move(kE2, kE4));

    tt.store(sharer(2), 80, 6, kLowerBound, Move(kD2, kD4));
    CHECK(found(tt, sharer(2)).move == Move(kD2, kD4));
}

TEST_CASE("a much shallower bound keeps this search's entry for the position", "[tt]") {
    TranspositionTable tt(1);
    tt.store(kKey, 100, 10, kLowerBound, Move(kE2, kE4));
    tt.store(kKey, -5, 6, kUpperBound, Move(kD2, kD4));
    Entry entry = found(tt, kKey);
    CHECK(entry.depth == 10);
    CHECK(entry.score == 100);
    CHECK(entry.move == Move(kE2, kE4));

    // Within three plies of it, a bound replaces it.
    tt.store(kKey, -5, 7, kUpperBound, kNoMove);
    CHECK(found(tt, kKey).depth == 7);

    // An exact score replaces it however shallow.
    tt.store(kKey, 0, 12, kLowerBound, kNoMove);
    tt.store(kKey, 30, 2, kExactBound, Move(kD2, kD4));
    CHECK(found(tt, kKey).depth == 2);

    // So does any bound, once the entry is from an earlier search.
    tt.store(kKey, 0, 12, kLowerBound, kNoMove);
    tt.newSearch();
    tt.store(kKey, -5, 1, kUpperBound, kNoMove);
    CHECK(found(tt, kKey).depth == 1);
}

TEST_CASE("a new position replaces the shallowest entry of a full bucket", "[tt]") {
    TranspositionTable tt(1);
    constexpr std::array kDepths{5, 7, 2, 3};
    for (int i = 0; i < kBucketSize; ++i)
        tt.store(sharer(i), 0, kDepths[i], kExactBound, kNoMove);
    tt.store(sharer(4), 0, 1, kExactBound, kNoMove);
    CHECK_FALSE(tt.probe(sharer(2)));
    for (int i : {0, 1, 3, 4})
        CHECK(tt.probe(sharer(i)));
}

TEST_CASE("a new position takes an empty slot before evicting any entry", "[tt]") {
    TranspositionTable tt(1);
    // Depth 0 from an earlier search is the least valuable an entry can be.
    tt.store(sharer(0), 0, 0, kNoBound, Move(kE2, kE4));
    tt.newSearch();
    for (int i = 1; i < kBucketSize; ++i)
        tt.store(sharer(i), 0, 1, kExactBound, kNoMove);
    CHECK(found(tt, sharer(0)).move == Move(kE2, kE4));
}

TEST_CASE("entries from earlier searches are replaced first, however deep", "[tt]") {
    TranspositionTable tt(1);
    tt.store(sharer(0), 0, 30, kExactBound, kNoMove);
    tt.store(sharer(1), 0, 20, kExactBound, kNoMove);
    tt.newSearch();
    // Empty slots go before either.
    tt.store(sharer(2), 0, 3, kExactBound, kNoMove);
    tt.store(sharer(3), 0, 4, kExactBound, kNoMove);
    CHECK(found(tt, sharer(0)).depth == 30);
    CHECK(found(tt, sharer(1)).depth == 20);

    tt.store(sharer(4), 0, 1, kExactBound, kNoMove);
    CHECK_FALSE(tt.probe(sharer(1)));
    CHECK(found(tt, sharer(0)).depth == 30);
    tt.store(sharer(5), 0, 2, kExactBound, kNoMove);
    CHECK_FALSE(tt.probe(sharer(0)));

    // Every entry is now from this search, so depth decides.
    tt.store(sharer(6), 0, 5, kExactBound, kNoMove);
    CHECK_FALSE(tt.probe(sharer(4)));
    for (int i : {2, 3, 5, 6})
        CHECK(tt.probe(sharer(i)));
}

TEST_CASE("clear empties every slot and restarts the generation", "[tt]") {
    TranspositionTable tt(1);
    for (int i = 0; i < kBucketSize; ++i)
        tt.store(sharer(i), 50, 3, kExactBound, Move(kE2, kE4));
    tt.newSearch();
    tt.newSearch();
    tt.clear();
    for (int i = 0; i < kBucketSize; ++i)
        CHECK_FALSE(tt.probe(sharer(i)));

    TranspositionTable fresh(1);
    fresh.store(kKey, 50, 3, kExactBound, kNoMove);
    tt.store(kKey, 50, 3, kExactBound, kNoMove);
    CHECK(found(tt, kKey).generation == found(fresh, kKey).generation);
}
