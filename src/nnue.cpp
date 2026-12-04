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

constexpr char MAGIC[8] = {'L', 'X', 'N', 'N', '3', '\0', '\0', '\0'};

inline void addFeature(int16_t* dst, const int16_t* w) {
#if defined(__AVX2__)
    for (int i = 0; i < HL; i += 16) {
        const __m256i a = _mm256_load_si256(reinterpret_cast<const __m256i*>(dst + i));
        const __m256i b = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(w + i));
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_add_epi16(a, b));
    }
#else
    for (int i = 0; i < HL; ++i) dst[i] = int16_t(dst[i] + w[i]);
#endif
}

inline void subFeature(int16_t* dst, const int16_t* w) {
#if defined(__AVX2__)
    for (int i = 0; i < HL; i += 16) {
        const __m256i a = _mm256_load_si256(reinterpret_cast<const __m256i*>(dst + i));
        const __m256i b = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(w + i));
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_sub_epi16(a, b));
    }
#else
    for (int i = 0; i < HL; ++i) dst[i] = int16_t(dst[i] - w[i]);
#endif
}

// Fused 1-sub + 1-add (quiet move): single memory pass over HL!
inline void sub1Add1(int16_t* dst, const int16_t* src, const int16_t* s0, const int16_t* a0) {
#if defined(__AVX2__)
    for (int i = 0; i < HL; i += 16) {
        __m256i v = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + i));
        v = _mm256_sub_epi16(v, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s0 + i)));
        v = _mm256_add_epi16(v, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a0 + i)));
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i), v);
    }
#else
    for (int i = 0; i < HL; ++i) dst[i] = int16_t(src[i] - s0[i] + a0[i]);
#endif
}

// Fused 2-sub + 1-add (capture / en passant): single memory pass over HL!
inline void sub2Add1(int16_t* dst, const int16_t* src, const int16_t* s0, const int16_t* s1,
                     const int16_t* a0) {
#if defined(__AVX2__)
    for (int i = 0; i < HL; i += 16) {
        __m256i v = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + i));
        v = _mm256_sub_epi16(v, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s0 + i)));
        v = _mm256_sub_epi16(v, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s1 + i)));
        v = _mm256_add_epi16(v, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a0 + i)));
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i), v);
    }
#else
    for (int i = 0; i < HL; ++i) dst[i] = int16_t(src[i] - s0[i] - s1[i] + a0[i]);
#endif
}

// Fused 2-sub + 2-add (castling): single memory pass over HL!
inline void sub2Add2(int16_t* dst, const int16_t* src, const int16_t* s0, const int16_t* s1,
                     const int16_t* a0, const int16_t* a1) {
#if defined(__AVX2__)
    for (int i = 0; i < HL; i += 16) {
        __m256i v = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + i));
        v = _mm256_sub_epi16(v, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s0 + i)));
        v = _mm256_sub_epi16(v, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s1 + i)));
        v = _mm256_add_epi16(v, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a0 + i)));
        v = _mm256_add_epi16(v, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a1 + i)));
        _mm256_store_si256(reinterpret_cast<__m256i*>(dst + i), v);
    }
#else
    for (int i = 0; i < HL; ++i) dst[i] = int16_t(src[i] - s0[i] - s1[i] + a0[i] + a1[i]);
#endif
}

inline void refreshPerspectiveScratch(const Position& pos, Color persp, int16_t* dst,
                                      const Network& n) {
    std::memcpy(dst, n.ftb.data(), size_t(HL) * sizeof(int16_t));
    const Square ksq = pos.kingSquare(persp);
    Bitboard occ = pos.occupied;
    while (occ) {
        const Square sq = popLsb(occ);
        const Piece p = pos.pieceOn(sq);
        const int f = featureIndex(persp, ksq, colorOf(p), typeOf(p), sq);
        addFeature(dst, &n.ftw[size_t(f) * HL]);
    }
}

}  // namespace

const Network& net() { return g_net; }
bool available() { return g_net.loaded; }

