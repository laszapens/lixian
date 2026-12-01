#include "nnue.h"

#include "eval.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#if defined(__AVX2__)
#include <immintrin.h>
#endif

namespace NNUE {
namespace {

Network g_net;

// File layout:
//   magic "LXNN2\0\0\0", int32 dims[3], then float32 arrays:
//   w1[768][512], b1[512], w2[32][512], b2[32], w3[32], b3, scale
#if defined(LIXIAN_RESIDUAL)
constexpr char MAGIC[8] = {'L', 'X', 'R', 'N', '2', '\0', '\0', '\0'};
#else
constexpr char MAGIC[8] = {'L', 'X', 'N', 'N', '2', '\0', '\0', '\0'};
#endif

inline float relu(float x) { return x > 0.0f ? x : 0.0f; }

}  // namespace

const Network& net() { return g_net; }
bool available() { return g_net.loaded; }

bool Network::load(const std::string& path) {
    loaded = false;
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    char magic[8] = {};
    f.read(magic, 8);
    if (!f || std::memcmp(magic, MAGIC, 8) != 0) return false;

    int32_t dims[3] = {};
    f.read(reinterpret_cast<char*>(dims), sizeof(dims));
    if (!f || dims[0] != INPUT_DIM || dims[1] != L1 || dims[2] != L2) return false;

    w1.assign(size_t(INPUT_DIM) * 2 * L1, 0.0f);
    b1.assign(size_t(2) * L1, 0.0f);
    w2.assign(size_t(L2) * 2 * L1, 0.0f);
    b2.assign(L2, 0.0f);
    w3.assign(L2, 0.0f);

    auto readArr = [&](std::vector<float>& v) {
        f.read(reinterpret_cast<char*>(v.data()), std::streamsize(v.size() * sizeof(float)));
    };
    readArr(w1);
    readArr(b1);
    readArr(w2);
    readArr(b2);
    readArr(w3);
    float tail[2] = {};
    f.read(reinterpret_cast<char*>(tail), sizeof(tail));
    if (!f || f.peek() != std::ifstream::traits_type::eof()) return false;
    const auto finite = [](const std::vector<float>& values) {
        return std::all_of(values.begin(), values.end(), [](float value) {
            return std::isfinite(value) && std::abs(value) < 1000000.0f;
        });
    };
    if (!finite(w1) || !finite(b1) || !finite(w2) || !finite(b2) || !finite(w3) ||
        !std::isfinite(tail[0]) || std::abs(tail[0]) >= 1000000.0f ||
        !std::isfinite(tail[1]) || tail[1] <= 1.0f || tail[1] > 1000000.0f) return false;
    b3 = tail[0];
    scale = tail[1];

#if defined(LIXIAN_QUANTIZED)
    float maximumSum = 1;
    std::vector<float> magnitudes(INPUT_DIM);
    for (int unit = 0; unit < 2 * L1; ++unit) {
        for (int feature = 0; feature < INPUT_DIM; ++feature)
            magnitudes[feature] = std::abs(w1[size_t(feature) * 2 * L1 + unit]);
        std::partial_sort(magnitudes.begin(), magnitudes.begin() + 32, magnitudes.end(),
                          [](float a, float b) { return a > b; });
        float bound = std::abs(b1[unit]);
        for (int i = 0; i < 32; ++i) bound += magnitudes[i];
        maximumSum = std::max(maximumSum, bound);
    }
    // Any legal board activates at most 32 distinct features per perspective.
    qscale1 = std::min(8192.0f, 30000.0f / maximumSum);
    qw1.resize(w1.size()); qb1.resize(b1.size()); qw2.resize(w2.size());
    for (size_t i = 0; i < w1.size(); ++i) qw1[i] = int16_t(std::lround(w1[i] * qscale1));
    for (size_t i = 0; i < b1.size(); ++i) qb1[i] = int16_t(std::lround(b1[i] * qscale1));
    for (int j = 0; j < L2; ++j) {
        float norm = 0, rowMax = 0;
        for (int i = 0; i < 2 * L1; ++i) {
            const float v = std::abs(w2[size_t(j) * 2 * L1 + i]);
            norm += v; rowMax = std::max(rowMax, v);
        }
        qscale2[j] = std::min(4096.0f, std::min(30000.0f / std::max(1.0f, rowMax),
                                       1500000000.0f / (32767.0f * std::max(1.0f, norm))));
        for (int i = 0; i < 2 * L1; ++i) {
            const size_t index = size_t(j) * 2 * L1 + i;
            qw2[index] = int16_t(std::lround(w2[index] * qscale2[j]));
        }
    }
#endif
    loaded = true;
    return true;
}

bool load(const std::string& path) {
    Network candidate;
    if (!candidate.load(path)) return false;
    g_net = std::move(candidate);
    return true;
}

void addPiece(Accumulator& acc, const Network& n, Color pc, PieceType pt, Square sq) {
    if (!n.loaded) return;
    acc.actValid = false;
    const int wIdx = featureIndex(WHITE, pc, pt, sq);
    const int bIdx = featureIndex(BLACK, pc, pt, sq);
#if defined(LIXIAN_QUANTIZED)
    const int16_t* rowW = &n.qw1[size_t(wIdx) * 2 * L1];
    const int16_t* rowB = &n.qw1[size_t(bIdx) * 2 * L1 + L1];
#if defined(__AVX2__)
    for (int i = 0; i < L1; i += 16) {
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(&acc.v[WHITE][i]),
            _mm256_add_epi16(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(&acc.v[WHITE][i])),
                             _mm256_loadu_si256(reinterpret_cast<const __m256i*>(rowW + i))));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(&acc.v[BLACK][i]),
            _mm256_add_epi16(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(&acc.v[BLACK][i])),
                             _mm256_loadu_si256(reinterpret_cast<const __m256i*>(rowB + i))));
    }
