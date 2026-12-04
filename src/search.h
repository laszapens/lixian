// Lixian 2.0 (离弦) - Modern Alpha-Beta Search with Shared 4-Way TT & Lazy SMP.
#pragma once

#include "eval.h"
#include "nnue.h"
#include "position.h"
#include "types.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

constexpr int VALUE_NONE = 32001;

struct SearchLimits {
    int64_t wtime = -1;
    int64_t btime = -1;
    int64_t winc = 0;
    int64_t binc = 0;
    int movestogo = 0;
    int depth = 0;
    uint64_t nodes = 0;
    int movetime = 0;
    bool infinite = false;
};

struct SearchResult {
    Move bestMove = MOVE_NONE;
    int score = 0;
    int depth = 0;
    uint64_t nodes = 0;
};

// Lockless XOR-keyed 16-byte TT entry; 4 entries form one 64-byte cache line.
struct TTEntry {
    std::atomic<uint64_t> keyXorData{0};
    std::atomic<uint64_t> data{0};
};
static_assert(sizeof(TTEntry) == 16, "TTEntry must stay 16 bytes");

struct alignas(64) TTCluster {
    TTEntry entries[4];
};
static_assert(sizeof(TTCluster) == 64, "TTCluster must fit one 64-byte cache line");

class TranspositionTable {
public:
    enum Bound : uint8_t { BOUND_NONE = 0, UPPER = 1, LOWER = 2, EXACT = 3 };

    TranspositionTable();
    ~TranspositionTable();
    TranspositionTable(const TranspositionTable&) = delete;
    TranspositionTable& operator=(const TranspositionTable&) = delete;

    void resize(int megabytes);
    void clear();
    void newSearch() { generation = uint8_t((generation + 1) & 31); }
    void prefetch(uint64_t key) const;

    bool probe(uint64_t key, int ply, Move& move, int& score, int& staticEval,
               int& depth, int& bound, bool& ttPV) const;
    void store(uint64_t key, int depth, int score, int staticEval, int bound,
               Move move, int ply, bool ttPV);
    int hashfull() const;
    size_t entryCount() const { return clusterCount * 4; }

private:
    TTCluster* clusters = nullptr;
    size_t clusterCount = 0;
    size_t mask = 0;
    uint8_t generation = 0;
};

// Per-ply search stack (indexed with offset so ss[-1], ss[-2] are always valid).
struct SearchStack {
    Move currentMove = MOVE_NONE;
    Move excludedMove = MOVE_NONE;
    Piece movedPiece = NO_PIECE;
    int staticEval = VALUE_NONE;
    int ply = 0;
    int doubleExtensions = 0;
    bool inCheck = false;
    Move killers[2] = {MOVE_NONE, MOVE_NONE};
    int16_t (*contHist)[64] = nullptr;
};

class Search {
public:
    Search();

    void setSharedTT(TranspositionTable* shared) { externalTT = shared; }
    void setHash(int megabytes);
    void newGame();
    void setContempt(int value) { contempt = value; }
    void setSharedStop(std::atomic<bool>* flag) { sharedStop = flag; }
    void setVerbose(bool value) { verbose = value; }
    void setThreadId(int value) { threadId = value; }
    void stopSearch() { stop.store(true, std::memory_order_relaxed); }
    void setNnueWeight(int pct) { nnueWeight = pct; }
    bool stopped() const { return stop.load(std::memory_order_relaxed); }
    uint64_t searchedNodes() const { return nodes; }

    SearchResult think(Position pos, const SearchLimits& limits);

private:
    struct RootMove {
        Move move = MOVE_NONE;
        int score = -INF;
        uint64_t nodes = 0;
    };

    // Either uses a shared Lazy SMP TT or falls back to ownedTT for standalone tests.
    TranspositionTable ownedTT;
    TranspositionTable* externalTT = nullptr;
    TranspositionTable& activeTT() { return externalTT ? *externalTT : ownedTT; }
    const TranspositionTable& activeTT() const { return externalTT ? *externalTT : ownedTT; }

    std::atomic<bool> stop{false};
    std::atomic<bool>* sharedStop = nullptr;
    bool verbose = true;
    int threadId = 0;
    SearchLimits limits;
    uint64_t nodes = 0;
    int seldepth = 0;
    int nmpMinPly = 0;
    int contempt = 0;
    int nnueWeight = 100;

    Color rootColor = WHITE;
    int rootMatDiff = 0;
    int64_t startMs = 0;
    int64_t softMs = 0;
    int64_t hardMs = 0;

    std::vector<RootMove> rootMoves;

    // Lazy NNUE accumulator stack + per-thread Finny Table.
    std::vector<NNUE::Accumulator> accStack;
    std::vector<NNUE::DirtyState> dirtyStack;
    NNUE::FinnyTable finny;

    // Modern history & correction tables.
    int16_t mainHist[COLOR_NB][64][64] = {};
    int16_t capHist[PIECE_NB][64][PT_NB] = {};
    Move counterMoves[PIECE_NB][64] = {};
    // 1.18 MB continuation history: [prevPiece][prevTo][piece][to]
    std::unique_ptr<int16_t[][64][PIECE_NB][64]> contHistory;
    // 768 KB pawn-structure move history: [pawnKey & 511][piece][to]
    std::unique_ptr<int16_t[][PIECE_NB][64]> pawnHistory;
    // Correction history: pawn + non-pawn + continuation correction history!
    int16_t pawnCorr[COLOR_NB][16384] = {};
    int16_t nonPawnCorr[COLOR_NB][COLOR_NB][16384] = {};
    int16_t contCorr[COLOR_NB][PIECE_NB][64] = {};

    Move pvTable[MAX_PLY][MAX_PLY] = {};
    int pvLength[MAX_PLY] = {};

    int negamax(Position& pos, int depth, int alpha, int beta, SearchStack* ss, bool cutNode);
    int quiescence(Position& pos, int alpha, int beta, SearchStack* ss);
    int searchRoot(Position& pos, int depth, int alpha, int beta, SearchStack* ss);

    void ensureAccumulator(const Position& pos, int ply);
    int evalRaw(const Position& pos, int ply);
    int applyCorrection(const Position& pos, int rawEval, const SearchStack* ss) const;
    void updateCorrection(const Position& pos, const SearchStack* ss, int depth, int diff);

    void recordDirtyMove(const Position& pos, Move m, const Undo& u, Piece movedPiece, int childPly);
    void recordDirtyNull(int childPly);

    void prepareRoot(Position& pos, Move ttMove);
    int getQuietScore(const Position& pos, Color us, Move m, Piece pc, const SearchStack* ss) const;
    void updateQuietHistory(const Position& pos, Color us, Move m, Piece pc, const SearchStack* ss, int bonus);
    void updateCaptureHistory(Piece pc, Square to, PieceType cap, int bonus);
    void updateQuietStats(const Position& pos, Color us, Move bestMove, Piece bestPc, int depth, SearchStack* ss,
                          const Move* quietsTried, const Piece* quietPieces, int quietCount);
    void updateCaptureStats(Move bestMove, Piece bestPc, PieceType bestCap, int depth,
                            const Move* capsTried, const Piece* capPieces,
                            const PieceType* capVictims, int capCount);

    void checkLimits();
    int drawScore(const Position& pos, Color side) const;
    int64_t elapsedMs() const;
    void printInfo(int depth, int score);
    void initTime(const SearchLimits& lim, Color side);
};
