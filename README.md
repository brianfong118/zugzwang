# Zugzwang

[![CI](https://github.com/brianfong118/zugzwang/actions/workflows/ci.yml/badge.svg)](https://github.com/brianfong118/zugzwang/actions/workflows/ci.yml)

A UCI chess engine in C++20, being built one measured milestone at a time. The goal is a bot on Lichess with hand-crafted evaluation, then a self-trained NNUE.

**Status: v1.0.** It searches with move ordering and quiescence, evaluates with PeSTO's tapered piece-square tables, and plays on Lichess as [zugzwang_bot](https://lichess.org/@/zugzwang_bot) through lichess-bot. Every change meant to gain strength passed an SPRT against the build before it; the results are in the [roadmap](docs/ROADMAP.md). v1.x adds a transposition table and pruning, one measured change at a time. The transposition table, whose stored best move is searched first, killer and history move ordering, null-move pruning, late move reductions, static exchange evaluation, check extensions and aspiration windows are in, and with them the bot's ratings settled at 2267 bullet and 2161 blitz.

## Verified move generation

Perft counts every legal move sequence to a fixed depth. One wrong chess rule changes the total, so matching [published counts](https://www.chessprogramming.org/Perft_Results) is strong evidence that the rules are right. Zugzwang matches on every position in the suite:

| Position | Depth | Nodes |
|---|---|---|
| Start position | 6 | 119,060,324 |
| Kiwipete | 5 | 193,690,690 |
| Position 3 | 6 | 11,030,083 |
| Position 4, and its colour-swapped mirror | 5 | 15,833,292 |
| Position 5 | 5 | 89,941,194 |
| Position 6 | 5 | 164,075,551 |

CI runs this suite on every push, and runs the shallower tests under AddressSanitizer and UndefinedBehaviorSanitizer.

Speed is about 21 million nodes per second from the start position and 27 million on Kiwipete, on one thread of an i5-1235U. Every move is played and checked for legality, including on the last ply. Engines that use bulk counting skip that step, so their perft speeds aren't directly comparable.

## How it works

- **Board:** a bitboard per piece type and colour, plus a 64-square array for piece lookups.
- **Sliding pieces:** magic bitboards, with the magics found at startup from a fixed seed.
- **Moves:** 16-bit moves in a fixed-size list, so generation never allocates.
- **Legality:** moves are generated pseudo-legally and checked in `make`, which undoes any illegal move itself.
- **Hashing:** a Zobrist key updated incrementally on every move.
- **Search:** iterative-deepening negamax with alpha-beta pruning on its own thread, so `stop` works mid-search. Mates score by distance, and repetitions and the fifty-move rule score as draws.
- **Move ordering:** captures first, most valuable victim and then least valuable attacker (MVV-LVA). Then killer moves, quiet moves that refuted another position at the same ply, and then the other quiet moves by a history score learned from earlier cutoffs. Moves are picked one at a time, so a cutoff skips ordering the rest.
- **Transposition table:** 64 MB of earlier results keyed by the Zobrist hash and kept between moves, so a position reached again by another move order, or on the next move, can be settled without searching it again. Results sit in buckets of four, one cache line each, and a new result replaces the least useful of its four: an empty slot first, then a result an earlier move's search left, then the shallowest, so the current search's deep results survive a full table. Each result also keeps the best move found there, and when the position has to be searched again, that move goes first, ahead of the ordering above, so every deeper search starts from the moves the shallower one found best.
- **Null-move pruning:** when the side to move already looks good enough, it first passes its turn, and the opponent's reply is searched less deeply. If even that free move doesn't help the opponent, the position is cut off without searching its moves. It's skipped in check and when only king and pawns are left, where passing can beat every move (zugzwang).
- **Late move reductions:** after the first few moves of a position, a later quiet move is first searched less deeply, and only searched in full if that shallow search says it beats the best move so far. Good ordering means late moves are rarely best, so most are never searched in full. Captures, queen promotions and killer moves are never reduced.
- **Quiescence:** at the end of the main search, captures and queen promotions are played out until the position is quiet, so no position is scored mid-exchange.
- **Static exchange evaluation (SEE):** before quiescence plays a capture, it counts out the exchange on that square, each side recapturing with its cheapest piece, including pieces lined up behind others. A capture that loses material this way, such as a queen taking a defended pawn, is skipped.
- **Check extensions:** a check that SEE says keeps its material is searched one ply (one move by one side) deeper, so the reply to it costs no depth. A check leaves few replies, so this is cheap, and it lets the search follow a mating attack or a fork with check past its usual depth.
- **Aspiration windows:** from the fourth depth on, each depth first looks only for a score within a quarter of a pawn of the previous depth's, which lets it cut off more of the tree. A score outside that window means the search is repeated with the window widened on that side until the exact score is found, and a mate always gets the full window.
- **Evaluation:** PeSTO's piece values and piece-square tables, blending middlegame and endgame tables by the material left on the board.
- **Time:** a budget of about a thirtieth of the remaining clock plus the increment, never more than a tenth of the clock. No new depth starts after half the budget, and the search stops mid-depth at a tenth of the clock.
- **Bench:** `bench` searches fixed positions to a fixed depth. Its node count changes exactly when search behaviour does, so every search change records it.

[DESIGN.md](docs/DESIGN.md) records each decision and the reason for it.

## Build and test

You need CMake 3.25+, Ninja and a C++20 compiler. It's tested on Linux with GCC 13 and 15, and on Windows with MSYS2 UCRT64 GCC 16. Catch2 is downloaded when you configure.

```
cmake -S engine -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/zugzwang_tests            # everything, about 25 seconds
./build/zugzwang_tests "~[slow]"  # skips the deep perft cases
```

## Try it

`./build/zugzwang` reads commands from standard input. It speaks UCI (`uci`, `isready`, `position`, `go` with clocks, `depth`, `nodes`, `movetime` or `infinite`, `stop`, `quit`) and adds `perft` and `bench`. Arguments run as a single command, so `./build/zugzwang bench` prints the bench result and exits. `perft` prints each first move with its own count, which narrows a wrong total down to one move:

```
Zugzwang 1.0.0
position fen 4k3/8/8/8/8/8/4P3/4K3 w - - 0 1
perft 1
e2e3: 1
e2e4: 1
e1d1: 1
e1f1: 1
e1d2: 1
e1f2: 1

Nodes searched: 6
```

## License

[MIT](LICENSE)