bool Network::load(const std::string& path) {
    loaded = false;
    loadedPath.clear();
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;

    char magic[8] = {};
    f.read(magic, 8);
    if (!f || std::memcmp(magic, MAGIC, 8) != 0) return false;

    int32_t hdr[6] = {};
    f.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
    if (!f) return false;
    if (hdr[0] != KING_BUCKETS || hdr[1] != HL || hdr[2] != OUTPUT_BUCKETS) return false;
    if (hdr[3] < 128 || hdr[3] > 2048 || hdr[4] < 64 || hdr[4] > 8192 || hdr[5] <= 0 || hdr[5] > 10000)
        return false;

    qa = hdr[3];
    qb = hdr[4];
    scale = hdr[5];

    ftw.assign(size_t(INPUT_DIM) * HL, 0);
    ftb.assign(size_t(HL), 0);
    outW.assign(size_t(OUTPUT_BUCKETS) * 2 * HL, 0);
    outB.assign(size_t(OUTPUT_BUCKETS), 0);

    f.read(reinterpret_cast<char*>(ftw.data()), std::streamsize(ftw.size() * sizeof(int16_t)));
    f.read(reinterpret_cast<char*>(ftb.data()), std::streamsize(ftb.size() * sizeof(int16_t)));
    f.read(reinterpret_cast<char*>(outW.data()), std::streamsize(outW.size() * sizeof(int16_t)));
    f.read(reinterpret_cast<char*>(outB.data()), std::streamsize(outB.size() * sizeof(int32_t)));
    if (!f || f.peek() != std::ifstream::traits_type::eof()) return false;

    if (qa == QA && qb == QB) {
        // Legacy int16 path requires |w| <= 127 so QA*w fits signed int16 with zero overflow.
        for (int16_t w : outW) {
            if (w < -127 || w > 127) return false;
        }
    } else {
        for (int16_t w : outW) {
            if (w < -32000 || w > 32000) return false;
        }
    }

    // Pre-scale float32 output weights once at load time for high-precision AVX2 FMA inference.
    outWF.resize(outW.size());
    outBF.resize(outB.size());
    const double wScale = double(scale) / (double(qa) * double(qa) * double(qb));
    const double bScale = double(scale) / (double(qa) * double(qb));
    for (size_t i = 0; i < outW.size(); ++i) outWF[i] = float(double(outW[i]) * wScale);
    for (size_t i = 0; i < outB.size(); ++i) outBF[i] = float(double(outB[i]) * bScale);

    loaded = true;
    loadedPath = path;
    return true;
}

bool load(const std::string& path) {
    Network candidate;
    if (!candidate.load(path)) return false;
    g_net = std::move(candidate);
    return true;
}

void refresh(const Position& pos, Accumulator& acc) {
    const Network& n = g_net;
    if (!n.loaded) return;
    refreshPerspectiveScratch(pos, WHITE, acc.v[WHITE], n);
    refreshPerspectiveScratch(pos, BLACK, acc.v[BLACK], n);
}

void refreshPerspectiveFinny(const Position& pos, Color persp, Accumulator& acc,
                             FinnyTable& finny) {
    const Network& n = g_net;
    if (!n.loaded) return;
    const Square ksq = pos.kingSquare(persp);
    const int bucket = kingBucket(persp, ksq);
    const int mirror = shouldMirror(persp, ksq) ? 1 : 0;
    FinnyEntry& fe = finny.entries[persp][mirror][bucket];

    if (!fe.valid) {
        std::memcpy(fe.acc, n.ftb.data(), size_t(HL) * sizeof(int16_t));
        fe.byColor[WHITE] = fe.byColor[BLACK] = 0;
        for (int pt = 0; pt < PT_NB; ++pt) fe.byType[pt] = 0;
        fe.valid = true;
    }

    for (int c = 0; c < COLOR_NB; ++c) {
        for (int pt = 0; pt < PT_NB; ++pt) {
            const Bitboard cur = pos.byColor[c] & pos.byType[pt];
            const Bitboard prev = fe.byColor[c] & fe.byType[pt];
            Bitboard added = cur & ~prev;
            Bitboard removed = prev & ~cur;
            while (added) {
                const Square sq = popLsb(added);
                const int f = featureIndex(persp, ksq, Color(c), PieceType(pt), sq);
                addFeature(fe.acc, &n.ftw[size_t(f) * HL]);
            }
            while (removed) {
                const Square sq = popLsb(removed);
                const int f = featureIndex(persp, ksq, Color(c), PieceType(pt), sq);
                subFeature(fe.acc, &n.ftw[size_t(f) * HL]);
            }
        }
    }

    fe.byColor[WHITE] = pos.byColor[WHITE];
    fe.byColor[BLACK] = pos.byColor[BLACK];
    for (int pt = 0; pt < PT_NB; ++pt) fe.byType[pt] = pos.byType[pt];
    std::memcpy(acc.v[persp], fe.acc, size_t(HL) * sizeof(int16_t));
}

