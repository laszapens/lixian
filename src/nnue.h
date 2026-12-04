// Lixian 2.0 (离弦) - Modern Perspective SCReLU NNUE (LXNN3) with King Buckets,
// Horizontal Mirroring, Output Buckets, AVX2 int16 Inference, and Finny Tables.
#pragma once

#include "position.h"
#include "types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace NNUE {

constexpr int KING_BUCKETS = 8;
constexpr int INPUT_DIM = KING_BUCKETS * 768;  // 6144
#ifndef LIXIAN_HL
#define LIXIAN_HL 512
#endif
constexpr int HL = LIXIAN_HL;
constexpr int OUTPUT_BUCKETS = 8;
constexpr int QA = 255;
constexpr int QB = 64;
constexpr int SCALE = 400;

static_assert(HL % 16 == 0, "HL must be a multiple of 16 for AVX2 int16 lanes");
static_assert(HL <= 1536, "Check int32 lane accumulation bounds if HL > 1536");

// Symmetric 8 king buckets (indexed by relative square 0..63 where white rank1=0..7):
// Back rank gets 4 distinct buckets for sharp castling/king-safety resolution.
constexpr int KING_BUCKET[64] = {
    0, 1, 2, 3, 3, 2, 1, 0,
    4, 4, 5, 5, 5, 5, 4, 4,
    6, 6, 6, 6, 6, 6, 6, 6,
    6, 6, 6, 6, 6, 6, 6, 6,
    7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7,
};

inline int kingBucket(Color persp, Square kingSq) {
    const Square relK = (persp == WHITE) ? kingSq : flipRank(kingSq);
    return KING_BUCKET[relK];
}

inline bool shouldMirror(Color /*persp*/, Square kingSq) {
    return fileOf(kingSq) >= 4;
}

inline int featureIndex(Color persp, Square perspKingSq, Color pc, PieceType pt, Square sq) {
    Square rel = (persp == WHITE) ? sq : flipRank(sq);
    if (shouldMirror(persp, perspKingSq)) rel ^= 7;
    const int bucket = kingBucket(persp, perspKingSq);
    const int colorIdx = (pc == persp) ? 0 : 1;  // 0 = friendly, 1 = enemy
    return bucket * 768 + (colorIdx * 6 + int(pt)) * 64 + int(rel);
}

inline int outputBucket(const Position& pos) {
    const int pieces = popcount(pos.occupied);
    return clampInt((pieces - 2) / 4, 0, OUTPUT_BUCKETS - 1);
}

struct alignas(32) Accumulator {
    alignas(32) int16_t v[2][HL];
};

// Describes a single move's piece deltas for lazy accumulator materialization.
struct DirtyState {
    Move move = MOVE_NONE;
    Color moverColor = WHITE;
    Piece movedPiece = NO_PIECE;
    Piece capturedPiece = NO_PIECE;
    Square capturedSq = NO_SQ;
    Square oldKingSq[2] = {NO_SQ, NO_SQ};
    Square newKingSq[2] = {NO_SQ, NO_SQ};
    bool computed[2] = {false, false};
};

// Per-thread Finny Table caching accumulators per [persp][mirror][king_bucket].
struct alignas(32) FinnyEntry {
    alignas(32) int16_t acc[HL];
    Bitboard byColor[COLOR_NB] = {};
    Bitboard byType[PT_NB] = {};
    bool valid = false;
};

struct FinnyTable {
    FinnyEntry entries[COLOR_NB][2][KING_BUCKETS];

    void clear() {
        for (int c = 0; c < COLOR_NB; ++c)
            for (int m = 0; m < 2; ++m)
                for (int b = 0; b < KING_BUCKETS; ++b)
                    entries[c][m][b].valid = false;
    }
};

struct Network {
    bool loaded = false;
    std::string loadedPath;
    std::vector<int16_t> ftw;    // [INPUT_DIM * HL]
    std::vector<int16_t> ftb;    // [HL]
    std::vector<int16_t> outW;   // [OUTPUT_BUCKETS * 2 * HL]
    std::vector<int32_t> outB;   // [OUTPUT_BUCKETS]
    std::vector<float> outWF;    // Pre-scaled float32 output weights for high-precision (QA/QB) mode
    std::vector<float> outBF;    // Pre-scaled float32 output biases
    int qa = QA;
    int qb = QB;
    int scale = SCALE;

    bool load(const std::string& path);
    void unload() { loaded = false; loadedPath.clear(); }
};

const Network& net();
bool available();
bool load(const std::string& path);

// Full refresh from scratch (both perspectives).
void refresh(const Position& pos, Accumulator& acc);
// Refresh one perspective using Finny Table (XOR bitboard diff against cached bucket state).
void refreshPerspectiveFinny(const Position& pos, Color persp, Accumulator& acc, FinnyTable& finny);
// Fused single-pass incremental update for one perspective from parent -> child.
void updatePerspective(const Position& pos, Color persp, const Accumulator& parent,
                       const DirtyState& dirty, Accumulator& child, FinnyTable* finny);
// Immediate eager pushMove (convenience for standalone tests).
void pushMove(const Position& pos, Move m, const Undo& u, const Accumulator& parent,
              Accumulator& child, FinnyTable* finny = nullptr);

// Pure NNUE evaluation in centipawns from side-to-move perspective.
int evaluate(const Position& pos, const Accumulator& acc);

// Blended/styled evaluation (integrates optional HCE fallback and aggression weight).
int evaluateBlended(const Position& pos, const Accumulator& acc, int nnueWeightPct);

}  // namespace NNUE
