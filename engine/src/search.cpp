#include "search.h"

#include "eval.h"
#include "movegen.h"
#include "see.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <utility>

namespace zugzwang {

// Table entries keep scores in 16 bits and depths in 8.
static_assert(kMate <= INT16_MAX && kMaxPly <= UINT8_MAX);
// The history bonus is depth squared, and updatedHistory needs it within kMaxHistory.
static_assert(kMaxPly * kMaxPly <= kMaxHistory);

namespace {

using MoveScores = std::array<int, kMaxMoves>;
using Killers = std::array<Move, 2>;
// By side to move, from square and to square.
using History = std::array<std::array<std::array<int, 64>, 64>, 2>;
// By depth and move number, each capped at 63.
using ReductionTable = std::array<std::array<int, 64>, 64>;

// Logarithmic in both, so deep nodes and long move lists add reduction ever more slowly.
const ReductionTable kReductions = [] {
    ReductionTable table{};
    for (int depth = 1; depth < 64; ++depth)
        for (int move = 1; move < 64; ++move)
            table[depth][move] = static_cast<int>(0.75 + std::log(depth) * std::log(move) / 2.25);
    return table;
}();

constexpr int kAspirationDepth = 4;
constexpr int kAspirationMargin = 25;

constexpr int kSecondKillerScore = kMaxHistory + 1;
constexpr int kFirstKillerScore = kMaxHistory + 2;
constexpr int kNoisyScore = kMaxHistory + 3;
constexpr int kTtMoveScore = std::numeric_limits<int>::max();

// Neither a capture nor a queen promotion, so quiescence never searches it.
bool isQuiet(const Position& pos, Move m) {
    return pos.pieceOn(m.to()) == kNoPiece && m.flag() != kEnPassant && m.flag() != kPromoteQueen;
}

// MVV-LVA: the victim decides first, since 8 exceeds any attacker index.
int mvvLva(const Position& pos, Move m) {
    Piece victim = pos.pieceOn(m.to());
    int score = 0;
    if (victim != kNoPiece || m.flag() == kEnPassant) {
        PieceType type = victim == kNoPiece ? kPawn : typeOf(victim);
        score = 8 * (type + 1) - typeOf(pos.pieceOn(m.from()));
    }
    // Promoting gains about a queen, so it ranks with capturing one.
    if (m.flag() == kPromoteQueen) score += 8 * (kQueen + 1);
    return score;
}

// With only king and pawns, zugzwang is common enough that passing is no lower bound.
bool hasNonPawnMaterial(const Position& pos) {
    Color us = pos.sideToMove();
    return pos.pieces(us) != (pos.pieces(us, kPawn) | pos.pieces(us, kKing));
}

// Selection, not a full sort: after an early cutoff the remaining moves are never ordered.
Move pickNext(MoveList& moves, MoveScores& scores, int i) {
    int best = i;
    for (int j = i + 1; j < moves.size(); ++j)
        if (scores[j] > scores[best]) best = j;
    std::swap(moves[i], moves[best]);
    std::swap(scores[i], scores[best]);
    return moves[i];
}

struct Searcher {
    const SearchLimits& limits;
    TranspositionTable& tt;
    std::stop_token stop;
    Clock::time_point start = Clock::now();
    std::uint64_t nodes = 0;
    // Depth 1 always completes, so a position with a legal move always gets one.
    bool canStop = false;
    bool stopped = false;
    // Newest first. Value-initialised to a1a1, which no generated move equals.
    std::array<Killers, kMaxPly> killers{};
    History history{};