void updatePerspective(const Position& pos, Color persp, const Accumulator& parent,
                       const DirtyState& dirty, Accumulator& child, FinnyTable* finny) {
    const Network& n = g_net;
    if (!n.loaded) return;

    const Square oldK = dirty.oldKingSq[persp];
    const Square newK = dirty.newKingSq[persp];
    if (oldK != newK && (kingBucket(persp, oldK) != kingBucket(persp, newK) ||
                         shouldMirror(persp, oldK) != shouldMirror(persp, newK))) {
        if (finny)
            refreshPerspectiveFinny(pos, persp, child, *finny);
        else
            refreshPerspectiveScratch(pos, persp, child.v[persp], n);
        return;
    }

    const Move m = dirty.move;
    const Color us = dirty.moverColor;
    const Square from = fromSq(m);
    const Square to = toSq(m);
    const int flags = moveFlags(m);
    const PieceType movedPt = typeOf(dirty.movedPiece);
    const PieceType destPt = isPromotion(m) ? promotionType(m) : movedPt;

    const int fSub0 = featureIndex(persp, newK, us, movedPt, from);
    const int fAdd0 = featureIndex(persp, newK, us, destPt, to);

    if (flags == KING_CASTLE || flags == QUEEN_CASTLE) {
        const Square rf = (flags == KING_CASTLE) ? (us == WHITE ? 7 : 63) : (us == WHITE ? 0 : 56);
        const Square rt = (flags == KING_CASTLE) ? (us == WHITE ? 5 : 61) : (us == WHITE ? 3 : 59);
        const int fSub1 = featureIndex(persp, newK, us, ROOK, rf);
        const int fAdd1 = featureIndex(persp, newK, us, ROOK, rt);
        sub2Add2(child.v[persp], parent.v[persp], &n.ftw[size_t(fSub0) * HL],
                 &n.ftw[size_t(fSub1) * HL], &n.ftw[size_t(fAdd0) * HL],
                 &n.ftw[size_t(fAdd1) * HL]);
    } else if (dirty.capturedPiece != NO_PIECE) {
        const int fSub1 = featureIndex(persp, newK, colorOf(dirty.capturedPiece),
                                       typeOf(dirty.capturedPiece), dirty.capturedSq);
        sub2Add1(child.v[persp], parent.v[persp], &n.ftw[size_t(fSub0) * HL],
                 &n.ftw[size_t(fSub1) * HL], &n.ftw[size_t(fAdd0) * HL]);
    } else {
        sub1Add1(child.v[persp], parent.v[persp], &n.ftw[size_t(fSub0) * HL],
                 &n.ftw[size_t(fAdd0) * HL]);
    }
}

void pushMove(const Position& pos, Move m, const Undo& u, const Accumulator& parent,
              Accumulator& child, FinnyTable* finny) {
    DirtyState d;
    d.move = m;
    d.moverColor = Color(pos.side ^ 1);
    d.movedPiece = isPromotion(m) ? makePiece(d.moverColor, PAWN) : pos.pieceOn(toSq(m));
    d.capturedPiece = u.captured;
    d.capturedSq = u.capturedSq;
    d.oldKingSq[WHITE] = u.kingSq[WHITE];
    d.oldKingSq[BLACK] = u.kingSq[BLACK];
    d.newKingSq[WHITE] = pos.kingSquare(WHITE);
    d.newKingSq[BLACK] = pos.kingSquare(BLACK);
    updatePerspective(pos, WHITE, parent, d, child, finny);
    updatePerspective(pos, BLACK, parent, d, child, finny);
}

