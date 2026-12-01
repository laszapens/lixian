// Lixian (离弦) - NNUE evaluation.
//
// Piece-square features are mirrored for each absolute color. The two
// accumulators are concatenated in side-to-move order. Build definitions select
// 256/32 or 64/16 layers, an optional bounded residual, and int16 inference.
// On-disk arrays remain float32; shape and semantic mode are checked on load.
#pragma once

#include "position.h"
#include "types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace NNUE {

constexpr int INPUT_DIM = 768;
#ifndef LIXIAN_L1
#define LIXIAN_L1 256
#endif
#ifndef LIXIAN_L2
#define LIXIAN_L2 32
#endif
constexpr int L1 = LIXIAN_L1;
constexpr int L2 = LIXIAN_L2;
static_assert(L1 % 16 == 0 && L2 % 16 == 0, "SIMD dimensions must be multiples of 16");

struct Accumulator {
#if defined(LIXIAN_QUANTIZED)
    int16_t v[2][L1];
#else
    float v[2][L1];
#endif
    // Float inference caches ReLU; integer inference applies it in vector lanes.
#if !defined(LIXIAN_QUANTIZED)
    mutable float act[2][L1];
#endif
    mutable bool actValid = false;
};

struct Network {
    bool loaded = false;
    std::vector<float> w1;    // [INPUT_DIM][2 * L1]
    std::vector<float> b1;    // [2 * L1]
    std::vector<float> w2;    // [L2][2 * L1]
    std::vector<float> b2;    // [L2]
    std::vector<float> w3;  // [L2]
    float b3 = 0;
#if defined(LIXIAN_QUANTIZED)
    std::vector<int16_t> qw1, qb1, qw2;
    float qscale1 = 1;
    float qscale2[L2] = {};
#endif
    // Score -> centipawn calibration: the net is trained on q = cp / scale.
    float scale = 400.0f;

    bool load(const std::string& path);
    void unload() { loaded = false; }
};

const Network& net();
bool available();
bool load(const std::string& path);

inline int featureIndex(Color persp, Color pieceColor, PieceType pt, Square sq) {
    const Square rel = (persp == WHITE) ? sq : flipRank(sq);
    const int block = (pieceColor == persp) ? int(pt) : 6 + int(pt);
    return rel + 64 * block;
}

void refresh(const Position& pos, Accumulator& acc);
void addPiece(Accumulator& acc, const Network& n, Color pc, PieceType pt, Square sq);
void removePiece(Accumulator& acc, const Network& n, Color pc, PieceType pt, Square sq);
void pushMove(const Position& pos, Move m, const Undo& u, Accumulator& acc);

// Centipawns from the side to move's point of view.
int evaluate(const Position& pos, const Accumulator& acc);

// Mixes the net with the hand-written evaluator. nnueWeightPct is 0..100.
int evaluateBlended(const Position& pos, const Accumulator& acc, int nnueWeightPct);

}  // namespace NNUE