    bool shouldStop();
    MoveScores scoreMoves(const Position& pos, const MoveList& moves, int ply, Move ttMove) const;
    void recordQuietCutoff(const Position& pos, Move m, const MoveList& quietsTried, int depth,
                           int ply);
    int negamax(Position& pos, int depth, int ply, int alpha, int beta, PvLine& pv,
                bool nullAllowed);
    int quiesce(Position& pos, int ply, int alpha, int beta);
};

// Reading the clock or the stop request costs far more than a compare, so both wait 1024 nodes.
bool Searcher::shouldStop() {
    if (canStop && !stopped)
        stopped =
            nodes >= limits.nodes ||
            (nodes % 1024 == 0 && (stop.stop_requested() ||
                                   (limits.hardTime && Clock::now() - start >= *limits.hardTime)));
    return stopped;
}

// A killer refuted a sibling of this node, which is better evidence than history's averages.
MoveScores Searcher::scoreMoves(const Position& pos, const MoveList& moves, int ply,
                                Move ttMove) const {
    MoveScores scores;
    int i = 0;
    for (Move m : moves) {
        int score;
        // It was best, or cut off, when this same position was searched before.
        if (m == ttMove)
            score = kTtMoveScore;
        else if (!isQuiet(pos, m))
            score = kNoisyScore + mvvLva(pos, m);
        else if (m == killers[ply][0])
            score = kFirstKillerScore;
        else if (m == killers[ply][1])
            score = kSecondKillerScore;
        else
            score = history[pos.sideToMove()][m.from()][m.to()];
        scores[i++] = score;
    }
    return scores;
}

// The quiet moves tried before m failed to cut off, so they lose what m gains.
void Searcher::recordQuietCutoff(const Position& pos, Move m, const MoveList& quietsTried,
                                 int depth, int ply) {
    Killers& k = killers[ply];
    if (k[0] != m) {
        k[1] = k[0];
        k[0] = m;
    }
    auto& table = history[pos.sideToMove()];
    // A cutoff with more depth left prunes a larger subtree.
    int bonus = depth * depth;
    table[m.from()][m.to()] = updatedHistory(table[m.from()][m.to()], bonus);
    for (Move q : quietsTried)
        table[q.from()][q.to()] = updatedHistory(table[q.from()][q.to()], -bonus);
}

// Fail-soft: the result may lie outside [alpha, beta], where it is a bound on the true score.
int Searcher::negamax(Position& pos, int depth, int ply, int alpha, int beta, PvLine& pv,
                      bool nullAllowed) {
    pv.length = 0;
    if (depth == 0 || ply >= kMaxPly) return quiesce(pos, ply, alpha, beta);
    ++nodes;
    if (shouldStop()) return 0;
    // The root must return a move even in a drawn position.
    if (ply > 0 && pos.isDraw(ply)) return 0;

    // Only a bound outside the window ends a node, so the root and every pv node are searched.
    std::optional<TranspositionTable::Entry> entry = tt.probe(pos.key());
    if (entry && ply > 0 && entry->depth >= depth) {
        int score = scoreFromTt(entry->score, ply);
        if ((entry->bound & kLowerBound && score >= beta) ||
            (entry->bound & kUpperBound && score <= alpha))
            return score;
    }

    PvLine childPv;
    bool inCheck = pos.inCheck();
    // Passing is rarely best, so reaching beta after giving a free move means a real move would.
    if (limits.selective && nullAllowed && ply > 0 && depth >= 2 && !inCheck &&
        hasNonPawnMaterial(pos) && evaluate(pos) >= beta) {
        int reduction = 3 + depth / 4;
        pos.makeNull();
        int score = -negamax(pos, std::max(depth - 1 - reduction, 0), ply + 1, -beta, -beta + 1,
                             childPv, false);
        pos.unmakeNull();
        if (stopped) return 0;
        // A mate behind a pass is unproven, but the pass still shows the node reaches beta.
        if (score >= beta) return score >= kMateInMaxPly ? beta : score;
    }

    int originalAlpha = alpha;
    int best = -kInfinity;
    Move bestMove = kNoMove;
    MoveList moves = generateMoves(pos);
    MoveScores scores = scoreMoves(pos, moves, ply, entry ? entry->move : kNoMove);
    MoveList quietsTried;
    int legalMoves = 0;
    for (int i = 0; i < moves.size(); ++i) {
        Move m = pickNext(moves, scores, i);
        bool quiet = isQuiet(pos, m);
        if (!pos.make(m)) continue;
        ++legalMoves;
        // A check that keeps its material leaves few replies, so answering it costs no depth.
        int newDepth = depth - 1;
        if (limits.selective && pos.inCheck()) {
            // SEE needs the board before the move, and few moves check, so a check is taken back.
            pos.unmake(m);
            bool keepsMaterial = seeGe(pos, m, 0);
            [[maybe_unused]] bool legal = pos.make(m);
            newDepth += keepsMaterial;
        }

        // A late quiet move rarely beats alpha, so a shallower null-window search asks first.
        int reduction = 0;
        if (limits.selective && depth >= 3 && legalMoves > 3 && quiet && m != killers[ply][0] &&
            m != killers[ply][1])
            reduction =
                std::min(kReductions[std::min(depth, 63)][std::min(legalMoves, 63)], depth - 2);
        int score = 0;
        if (reduction > 0)
            score = -negamax(pos, newDepth - reduction, ply + 1, -alpha - 1, -alpha, childPv, true);
        if (reduction == 0 || score > alpha)
            score = -negamax(pos, newDepth, ply + 1, -beta, -alpha, childPv, true);
        pos.unmake(m);
        if (stopped) return 0;

        if (score > best) {
            best = score;
            if (score > alpha) {
                alpha = score;
                bestMove = m;
                pv.moves[0] = m;
                std::copy_n(childPv.moves.begin(), childPv.length, pv.moves.begin() + 1);
                pv.length = childPv.length + 1;
                if (score >= beta) {
                    if (quiet) recordQuietCutoff(pos, m, quietsTried, depth, ply);
                    break;
                }
            }
        }
        if (quiet) quietsTried.add(m);
    }

    // No legal move: checkmate or stalemate.
    if (best == -kInfinity) best = inCheck ? -kMate + ply : 0;

    Bound bound = best >= beta ? kLowerBound : best > originalAlpha ? kExactBound : kUpperBound;
    tt.store(pos.key(), scoreToTt(best, ply), depth, bound, bestMove);
    return best;
}

// Plays out captures until the position is quiet, so no leaf is scored mid-exchange.
int Searcher::quiesce(Position& pos, int ply, int alpha, int beta) {
    ++nodes;
    if (shouldStop()) return 0;
    if (pos.isDraw(ply)) return 0;

    // Standing pat: the side to move may decline every capture, so the eval is a lower bound.
    int best = evaluate(pos);
    if (best >= beta || ply >= kMaxPly) return best;
    alpha = std::max(alpha, best);

    MoveList moves = generateNoisy(pos);
    MoveScores scores = scoreMoves(pos, moves, ply, kNoMove);
    for (int i = 0; i < moves.size(); ++i) {
        Move m = pickNext(moves, scores, i);
        // A capture that loses the exchange on its square almost never beats standing pat.
        if (limits.selective && !seeGe(pos, m, 0)) continue;
        if (!pos.make(m)) continue;
        int score = -quiesce(pos, ply + 1, -beta, -alpha);
        pos.unmake(m);
        if (stopped) return 0;

        if (score > best) {
            best = score;
            if (score > alpha) {
                alpha = score;
                if (score >= beta) break;
            }
        }
    }
    return best;
}

} // namespace

int scoreToTt(int score, int ply) {
    if (score >= kMateInMaxPly) return score + ply;
    if (score <= -kMateInMaxPly) return score - ply;
    return score;
}

int scoreFromTt(int score, int ply) {
    if (score >= kMateInMaxPly) return score - ply;
    if (score <= -kMateInMaxPly) return score + ply;
    return score;
}

int updatedHistory(int entry, int bonus) {
    return entry + bonus - entry * std::abs(bonus) / kMaxHistory;
}

TimeBudget timeBudget(std::chrono::milliseconds remaining, std::chrono::milliseconds increment) {
    std::chrono::milliseconds hard = remaining / 10;
    // A depth started past half the budget would usually end beyond it.
    return {std::min(remaining / 30 + increment, hard) / 2, hard};
}

SearchInfo search(Position& pos, const SearchLimits& limits, TranspositionTable& tt,
                  std::stop_token stop, const SearchReport& report) {
    // A copied Position keeps no spare history, and make must not allocate mid-search.
    pos.reserveHistory(kMaxPly);
    // What earlier searches stored is still read, but is now replaced before this search's entries.
    tt.newSearch();
    Searcher searcher{limits, tt, stop};
    SearchInfo info;
    for (int d = 1; d <= std::min(limits.depth, kMaxPly); ++d) {
        searcher.canStop = d > 1;
        // A margin in centipawns means nothing next to a mate's distance.
        bool windowed = d >= kAspirationDepth && std::abs(info.score) < kMateInMaxPly;
        int margin = kAspirationMargin;
        int alpha = windowed ? info.score - margin : -kInfinity;
        int beta = windowed ? info.score + margin : kInfinity;
        PvLine pv;
        int score = 0;
        while (true) {
            score = searcher.negamax(pos, d, 0, alpha, beta, pv, true);
            if (searcher.stopped) break;
            bool mate = std::abs(score) >= kMateInMaxPly;
            // Fail-soft scores lie beyond the bound they fail, so the new bound starts from them.
            if (score <= alpha) {
                beta = (alpha + beta) / 2;
                alpha = mate ? -kInfinity : std::max(score - margin, -kInfinity);
            } else if (score >= beta) {
                // A stop before the re-search ends plays this move, which beat every earlier one.
                info = {d, score, searcher.nodes, pv};
                beta = mate ? kInfinity : std::min(score + margin, kInfinity);
            } else {
                break;
            }
            margin *= 2;
        }
        if (searcher.stopped) break;

        info = {d, score, searcher.nodes, pv};
        if (report) report(info);
        // With no legal move at the root, deeper searches cannot change the result.
        if (pv.length == 0) break;
        // The next depth usually costs more than all before it, so a late start would be cut off.
        if (limits.softTime && Clock::now() - searcher.start >= *limits.softTime) break;
    }
    return info;
}

} // namespace zugzwang