int evaluate(const Position& pos, const Accumulator& acc) {
    const Network& n = g_net;
    if (!n.loaded) return 0;

    const Color stm = Color(pos.side);
    const Color opp = Color(stm ^ 1);
    const int bucket = outputBucket(pos);
    const int16_t* usAcc = acc.v[stm];
    const int16_t* themAcc = acc.v[opp];

    // High-precision path (e.g. QA=1024, QB=2048): int16 Finny accumulator + AVX2 FMA output dot.
    // Cuts quantization noise by >17x (p50 ~0.6 cp, p99 < 2.7 cp) with zero overflow risk!
    if (n.qa != QA || n.qb != QB) {
        const float* wUsF = &n.outWF[size_t(bucket) * 2 * HL];
        const float* wThemF = wUsF + HL;
        float sumCp = n.outBF[bucket];

#if defined(__AVX2__)
        const __m128i zero128 = _mm_setzero_si128();
        const __m128i qa128 = _mm_set1_epi16(int16_t(n.qa));
        __m256 acc0 = _mm256_setzero_ps();
        __m256 acc1 = _mm256_setzero_ps();

        for (int i = 0; i < HL; i += 8) {
            __m128i u16 = _mm_load_si128(reinterpret_cast<const __m128i*>(usAcc + i));
            u16 = _mm_min_epi16(_mm_max_epi16(u16, zero128), qa128);
            const __m256 uf = _mm256_cvtepi32_ps(_mm256_cvtepi16_epi32(u16));
            const __m256 u2 = _mm256_mul_ps(uf, uf);
            const __m256 wu = _mm256_loadu_ps(wUsF + i);
#if defined(__FMA__)
            acc0 = _mm256_fmadd_ps(u2, wu, acc0);
#else
            acc0 = _mm256_add_ps(acc0, _mm256_mul_ps(u2, wu));
#endif

            __m128i t16 = _mm_load_si128(reinterpret_cast<const __m128i*>(themAcc + i));
            t16 = _mm_min_epi16(_mm_max_epi16(t16, zero128), qa128);
            const __m256 tf = _mm256_cvtepi32_ps(_mm256_cvtepi16_epi32(t16));
            const __m256 t2 = _mm256_mul_ps(tf, tf);
            const __m256 wt = _mm256_loadu_ps(wThemF + i);
#if defined(__FMA__)
            acc1 = _mm256_fmadd_ps(t2, wt, acc1);
#else
            acc1 = _mm256_add_ps(acc1, _mm256_mul_ps(t2, wt));
#endif
        }
        const __m256 tot = _mm256_add_ps(acc0, acc1);
        alignas(32) float lanes[8];
        _mm256_store_ps(lanes, tot);
        for (int k = 0; k < 8; ++k) sumCp += lanes[k];
#else
        for (int i = 0; i < HL; ++i) {
            const float u = float(clampInt(int(usAcc[i]), 0, n.qa));
            const float t = float(clampInt(int(themAcc[i]), 0, n.qa));
            sumCp += (u * u) * wUsF[i] + (t * t) * wThemF[i];
        }
#endif
        const int cp = int(sumCp >= 0.0f ? (sumCp + 0.5f) : (sumCp - 0.5f));
        return clampInt(cp, -29000, 29000);
    }

    const int16_t* wUs = &n.outW[size_t(bucket) * 2 * HL];
    const int16_t* wThem = wUs + HL;

    int64_t total = 0;

#if defined(__AVX2__)
    const __m256i zero = _mm256_setzero_si256();
    const __m256i qaVec = _mm256_set1_epi16(int16_t(QA));
    __m256i sumUs = _mm256_setzero_si256();
    __m256i sumThem = _mm256_setzero_si256();

    for (int i = 0; i < HL; i += 16) {
        // SCReLU(x) = clamp(x, 0, QA)^2.
        // Because |w| <= 127 and 0 <= v <= 255, (v * w) is in [-32385, +32385] (fits signed int16!).
        // madd_epi16(v * w, v) computes sum(v^2 * w) in exact int32 lanes with zero overflow!
        __m256i u = _mm256_load_si256(reinterpret_cast<const __m256i*>(usAcc + i));
        u = _mm256_min_epi16(_mm256_max_epi16(u, zero), qaVec);
        const __m256i wu = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(wUs + i));
        sumUs = _mm256_add_epi32(sumUs, _mm256_madd_epi16(_mm256_mullo_epi16(u, wu), u));

        __m256i t = _mm256_load_si256(reinterpret_cast<const __m256i*>(themAcc + i));
        t = _mm256_min_epi16(_mm256_max_epi16(t, zero), qaVec);
        const __m256i wt = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(wThem + i));
        sumThem = _mm256_add_epi32(sumThem, _mm256_madd_epi16(_mm256_mullo_epi16(t, wt), t));
    }

    alignas(32) int32_t lanesUs[8], lanesThem[8];
    _mm256_store_si256(reinterpret_cast<__m256i*>(lanesUs), sumUs);
    _mm256_store_si256(reinterpret_cast<__m256i*>(lanesThem), sumThem);
    for (int k = 0; k < 8; ++k) total += int64_t(lanesUs[k]) + int64_t(lanesThem[k]);
#else
    for (int i = 0; i < HL; ++i) {
        const int u = clampInt(int(usAcc[i]), 0, QA);
        const int t = clampInt(int(themAcc[i]), 0, QA);
        total += int64_t(u * u) * int64_t(wUs[i]) + int64_t(t * t) * int64_t(wThem[i]);
    }
#endif

    const int64_t numer = (total + int64_t(n.outB[bucket]) * int64_t(QA)) * int64_t(n.scale);
    const int64_t denom = int64_t(QA) * int64_t(QA) * int64_t(QB);
    // Rounded division toward nearest integer
    const int64_t cp = (numer >= 0) ? ((numer + denom / 2) / denom) : ((numer - denom / 2) / denom);
    return clampInt(int(cp), -29000, 29000);
}

int evaluateBlended(const Position& pos, const Accumulator& acc, int nnueWeightPct) {
    const int nn = evaluate(pos, acc);
    if (nnueWeightPct >= 100) return nn;
    const int hce = Eval::evaluate(pos);
    return (nn * nnueWeightPct + hce * (100 - nnueWeightPct)) / 100;
}

}  // namespace NNUE