#else
    for (int i = 0; i < L1; ++i) { acc.v[WHITE][i] += rowW[i]; acc.v[BLACK][i] += rowB[i]; }
#endif
#else
    const float* rowW = &n.w1[size_t(wIdx) * 2 * L1];
    const float* rowB = &n.w1[size_t(bIdx) * 2 * L1 + L1];
#if defined(__AVX2__)
    for (int i = 0; i < L1; i += 8) {
        _mm256_storeu_ps(&acc.v[WHITE][i],
                         _mm256_add_ps(_mm256_loadu_ps(&acc.v[WHITE][i]),
                                       _mm256_loadu_ps(rowW + i)));
        _mm256_storeu_ps(&acc.v[BLACK][i],
                         _mm256_add_ps(_mm256_loadu_ps(&acc.v[BLACK][i]),
                                       _mm256_loadu_ps(rowB + i)));
    }
#else
    for (int i = 0; i < L1; ++i) {
        acc.v[WHITE][i] += rowW[i];
        acc.v[BLACK][i] += rowB[i];
    }
#endif
#endif
}

void removePiece(Accumulator& acc, const Network& n, Color pc, PieceType pt, Square sq) {
    if (!n.loaded) return;
    acc.actValid = false;
    const int wIdx = featureIndex(WHITE, pc, pt, sq);
    const int bIdx = featureIndex(BLACK, pc, pt, sq);
#if defined(LIXIAN_QUANTIZED)
    const int16_t* rowW = &n.qw1[size_t(wIdx) * 2 * L1];
    const int16_t* rowB = &n.qw1[size_t(bIdx) * 2 * L1 + L1];
#if defined(__AVX2__)
    for (int i = 0; i < L1; i += 16) {
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(&acc.v[WHITE][i]),
            _mm256_sub_epi16(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(&acc.v[WHITE][i])),
                             _mm256_loadu_si256(reinterpret_cast<const __m256i*>(rowW + i))));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(&acc.v[BLACK][i]),
            _mm256_sub_epi16(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(&acc.v[BLACK][i])),
                             _mm256_loadu_si256(reinterpret_cast<const __m256i*>(rowB + i))));
    }
#else
    for (int i = 0; i < L1; ++i) { acc.v[WHITE][i] -= rowW[i]; acc.v[BLACK][i] -= rowB[i]; }
#endif
#else
    const float* rowW = &n.w1[size_t(wIdx) * 2 * L1];
    const float* rowB = &n.w1[size_t(bIdx) * 2 * L1 + L1];
#if defined(__AVX2__)
    for (int i = 0; i < L1; i += 8) {
        _mm256_storeu_ps(&acc.v[WHITE][i],
                         _mm256_sub_ps(_mm256_loadu_ps(&acc.v[WHITE][i]),
                                       _mm256_loadu_ps(rowW + i)));
        _mm256_storeu_ps(&acc.v[BLACK][i],
                         _mm256_sub_ps(_mm256_loadu_ps(&acc.v[BLACK][i]),
                                       _mm256_loadu_ps(rowB + i)));
    }
#else
    for (int i = 0; i < L1; ++i) {
        acc.v[WHITE][i] -= rowW[i];
        acc.v[BLACK][i] -= rowB[i];
    }
#endif
#endif
}

void refresh(const Position& pos, Accumulator& acc) {
    const Network& n = g_net;
    if (!n.loaded) return;
    acc.actValid = false;
#if defined(LIXIAN_QUANTIZED)
    std::memcpy(acc.v[WHITE], n.qb1.data(), size_t(L1) * sizeof(int16_t));
    std::memcpy(acc.v[BLACK], n.qb1.data() + L1, size_t(L1) * sizeof(int16_t));
#else
    std::memcpy(acc.v[WHITE], n.b1.data(), size_t(L1) * sizeof(float));
    std::memcpy(acc.v[BLACK], n.b1.data() + L1, size_t(L1) * sizeof(float));
#endif
    for (int s = 0; s < 64; ++s) {
        const Piece p = pos.pieceOn(Square(s));
        if (p == NO_PIECE) continue;
        addPiece(acc, n, colorOf(p), typeOf(p), Square(s));
    }
}

void pushMove(const Position& pos, Move m, const Undo& u, Accumulator& acc) {
    const Network& n = g_net;
    if (!n.loaded) return;
    const Color us = Color(pos.side ^ 1);  // side that just moved
    const Square from = fromSq(m);
    const Square to = toSq(m);
    const int flags = moveFlags(m);

    if (flags == EP_CAPTURE) {
        const Square capSq = Square(us == WHITE ? to - 8 : to + 8);
        removePiece(acc, n, Color(us ^ 1), PAWN, capSq);
    } else if (u.captured != NO_PIECE) {
        removePiece(acc, n, colorOf(u.captured), typeOf(u.captured), u.capturedSq);
    }

    if (flags >= PROMO_N) {
        removePiece(acc, n, us, PAWN, from);
        addPiece(acc, n, us, promotionType(m), to);
    } else {
        const Piece now = pos.pieceOn(to);  // the mover, after the move
        removePiece(acc, n, us, typeOf(now), from);
        addPiece(acc, n, us, typeOf(now), to);
    }

    if (flags == KING_CASTLE) {
        const Square rf = (us == WHITE ? 7 : 63);
        const Square rt = (us == WHITE ? 5 : 61);
        removePiece(acc, n, us, ROOK, rf);
        addPiece(acc, n, us, ROOK, rt);
    } else if (flags == QUEEN_CASTLE) {
        const Square rf = (us == WHITE ? 0 : 56);
        const Square rt = (us == WHITE ? 3 : 59);
        removePiece(acc, n, us, ROOK, rf);
        addPiece(acc, n, us, ROOK, rt);
    }
}

int evaluate(const Position& pos, const Accumulator& acc) {
    const Network& n = g_net;
    if (!n.loaded) return 0;

    // Concatenate in side-to-move order: first this side's view, then the
    // opponent's. The trainer builds the same ordering.
    const Color persp = Color(pos.side);
    const Color opp = Color(persp ^ 1);
#if defined(LIXIAN_QUANTIZED)
    float h[L2];
    for (int j = 0; j < L2; ++j) {
        const int16_t* row = &n.qw2[size_t(j) * 2 * L1];
        int64_t dot = 0;
#if defined(__AVX2__)
        __m256i sum = _mm256_setzero_si256();
        const __m256i zero = _mm256_setzero_si256();
        for (int i = 0; i < L1; i += 16) {
            const __m256i a = _mm256_max_epi16(zero, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(&acc.v[persp][i])));
            const __m256i b = _mm256_max_epi16(zero, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(&acc.v[opp][i])));
            sum = _mm256_add_epi32(sum, _mm256_madd_epi16(a, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row+i))));
            sum = _mm256_add_epi32(sum, _mm256_madd_epi16(b, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row+L1+i))));
        }
        alignas(32) int32_t lanes[8];
        _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), sum);
        for (int lane : lanes) dot += lane;
#else
        for (int i = 0; i < L1; ++i) {
            dot += int64_t(std::max<int>(0, acc.v[persp][i])) * row[i];
            dot += int64_t(std::max<int>(0, acc.v[opp][i])) * row[L1+i];
        }
#endif
        h[j] = relu(n.b2[j] + float(dot) / (n.qscale1 * n.qscale2[j]));
    }
#else
    if (!acc.actValid) {
        for (int p = 0; p < 2; ++p)
            for (int i = 0; i < L1; ++i) acc.act[p][i] = relu(acc.v[p][i]);
        acc.actValid = true;
    }
    const float* a0 = acc.act[persp];  // side to move
    const float* a1 = acc.act[opp];    // opponent

    // Project both halves directly; no staging copy, the two rows are read
    // separately which keeps the working set in L1 cache.
    float h[L2];
#if defined(__AVX2__)
    for (int j = 0; j < L2; ++j) {
        const float* row = &n.w2[size_t(j) * 2 * L1];
        __m256 acc0 = _mm256_setzero_ps();
        __m256 acc1 = _mm256_setzero_ps();
        for (int i = 0; i < L1; i += 16) {
            acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(row + i),
                                   _mm256_loadu_ps(a0 + i), acc0);
            acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(row + i + 8),
                                   _mm256_loadu_ps(a0 + i + 8), acc1);
        }
        for (int i = 0; i < L1; i += 16) {
            acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(row + L1 + i),
                                   _mm256_loadu_ps(a1 + i), acc0);
            acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(row + L1 + i + 8),
                                   _mm256_loadu_ps(a1 + i + 8), acc1);
        }
        const __m256 sum8 = _mm256_add_ps(acc0, acc1);
        __m128 lo = _mm256_castps256_ps128(sum8);
        __m128 hi = _mm256_extractf128_ps(sum8, 1);
        __m128 s4 = _mm_add_ps(lo, hi);
        s4 = _mm_add_ps(s4, _mm_movehl_ps(s4, s4));
        s4 = _mm_add_ss(s4, _mm_shuffle_ps(s4, s4, 1));
        h[j] = relu(_mm_cvtss_f32(s4) + n.b2[j]);
    }
#else
    for (int j = 0; j < L2; ++j) {
        const float* row = &n.w2[size_t(j) * 2 * L1];
        float sv = n.b2[j];
        for (int i = 0; i < L1; ++i) sv += row[i] * a0[i] + row[L1 + i] * a1[i];
        h[j] = relu(sv);
    }
#endif

#endif

    float out = n.b3;
#if defined(__AVX2__)
    {
        __m256 acc0 = _mm256_setzero_ps(), acc1 = _mm256_setzero_ps();
        for (int j = 0; j < L2; j += 16) {
            acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(&n.w3[j]), _mm256_loadu_ps(&h[j]), acc0);
            acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(&n.w3[j + 8]), _mm256_loadu_ps(&h[j + 8]), acc1);
        }
        const __m256 s8 = _mm256_add_ps(acc0, acc1);
        __m128 lo = _mm256_castps256_ps128(s8);
        __m128 hi = _mm256_extractf128_ps(s8, 1);
        __m128 s4 = _mm_add_ps(lo, hi);
        s4 = _mm_add_ps(s4, _mm_movehl_ps(s4, s4));
        s4 = _mm_add_ss(s4, _mm_shuffle_ps(s4, s4, 1));
        out += _mm_cvtss_f32(s4);
    }
#else
    for (int j = 0; j < L2; ++j) out += n.w3[j] * h[j];
#endif

    // The net predicts q = cp / scale, so multiply the calibration back in.
    float cp = out * n.scale;
    if (cp > 29000.0f) cp = 29000.0f;
    if (cp < -29000.0f) cp = -29000.0f;
    return int(std::lround(cp));
}

int evaluateBlended(const Position& pos, const Accumulator& acc, int nnueWeightPct) {
    const int nn = evaluate(pos, acc);
#if defined(LIXIAN_RESIDUAL)
    const int hce = Eval::evaluate(pos);
    return hce + clampInt(nn, -400, 400) * nnueWeightPct / 100;
#else
    if (nnueWeightPct >= 100) return nn;
    const int hce = Eval::evaluate(pos);
    return (nn * nnueWeightPct + hce * (100 - nnueWeightPct)) / 100;
#endif
}

}  // namespace NNUE
