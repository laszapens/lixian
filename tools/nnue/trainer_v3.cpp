// Lixian V2 (离弦) - NNUE v3 (LXNN3) high-throughput CPU trainer.
//
// Architecture (LXNN3, shared-perspective HalfKP-bucketed SCReLU):
//   - Input:  K = 8 king buckets x 768 = 6144 features, horizontally mirrored
//             when perspective king file >= 4 (e..h). White & Black share FTW/FTB.
//   - Hidden: HL = LIXIAN_HL (default 512, multiple of 16) per perspective,
//             SCReLU(x) = clamp(x, 0, 1)^2, concatenated [us, them] -> 2 * HL.
//   - Output: OB = 8 material-count buckets, bucket = clamp((pieceCount - 2) / 4, 0, 7).
//   - Scale:  QA = 255, QB = 64, SCALE = 400.
//
// Compile (Linux/GCC, target cluster):
//   g++ -std=c++20 -O3 -march=x86-64 -mavx2 -mfma -mpopcnt -fopenmp \
//       trainer_v3.cpp -o trainer_v3
//
// Self-test gradients + quantization round-trip:
//   ./trainer_v3 --check-grad

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <numeric>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

#ifdef _OPENMP
#include <omp.h>
#else
inline int omp_get_thread_num() { return 0; }
inline int omp_get_max_threads() { return 1; }
inline void omp_set_num_threads(int) {}
inline double omp_get_wtime() {
    using clock = std::chrono::steady_clock;
    static const auto t0 = clock::now();
    return std::chrono::duration<double>(clock::now() - t0).count();
}
#endif

#ifdef __AVX2__
#include <immintrin.h>
#endif

namespace {

// =============================================================================
// Exact Shared Contract Constants (MUST match src/nnue.* bit-for-bit)
// =============================================================================
constexpr int K = 8;
constexpr int INPUT_DIM = K * 768;  // 6144

#ifndef LIXIAN_HL
#define LIXIAN_HL 512
#endif
constexpr int HL = LIXIAN_HL;
static_assert(HL % 16 == 0, "LIXIAN_HL must be a multiple of 16");

constexpr int OB = 8;
constexpr int QA = 255;
constexpr int QB = 64;
constexpr int SCALE = 400;
constexpr int MAX_ACTIVE = 32;

constexpr float WEIGHT_CLIP = 1.98f;  // 1.98 * 64 = 126.72 <= 127

constexpr char MAGIC_LXNN3[8] = {'L', 'X', 'N', 'N', '3', '\0', '\0', '\0'};
constexpr char MAGIC_CKPT3[8] = {'L', 'X', 'C', 'K', '3', '\0', '\0', '\0'};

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

inline int featureIndex(int persp, int perspKingSq, int piece, int sq) {
    const int relK = (persp == 0) ? perspKingSq : (perspKingSq ^ 56);
    const bool mirror = (perspKingSq & 7) >= 4;
    int rel = (persp == 0) ? sq : (sq ^ 56);
    if (mirror) rel ^= 7;
    const int bucket = KING_BUCKET[relK];
    const int colorIdx = ((piece / 6) == persp) ? 0 : 1;  // 0 = friendly, 1 = enemy
    return bucket * 768 + (colorIdx * 6 + (piece % 6)) * 64 + rel;
}

inline int outputBucket(int pieceCount) {
    return std::clamp((pieceCount - 2) / 4, 0, OB - 1);
}

inline int ctz64(uint64_t x) { return std::countr_zero(x); }
inline int popcount64(uint64_t x) { return std::popcount(x); }

inline float sigmoidf_safe(float x) {
    if (x >= 0.0f) {
        const float z = std::exp(-x);
        return 1.0f / (1.0f + z);
    } else {
        const float z = std::exp(x);
        return z / (1.0f + z);
    }
}

inline double sigmoid_d(double x) {
    if (x >= 0.0) {
        const double z = std::exp(-x);
        return 1.0 / (1.0 + z);
    } else {
        const double z = std::exp(x);
        return z / (1.0 + z);
    }
}

// =============================================================================
// Record Formats (v2 32-byte & legacy120 120-byte)
// =============================================================================
struct LixianV2Record {
    uint64_t occ;
    uint8_t  pcs[16];
    int16_t  cp;
    uint8_t  stm;
    uint8_t  wdl;      // 0=loss, 1=draw, 2=win (STM POV), 255=unknown
    uint8_t  flags;    // bit0=sharp/tactical, bit1=sacrifice
    uint8_t  depth;
    uint16_t game_id;
};
static_assert(sizeof(LixianV2Record) == 32, "LixianV2Record must be 32 bytes");

struct LegacyRecord {
    uint64_t occ[2];
    uint64_t piece[12];
    int16_t  cp;
    int8_t   result;
    int8_t   turn;
    uint8_t  pad[4];
};
static_assert(sizeof(LegacyRecord) == 120, "LegacyRecord must be 120 bytes");

// Precomputed attack tables for exact in-check filtering.
struct AttackTables {
    uint64_t knight[64]{};
    uint64_t king[64]{};

    AttackTables() {
        constexpr int knD[8][2] = {{-2,-1},{-2,1},{-1,-2},{-1,2},{1,-2},{1,2},{2,-1},{2,1}};
        constexpr int kiD[8][2] = {{-1,-1},{-1,0},{-1,1},{0,-1},{0,1},{1,-1},{1,0},{1,1}};
        for (int sq = 0; sq < 64; ++sq) {
            const int r = sq >> 3, f = sq & 7;
            for (auto& d : knD) {
                const int nr = r + d[0], nf = f + d[1];
                if (nr >= 0 && nr < 8 && nf >= 0 && nf < 8) knight[sq] |= 1ULL << (nr * 8 + nf);
            }
            for (auto& d : kiD) {
                const int nr = r + d[0], nf = f + d[1];
                if (nr >= 0 && nr < 8 && nf >= 0 && nf < 8) king[sq] |= 1ULL << (nr * 8 + nf);
            }
        }
    }
};
const AttackTables g_atk;

bool isInCheckBB(uint64_t occ, const uint64_t piece[12], int stm) {
    const uint64_t kbb = piece[stm * 6 + 5];
    if (!kbb) return true;
    const int ksq = ctz64(kbb);
    const int kr = ksq >> 3, kf = ksq & 7;
    const int eo = (stm ^ 1) * 6;

    // Enemy pawns
    const uint64_t ep = piece[eo + 0];
    if (stm == 0) {
        if (kr < 7) {
            if (kf > 0 && (ep & (1ULL << (ksq + 7)))) return true;
            if (kf < 7 && (ep & (1ULL << (ksq + 9)))) return true;
        }
    } else {
        if (kr > 0) {
            if (kf > 0 && (ep & (1ULL << (ksq - 9)))) return true;
            if (kf < 7 && (ep & (1ULL << (ksq - 7)))) return true;
        }
    }

    // Enemy knights & king
    if (g_atk.knight[ksq] & piece[eo + 1]) return true;
    if (g_atk.king[ksq] & piece[eo + 5]) return true;

    // Enemy orthogonal sliders (R, Q)
    const uint64_t rq = piece[eo + 3] | piece[eo + 4];
    if (rq) {
        constexpr int dOrtho[4][2] = {{1,0},{-1,0},{0,1},{0,-1}};
        for (auto& d : dOrtho) {
            int r = kr + d[0], f = kf + d[1];
            while (r >= 0 && r < 8 && f >= 0 && f < 8) {
                const uint64_t b = 1ULL << (r * 8 + f);
                if (occ & b) {
                    if (rq & b) return true;
                    break;
                }
                r += d[0];
                f += d[1];
            }
        }
    }

    // Enemy diagonal sliders (B, Q)
    const uint64_t bq = piece[eo + 2] | piece[eo + 4];
    if (bq) {
        constexpr int dDiag[4][2] = {{1,1},{1,-1},{-1,1},{-1,-1}};
        for (auto& d : dDiag) {
            int r = kr + d[0], f = kf + d[1];
            while (r >= 0 && r < 8 && f >= 0 && f < 8) {
                const uint64_t b = 1ULL << (r * 8 + f);
                if (occ & b) {
                    if (bq & b) return true;
                    break;
                }
                r += d[0];
                f += d[1];
            }
        }
    }
    return false;
}

bool validV2Record(const LixianV2Record& rec, int maxCp, bool skipCheck) {
    if (rec.stm > 1) return false;
    if (rec.wdl > 2 && rec.wdl != 255) return false;
    if (std::abs(int(rec.cp)) > maxCp) return false;
    const int pcCount = popcount64(rec.occ);
    if (pcCount < 2 || pcCount > 32) return false;

    int wKings = 0, bKings = 0;
    uint64_t pieceBB[12] = {};
    uint64_t bb = rec.occ;
    int idx = 0;
    while (bb) {
        const int sq = ctz64(bb);
        bb &= bb - 1;
        const int pc = (idx & 1) ? (rec.pcs[idx >> 1] >> 4) : (rec.pcs[idx >> 1] & 0x0F);
        if (pc < 0 || pc >= 12) return false;
        if (pc == 5) ++wKings;
        else if (pc == 11) ++bKings;
        if (skipCheck) pieceBB[pc] |= (1ULL << sq);
        ++idx;
    }
    if (wKings != 1 || bKings != 1) return false;
    if (skipCheck && isInCheckBB(rec.occ, pieceBB, rec.stm)) return false;
    return true;
}

bool convertLegacyToV2(const LegacyRecord& r, LixianV2Record& out, int maxCp, bool skipCheck) {
    if ((r.turn != 0 && r.turn != 1) || std::abs(int(r.cp)) > maxCp) return false;
    if (popcount64(r.piece[5]) != 1 || popcount64(r.piece[11]) != 1) return false;

    uint64_t occ = 0, colors[2] = {};
    int8_t sqPiece[64];
    std::memset(sqPiece, -1, sizeof(sqPiece));
    for (int pc = 0; pc < 12; ++pc) {
        uint64_t b = r.piece[pc];
        if (occ & b) return false;
        occ |= b;
        colors[pc / 6] |= b;
        while (b) {
            const int sq = ctz64(b);
            b &= b - 1;
            sqPiece[sq] = int8_t(pc);
        }
    }
    const int pcCount = popcount64(occ);
    if (pcCount < 2 || pcCount > 32) return false;
    if (colors[0] != r.occ[0] || colors[1] != r.occ[1]) return false;
    if (skipCheck && isInCheckBB(occ, r.piece, r.turn)) return false;

    std::memset(&out, 0, sizeof(out));
    out.occ = occ;
    uint64_t bb = occ;
    int idx = 0;
    while (bb) {
        const int sq = ctz64(bb);
        bb &= bb - 1;
        const int pc = sqPiece[sq];
        if (idx & 1) out.pcs[idx >> 1] |= uint8_t(pc << 4);
        else         out.pcs[idx >> 1] |= uint8_t(pc & 0x0F);
        ++idx;
    }
    out.cp = r.cp;
    out.stm = uint8_t(r.turn);
    out.wdl = 255;  // Legacy records: ignore result, treat as eval-only.
    out.flags = 0;
    out.depth = 0;
    out.game_id = 0;
    return true;
}

// Fast 64-bit splitmix/FNV hash of board position + stm (color-flip invariant
// so identical/color-mirrored boards always land in the same train/val split).
inline uint64_t mix64(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

uint64_t recordSplitKey(const LixianV2Record& rec) {
    // Compute forward hash and color-flipped hash, take min so mirrored pairs stay together.
    uint64_t h1 = 1469598103934665603ULL ^ mix64(rec.occ);
    uint64_t pieceBB[12] = {};
    uint64_t bb = rec.occ;
    int idx = 0;
    while (bb) {
        const int sq = ctz64(bb);
        bb &= bb - 1;
        const int pc = (idx & 1) ? (rec.pcs[idx >> 1] >> 4) : (rec.pcs[idx >> 1] & 0x0F);
        pieceBB[pc] |= (1ULL << sq);
        h1 ^= mix64(uint64_t(pc) * 67ULL + uint64_t(sq) + 1ULL);
        h1 *= 1099511628211ULL;
        ++idx;
    }
    h1 ^= uint64_t(rec.stm);
    h1 = mix64(h1);

    // Color-flipped board: swap colors (pc + 6) % 12, flip ranks (bswap64), flip stm.
    uint64_t occFlip = 0;
    uint64_t flipBB[12] = {};
    for (int pc = 0; pc < 12; ++pc) {
        // Vertical flip of bitboard = byte swap!
        uint64_t b = pieceBB[(pc + 6) % 12];
        uint64_t fb = ((b & 0x00000000000000FFULL) << 56) |
                      ((b & 0x000000000000FF00ULL) << 40) |
                      ((b & 0x0000000000FF0000ULL) << 24) |
                      ((b & 0x00000000FF000000ULL) << 8)  |
                      ((b & 0x000000FF00000000ULL) >> 8)  |
                      ((b & 0x0000FF0000000000ULL) >> 24) |
                      ((b & 0x00FF000000000000ULL) >> 40) |
                      ((b & 0xFF00000000000000ULL) >> 56);
        flipBB[pc] = fb;
        occFlip |= fb;
    }
    uint64_t h2 = 1469598103934665603ULL ^ mix64(occFlip);
    uint64_t fbb = occFlip;
    while (fbb) {
        const int sq = ctz64(fbb);
        fbb &= fbb - 1;
        const uint64_t bit = 1ULL << sq;
        int pc = 0;
        for (int p = 0; p < 12; ++p) {
            if (flipBB[p] & bit) { pc = p; break; }
        }
        h2 ^= mix64(uint64_t(pc) * 67ULL + uint64_t(sq) + 1ULL);
        h2 *= 1099511628211ULL;
    }
    h2 ^= uint64_t(rec.stm ^ 1);
    h2 = mix64(h2);

    return std::min(h1, h2);
}

// =============================================================================
// Decoded Sample
// =============================================================================
struct DecodedSample {
    int16_t feat[2][MAX_ACTIVE];
    int8_t  count[2];
    uint8_t stm;
    uint8_t bucket;
    float   target;
    float   weight;
};

inline void decodeV2Sample(const LixianV2Record& rec, float lambda, float sharpBoost,
                           float sacBoost, DecodedSample& s) {
    int sqs[MAX_ACTIVE];
    int pcs[MAX_ACTIVE];
    int n = 0;
    int wKingSq = -1, bKingSq = -1;

    uint64_t bb = rec.occ;
    while (bb && n < MAX_ACTIVE) {
        const int sq = ctz64(bb);
        bb &= bb - 1;
        const int pc = (n & 1) ? (rec.pcs[n >> 1] >> 4) : (rec.pcs[n >> 1] & 0x0F);
        sqs[n] = sq;
        pcs[n] = pc;
        if (pc == 5) wKingSq = sq;
        else if (pc == 11) bKingSq = sq;
        ++n;
    }

    s.count[0] = int8_t(n);
    s.count[1] = int8_t(n);
    for (int i = 0; i < n; ++i) {
        s.feat[0][i] = int16_t(featureIndex(0, wKingSq, pcs[i], sqs[i]));
        s.feat[1][i] = int16_t(featureIndex(1, bKingSq, pcs[i], sqs[i]));
    }
    s.stm = rec.stm;
    s.bucket = uint8_t(outputBucket(n));

    const float evalSig = sigmoidf_safe(float(rec.cp) / float(SCALE));
    if (rec.wdl != 255) {
        const float wdlTarget = 0.5f * float(rec.wdl);
        s.target = lambda * evalSig + (1.0f - lambda) * wdlTarget;
    } else {
        s.target = evalSig;
    }

    float w = 1.0f;
    if (sharpBoost != 1.0f || sacBoost > 0.0f) {
        const bool isSac = (rec.flags & 2u) != 0;
        const bool isFlagged = (rec.flags & 3u) != 0;
        const int absCp = std::abs(int(rec.cp));
        const bool isSharpBand = (n >= 18 && absCp >= 100 && absCp <= 700);
        if (isSac && sacBoost > 0.0f) {
            w = sacBoost;
        } else if (isFlagged || isSharpBand) {
            w = sharpBoost;
        }
    }
    s.weight = w;
}

// =============================================================================
// Network & Quantization
// =============================================================================
struct Net {
    std::vector<float> ftw;    // [INPUT_DIM * HL]
    std::vector<float> ftb;    // [HL]
    std::vector<float> out_w;  // [OB * 2 * HL]
    std::vector<float> out_b;  // [OB]

    void allocate() {
        ftw.assign(size_t(INPUT_DIM) * HL, 0.0f);
        ftb.assign(HL, 0.0f);
        out_w.assign(size_t(OB) * 2 * HL, 0.0f);
        out_b.assign(OB, 0.0f);
    }

    void init(std::mt19937& rng) {
        allocate();
        // ~22 active features per board: std(ftw) = 1 / sqrt(2 * HL) keeps the
        // accumulator std near ~0.15 so SCReLU sits cleanly in (0, 1).
        std::normal_distribution<float> dFt(0.0f, 1.0f / std::sqrt(float(2 * HL)));
        std::normal_distribution<float> dOut(0.0f, 1.0f / std::sqrt(float(2 * HL)));
        for (float& w : ftw) w = std::clamp(dFt(rng), -WEIGHT_CLIP, WEIGHT_CLIP);
        std::fill(ftb.begin(), ftb.end(), 0.0f);
        for (float& w : out_w) w = std::clamp(dOut(rng), -WEIGHT_CLIP, WEIGHT_CLIP);
        std::fill(out_b.begin(), out_b.end(), 0.0f);
    }
};

struct QuantizedNet {
    std::vector<int16_t> ftw;    // [INPUT_DIM * HL]
    std::vector<int16_t> ftb;    // [HL]
    std::vector<int16_t> out_w;  // [OB * 2 * HL]
    std::vector<int32_t> out_b;  // [OB]
};

QuantizedNet quantizeNet(const Net& net) {
    QuantizedNet q;
    q.ftw.resize(net.ftw.size());
    q.ftb.resize(net.ftb.size());
    q.out_w.resize(net.out_w.size());
    q.out_b.resize(net.out_b.size());

    for (size_t i = 0; i < net.ftw.size(); ++i)
        q.ftw[i] = int16_t(std::clamp<long>(std::lround(net.ftw[i] * float(QA)), -32000L, 32000L));
    for (size_t i = 0; i < net.ftb.size(); ++i)
        q.ftb[i] = int16_t(std::clamp<long>(std::lround(net.ftb[i] * float(QA)), -32000L, 32000L));
    for (size_t i = 0; i < net.out_w.size(); ++i)
        q.out_w[i] = int16_t(std::clamp<long>(std::lround(net.out_w[i] * float(QB)), -127L, 127L));
    for (size_t i = 0; i < net.out_b.size(); ++i)
        q.out_b[i] = int32_t(std::lround(net.out_b[i] * float(QA * QB)));
    return q;
}

void atomicRename(const std::string& tmpPath, const std::string& dstPath) {
    std::error_code ec;
    std::filesystem::rename(tmpPath, dstPath, ec);
    if (ec) {
        // On Windows, rename fails if target exists; remove then rename.
        std::error_code ec2;
        std::filesystem::remove(dstPath, ec2);
        ec.clear();
        std::filesystem::rename(tmpPath, dstPath, ec);
        if (ec) {
            throw std::runtime_error("failed to rename " + tmpPath + " -> " + dstPath + ": " + ec.message());
        }
    }
}

void ensureParentDir(const std::string& path) {
    const std::filesystem::path p(path);
    if (p.has_parent_path() && !p.parent_path().empty()) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
    }
}

void writeLXNN3Stream(const Net& net, std::ostream& f) {
    const QuantizedNet q = quantizeNet(net);
    const int32_t header[6] = {K, HL, OB, QA, QB, SCALE};
    f.write(MAGIC_LXNN3, 8);
    f.write(reinterpret_cast<const char*>(header), sizeof(header));
    f.write(reinterpret_cast<const char*>(q.ftw.data()), std::streamsize(q.ftw.size() * sizeof(int16_t)));
    f.write(reinterpret_cast<const char*>(q.ftb.data()), std::streamsize(q.ftb.size() * sizeof(int16_t)));
    f.write(reinterpret_cast<const char*>(q.out_w.data()), std::streamsize(q.out_w.size() * sizeof(int16_t)));
    f.write(reinterpret_cast<const char*>(q.out_b.data()), std::streamsize(q.out_b.size() * sizeof(int32_t)));
}

void writeLXNN3(const Net& net, const std::string& path) {
    ensureParentDir(path);
    const std::string tmp = path + ".tmp";
    std::ofstream f(tmp, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open output file: " + tmp);
    writeLXNN3Stream(net, f);
    f.flush();
    if (!f) throw std::runtime_error("write failed: " + tmp);
    f.close();
    atomicRename(tmp, path);
}

// =============================================================================
// AdamW Optimizer State & Float32 Checkpoint
// =============================================================================
struct AdamState {
    std::vector<float> m_ftw, v_ftw;
    std::vector<float> m_ftb, v_ftb;
    std::vector<float> m_ow, v_ow;
    std::vector<float> m_ob, v_ob;
    int64_t step = 0;

    void reset(const Net& net) {
        m_ftw.assign(net.ftw.size(), 0.0f);
        v_ftw.assign(net.ftw.size(), 0.0f);
        m_ftb.assign(net.ftb.size(), 0.0f);
        v_ftb.assign(net.ftb.size(), 0.0f);
        m_ow.assign(net.out_w.size(), 0.0f);
        v_ow.assign(net.out_w.size(), 0.0f);
        m_ob.assign(net.out_b.size(), 0.0f);
        v_ob.assign(net.out_b.size(), 0.0f);
        step = 0;
    }
};

void writeCheckpoint(const Net& net, const AdamState& adam, int epoch, const std::string& path) {
    ensureParentDir(path);
    const std::string tmp = path + ".tmp";
    std::ofstream f(tmp, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open checkpoint: " + tmp);

    const int32_t header[6] = {K, HL, OB, QA, QB, SCALE};
    const int64_t stepVal = adam.step;
    const int32_t epochVal = epoch;
    const int32_t hasAdam = 1;

    f.write(MAGIC_CKPT3, 8);
    f.write(reinterpret_cast<const char*>(header), sizeof(header));
    f.write(reinterpret_cast<const char*>(&stepVal), sizeof(stepVal));
    f.write(reinterpret_cast<const char*>(&epochVal), sizeof(epochVal));
    f.write(reinterpret_cast<const char*>(&hasAdam), sizeof(hasAdam));

    auto wr = [&](const std::vector<float>& v) {
        f.write(reinterpret_cast<const char*>(v.data()), std::streamsize(v.size() * sizeof(float)));
    };
    wr(net.ftw);
    wr(net.ftb);
    wr(net.out_w);
    wr(net.out_b);
    wr(adam.m_ftw);
    wr(adam.v_ftw);
    wr(adam.m_ftb);
    wr(adam.v_ftb);
    wr(adam.m_ow);
    wr(adam.v_ow);
    wr(adam.m_ob);
    wr(adam.v_ob);

    f.flush();
    if (!f) throw std::runtime_error("checkpoint write failed: " + tmp);
    f.close();
    atomicRename(tmp, path);
}

int loadResume(const std::string& path, Net& net, AdamState& adam, bool resetAdam) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open resume file: " + path);

    char magic[8] = {};
    f.read(magic, 8);
    if (!f) throw std::runtime_error("failed to read magic from: " + path);

    int32_t header[6] = {};
    f.read(reinterpret_cast<char*>(header), sizeof(header));
    if (!f) throw std::runtime_error("failed to read header from: " + path);
    if (header[0] != K || header[1] != HL || header[2] != OB ||
        header[3] != QA || header[4] != QB || header[5] != SCALE) {
        throw std::runtime_error("architecture mismatch in resume file: " + path);
    }

    net.allocate();
    adam.reset(net);

    if (std::memcmp(magic, MAGIC_CKPT3, 8) == 0) {
        int64_t stepVal = 0;
        int32_t epochVal = 0, hasAdam = 0;
        f.read(reinterpret_cast<char*>(&stepVal), sizeof(stepVal));
        f.read(reinterpret_cast<char*>(&epochVal), sizeof(epochVal));
        f.read(reinterpret_cast<char*>(&hasAdam), sizeof(hasAdam));

        auto rd = [&](std::vector<float>& v) {
            f.read(reinterpret_cast<char*>(v.data()), std::streamsize(v.size() * sizeof(float)));
        };
        rd(net.ftw);
        rd(net.ftb);
        rd(net.out_w);
        rd(net.out_b);
        if (hasAdam && !resetAdam) {
            rd(adam.m_ftw);
            rd(adam.v_ftw);
            rd(adam.m_ftb);
            rd(adam.v_ftb);
            rd(adam.m_ow);
            rd(adam.v_ow);
            rd(adam.m_ob);
            rd(adam.v_ob);
            adam.step = stepVal;
        }
        if (!f) throw std::runtime_error("truncated checkpoint file: " + path);
        return resetAdam ? 0 : epochVal;
    }

    if (std::memcmp(magic, MAGIC_LXNN3, 8) == 0) {
        // Fallback: dequantize an LXNN3 binary weights file.
        std::vector<int16_t> qftw(net.ftw.size()), qftb(net.ftb.size()), qow(net.out_w.size());
        std::vector<int32_t> qob(net.out_b.size());
        f.read(reinterpret_cast<char*>(qftw.data()), std::streamsize(qftw.size() * sizeof(int16_t)));
        f.read(reinterpret_cast<char*>(qftb.data()), std::streamsize(qftb.size() * sizeof(int16_t)));
        f.read(reinterpret_cast<char*>(qow.data()), std::streamsize(qow.size() * sizeof(int16_t)));
        f.read(reinterpret_cast<char*>(qob.data()), std::streamsize(qob.size() * sizeof(int32_t)));
        if (!f) throw std::runtime_error("truncated LXNN3 file: " + path);
        for (size_t i = 0; i < net.ftw.size(); ++i) net.ftw[i] = float(qftw[i]) / float(QA);
        for (size_t i = 0; i < net.ftb.size(); ++i) net.ftb[i] = float(qftb[i]) / float(QA);
        for (size_t i = 0; i < net.out_w.size(); ++i) net.out_w[i] = float(qow[i]) / float(QB);
        for (size_t i = 0; i < net.out_b.size(); ++i) net.out_b[i] = float(qob[i]) / float(QA * QB);
        return 0;
    }

    throw std::runtime_error("unrecognized resume file magic: " + path);
}

// =============================================================================
// SIMD Helpers (AVX2 + FMA with clean portable fallback)
// =============================================================================
#ifdef __AVX2__
inline __m256 fmadd256(__m256 a, __m256 b, __m256 c) {
#ifdef __FMA__
    return _mm256_fmadd_ps(a, b, c);
#else
    return _mm256_add_ps(_mm256_mul_ps(a, b), c);
#endif
}

inline float hsum256(__m256 v) {
    __m128 lo = _mm256_castps256_ps128(v);
    __m128 hi = _mm256_extractf128_ps(v, 1);
    __m128 s = _mm_add_ps(lo, hi);
    s = _mm_add_ps(s, _mm_movehl_ps(s, s));
    s = _mm_add_ss(s, _mm_shuffle_ps(s, s, 1));
    return _mm_cvtss_f32(s);
}
#endif

inline void vecAddHL(float* __restrict dst, const float* __restrict src) {
#ifdef __AVX2__
    for (int i = 0; i < HL; i += 16) {
        __m256 a0 = _mm256_loadu_ps(dst + i);
        __m256 b0 = _mm256_loadu_ps(src + i);
        __m256 a1 = _mm256_loadu_ps(dst + i + 8);
        __m256 b1 = _mm256_loadu_ps(src + i + 8);
        _mm256_storeu_ps(dst + i, _mm256_add_ps(a0, b0));
        _mm256_storeu_ps(dst + i + 8, _mm256_add_ps(a1, b1));
    }
#else
    for (int i = 0; i < HL; ++i) dst[i] += src[i];
#endif
}

// =============================================================================
// Thread-Local Sparse Gradient Buffers (O(1) Stamp Clearing)
// =============================================================================
struct ThreadGrads {
    std::vector<float>    d_ftw;   // [INPUT_DIM * HL]
    std::vector<uint32_t> stamp;   // [INPUT_DIM]
    uint32_t              gen = 1;
    std::vector<int>      touched;
    alignas(32) float     d_ftb[HL]{};
    alignas(32) float     d_out_w[OB * 2 * HL]{};
    float                 d_out_b[OB]{};

    void allocate() {
        d_ftw.assign(size_t(INPUT_DIM) * HL, 0.0f);
        stamp.assign(INPUT_DIM, 0);
        gen = 1;
        touched.reserve(4096);
        std::memset(d_ftb, 0, sizeof(d_ftb));
        std::memset(d_out_w, 0, sizeof(d_out_w));
        std::memset(d_out_b, 0, sizeof(d_out_b));
    }

    void zeroSmall() {
        std::memset(d_ftb, 0, sizeof(d_ftb));
        std::memset(d_out_w, 0, sizeof(d_out_w));
        std::memset(d_out_b, 0, sizeof(d_out_b));
        touched.clear();
    }

    void zeroAll() {
        for (int row : touched) {
            std::memset(&d_ftw[size_t(row) * HL], 0, sizeof(float) * HL);
            stamp[size_t(row)] = 0;
        }
        zeroSmall();
    }

    inline float* row(int feature) {
        if (stamp[size_t(feature)] != gen) {
            stamp[size_t(feature)] = gen;
            touched.push_back(feature);
        }
        return &d_ftw[size_t(feature) * HL];
    }
};

// =============================================================================
// Forward & Backward Passes
// =============================================================================
float forwardFloat(const Net& net, const DecodedSample& s) {
    alignas(32) float accUs[HL];
    alignas(32) float accThem[HL];

    const int usP = s.stm;
    const int themP = s.stm ^ 1;
    std::memcpy(accUs, net.ftb.data(), sizeof(float) * HL);
    std::memcpy(accThem, net.ftb.data(), sizeof(float) * HL);

    for (int k = 0; k < s.count[usP]; ++k)
        vecAddHL(accUs, &net.ftw[size_t(s.feat[usP][k]) * HL]);
    for (int k = 0; k < s.count[themP]; ++k)
        vecAddHL(accThem, &net.ftw[size_t(s.feat[themP][k]) * HL]);

    const float* owUs = &net.out_w[size_t(s.bucket) * 2 * HL];
    const float* owThem = owUs + HL;

    float sum = net.out_b[s.bucket];
#ifdef __AVX2__
    const __m256 vZero = _mm256_setzero_ps();
    const __m256 vOne = _mm256_set1_ps(1.0f);
    __m256 vSum0 = _mm256_setzero_ps();
    __m256 vSum1 = _mm256_setzero_ps();
    for (int i = 0; i < HL; i += 8) {
        __m256 u = _mm256_min_ps(_mm256_max_ps(_mm256_load_ps(accUs + i), vZero), vOne);
        __m256 t = _mm256_min_ps(_mm256_max_ps(_mm256_load_ps(accThem + i), vZero), vOne);
        vSum0 = fmadd256(_mm256_mul_ps(u, u), _mm256_loadu_ps(owUs + i), vSum0);
        vSum1 = fmadd256(_mm256_mul_ps(t, t), _mm256_loadu_ps(owThem + i), vSum1);
    }
    sum += hsum256(_mm256_add_ps(vSum0, vSum1));
#else
    for (int i = 0; i < HL; ++i) {
        const float u = std::clamp(accUs[i], 0.0f, 1.0f);
        const float t = std::clamp(accThem[i], 0.0f, 1.0f);
        sum += (u * u) * owUs[i] + (t * t) * owThem[i];
    }
#endif
    return sum;
}

inline float evalLossAndGrad(float out, float target, float weight, float lossPower, float& dOut) {
    const float pred = sigmoidf_safe(out);
    const float err = pred - target;
    float loss = 0.0f;
    float dL_dpred = 0.0f;

    if (lossPower == 2.0f) {
        loss = weight * err * err;
        dL_dpred = 2.0f * weight * err;
    } else if (lossPower == 2.5f) {
        const float ae = std::abs(err);
        const float sq = std::sqrt(ae);
        loss = weight * ae * ae * sq;
        dL_dpred = 2.5f * weight * err * sq;
    } else {
        const float ae = std::abs(err);
        loss = weight * std::pow(ae, lossPower);
        dL_dpred = (ae > 0.0f) ? (weight * lossPower * err * std::pow(ae, lossPower - 2.0f)) : 0.0f;
    }
    dOut = dL_dpred * pred * (1.0f - pred);
    return loss;
}

float trainOne(const Net& net, const DecodedSample& s, ThreadGrads& tg, float lossPower) {
    alignas(32) float accUs[HL];
    alignas(32) float accThem[HL];

    const int usP = s.stm;
    const int themP = s.stm ^ 1;
    std::memcpy(accUs, net.ftb.data(), sizeof(float) * HL);
    std::memcpy(accThem, net.ftb.data(), sizeof(float) * HL);

    for (int k = 0; k < s.count[usP]; ++k)
        vecAddHL(accUs, &net.ftw[size_t(s.feat[usP][k]) * HL]);
    for (int k = 0; k < s.count[themP]; ++k)
        vecAddHL(accThem, &net.ftw[size_t(s.feat[themP][k]) * HL]);

    const size_t owOff = size_t(s.bucket) * 2 * HL;
    const float* owUs = &net.out_w[owOff];
    const float* owThem = owUs + HL;

    float out = net.out_b[s.bucket];
#ifdef __AVX2__
    const __m256 vZero = _mm256_setzero_ps();
    const __m256 vOne = _mm256_set1_ps(1.0f);
    __m256 vSum0 = _mm256_setzero_ps();
    __m256 vSum1 = _mm256_setzero_ps();
    for (int i = 0; i < HL; i += 8) {
        __m256 u = _mm256_min_ps(_mm256_max_ps(_mm256_load_ps(accUs + i), vZero), vOne);
        __m256 t = _mm256_min_ps(_mm256_max_ps(_mm256_load_ps(accThem + i), vZero), vOne);
        vSum0 = fmadd256(_mm256_mul_ps(u, u), _mm256_loadu_ps(owUs + i), vSum0);
        vSum1 = fmadd256(_mm256_mul_ps(t, t), _mm256_loadu_ps(owThem + i), vSum1);
    }
    out += hsum256(_mm256_add_ps(vSum0, vSum1));
#else
    for (int i = 0; i < HL; ++i) {
        const float u = std::clamp(accUs[i], 0.0f, 1.0f);
        const float t = std::clamp(accThem[i], 0.0f, 1.0f);
        out += (u * u) * owUs[i] + (t * t) * owThem[i];
    }
#endif

    float dOut = 0.0f;
    const float loss = evalLossAndGrad(out, s.target, s.weight, lossPower, dOut);

    tg.d_out_b[s.bucket] += dOut;
    float* dowUs = &tg.d_out_w[owOff];
    float* dowThem = dowUs + HL;

    alignas(32) float daUs[HL];
    alignas(32) float daThem[HL];

#ifdef __AVX2__
    const __m256 vdOut = _mm256_set1_ps(dOut);
    const __m256 v2dOut = _mm256_set1_ps(2.0f * dOut);
    for (int i = 0; i < HL; i += 8) {
        __m256 au = _mm256_load_ps(accUs + i);
        __m256 at = _mm256_load_ps(accThem + i);
        __m256 u = _mm256_min_ps(_mm256_max_ps(au, vZero), vOne);
        __m256 t = _mm256_min_ps(_mm256_max_ps(at, vZero), vOne);

        __m256 su = _mm256_mul_ps(u, u);
        __m256 st = _mm256_mul_ps(t, t);
        _mm256_store_ps(dowUs + i, fmadd256(vdOut, su, _mm256_load_ps(dowUs + i)));
        _mm256_store_ps(dowThem + i, fmadd256(vdOut, st, _mm256_load_ps(dowThem + i)));

        // Exact SCReLU derivative: 2*x for 0 < x < 1, else 0.
        __m256 maskU = _mm256_and_ps(_mm256_cmp_ps(au, vZero, _CMP_GT_OQ),
                                     _mm256_cmp_ps(au, vOne, _CMP_LT_OQ));
        __m256 maskT = _mm256_and_ps(_mm256_cmp_ps(at, vZero, _CMP_GT_OQ),
                                     _mm256_cmp_ps(at, vOne, _CMP_LT_OQ));

        __m256 owu = _mm256_loadu_ps(owUs + i);
        __m256 owt = _mm256_loadu_ps(owThem + i);
        __m256 gu = _mm256_and_ps(maskU, _mm256_mul_ps(_mm256_mul_ps(v2dOut, owu), u));
        __m256 gt = _mm256_and_ps(maskT, _mm256_mul_ps(_mm256_mul_ps(v2dOut, owt), t));

        _mm256_store_ps(daUs + i, gu);
        _mm256_store_ps(daThem + i, gt);

        __m256 fb = _mm256_load_ps(tg.d_ftb + i);
        _mm256_store_ps(tg.d_ftb + i, _mm256_add_ps(fb, _mm256_add_ps(gu, gt)));
    }
#else
    for (int i = 0; i < HL; ++i) {
        const float au = accUs[i];
        const float at = accThem[i];
        const float u = std::clamp(au, 0.0f, 1.0f);
        const float t = std::clamp(at, 0.0f, 1.0f);
        dowUs[i] += dOut * u * u;
        dowThem[i] += dOut * t * t;

        const float gu = (au > 0.0f && au < 1.0f) ? (2.0f * dOut * owUs[i] * au) : 0.0f;
        const float gt = (at > 0.0f && at < 1.0f) ? (2.0f * dOut * owThem[i] * at) : 0.0f;
        daUs[i] = gu;
        daThem[i] = gt;
        tg.d_ftb[i] += gu + gt;
    }
#endif

    // Scatter sparse gradients to shared FTW rows.
    for (int k = 0; k < s.count[usP]; ++k)
        vecAddHL(tg.row(s.feat[usP][k]), daUs);
    for (int k = 0; k < s.count[themP]; ++k)
        vecAddHL(tg.row(s.feat[themP][k]), daThem);

    return loss;
}

// =============================================================================
// Parallel Reduction + AVX2 AdamW + Weight Clipping
// =============================================================================
inline void adamWVec(float* __restrict pw, float* __restrict pm, float* __restrict pv,
                     const float* __restrict pg, int n, float lr, float wd,
                     float inv_c1, float inv_c2, bool clip) {
    constexpr float b1 = 0.9f, b2 = 0.999f, eps = 1e-8f;
    const float decay = 1.0f - lr * wd;

    int i = 0;
#ifdef __AVX2__
    const __m256 vb1 = _mm256_set1_ps(b1);
    const __m256 v1mb1 = _mm256_set1_ps(1.0f - b1);
    const __m256 vb2 = _mm256_set1_ps(b2);
    const __m256 v1mb2 = _mm256_set1_ps(1.0f - b2);
    const __m256 vInvC1 = _mm256_set1_ps(inv_c1);
    const __m256 vInvC2 = _mm256_set1_ps(inv_c2);
    const __m256 vLr = _mm256_set1_ps(lr);
    const __m256 vDecay = _mm256_set1_ps(decay);
    const __m256 vEps = _mm256_set1_ps(eps);
    const __m256 vLo = _mm256_set1_ps(-WEIGHT_CLIP);
    const __m256 vHi = _mm256_set1_ps(WEIGHT_CLIP);

    for (; i + 8 <= n; i += 8) {
        __m256 g = _mm256_loadu_ps(pg + i);
        __m256 m = fmadd256(vb1, _mm256_loadu_ps(pm + i), _mm256_mul_ps(v1mb1, g));
        __m256 v = fmadd256(vb2, _mm256_loadu_ps(pv + i), _mm256_mul_ps(v1mb2, _mm256_mul_ps(g, g)));
        _mm256_storeu_ps(pm + i, m);
        _mm256_storeu_ps(pv + i, v);

        __m256 mhat = _mm256_mul_ps(m, vInvC1);
        __m256 vhat = _mm256_mul_ps(v, vInvC2);
        __m256 denom = _mm256_add_ps(_mm256_sqrt_ps(vhat), vEps);
        __m256 w = _mm256_loadu_ps(pw + i);
        w = _mm256_sub_ps(_mm256_mul_ps(w, vDecay), _mm256_mul_ps(vLr, _mm256_div_ps(mhat, denom)));
        if (clip) w = _mm256_min_ps(_mm256_max_ps(w, vLo), vHi);
        _mm256_storeu_ps(pw + i, w);
    }
#endif
    for (; i < n; ++i) {
        const float gk = pg[i];
        const float mk = b1 * pm[i] + (1.0f - b1) * gk;
        const float vk = b2 * pv[i] + (1.0f - b2) * gk * gk;
        pm[i] = mk;
        pv[i] = vk;
        float wk = pw[i] * decay - lr * (mk * inv_c1) / (std::sqrt(vk * inv_c2) + eps);
        if (clip) wk = std::clamp(wk, -WEIGHT_CLIP, WEIGHT_CLIP);
        pw[i] = wk;
    }
}

void reduceAndStepParallel(Net& net, AdamState& adam, std::vector<ThreadGrads>& locals,
                           float invWeight, float lr, float wd) {
    ++adam.step;
    constexpr double b1 = 0.9, b2 = 0.999;
    const float inv_c1 = float(1.0 / (1.0 - std::pow(b1, double(adam.step))));
    const float inv_c2 = float(1.0 / (1.0 - std::pow(b2, double(adam.step))));
    const int nThreads = int(locals.size());

    // 1. Parallel reduction + AdamW + zeroing of touched FTW rows across all threads.
    #pragma omp parallel for schedule(static)
    for (int f = 0; f < INPUT_DIM; ++f) {
        alignas(32) float gradRow[HL];
        std::memset(gradRow, 0, sizeof(gradRow));
        bool anyTouched = false;
        for (int t = 0; t < nThreads; ++t) {
            if (locals[t].stamp[size_t(f)] == locals[t].gen) {
                anyTouched = true;
                float* src = &locals[t].d_ftw[size_t(f) * HL];
                vecAddHL(gradRow, src);
                std::memset(src, 0, sizeof(float) * HL);
                locals[t].stamp[size_t(f)] = 0;
            }
        }
        if (anyTouched) {
#ifdef __AVX2__
            const __m256 vInv = _mm256_set1_ps(invWeight);
            for (int i = 0; i < HL; i += 8)
                _mm256_store_ps(gradRow + i, _mm256_mul_ps(_mm256_load_ps(gradRow + i), vInv));
#else
            for (int i = 0; i < HL; ++i) gradRow[i] *= invWeight;
#endif
        }
        const size_t off = size_t(f) * HL;
        adamWVec(&net.ftw[off], &adam.m_ftw[off], &adam.v_ftw[off], gradRow, HL,
                 lr, wd, inv_c1, inv_c2, /*clip=*/true);
    }

    // 2. Reduce & step small dense tensors (ftb, out_w, out_b).
    alignas(32) float g_ftb[HL]{};
    alignas(32) float g_ow[OB * 2 * HL]{};
    float g_ob[OB]{};

    for (int t = 0; t < nThreads; ++t) {
        vecAddHL(g_ftb, locals[t].d_ftb);
        for (int k = 0; k < OB * 2 * HL; ++k) g_ow[k] += locals[t].d_out_w[k];
        for (int b = 0; b < OB; ++b) g_ob[b] += locals[t].d_out_b[b];
        locals[t].zeroSmall();
    }

    for (int i = 0; i < HL; ++i) g_ftb[i] *= invWeight;
    for (int k = 0; k < OB * 2 * HL; ++k) g_ow[k] *= invWeight;
    for (int b = 0; b < OB; ++b) g_ob[b] *= invWeight;

    // Biases get wd = 0.0f; ftb and out_w are clipped to [-1.98, 1.98], out_b is int32 so unclipped.
    adamWVec(net.ftb.data(), adam.m_ftb.data(), adam.v_ftb.data(), g_ftb, HL,
             lr, /*wd=*/0.0f, inv_c1, inv_c2, /*clip=*/true);
    adamWVec(net.out_w.data(), adam.m_ow.data(), adam.v_ow.data(), g_ow, OB * 2 * HL,
             lr, wd, inv_c1, inv_c2, /*clip=*/true);
    adamWVec(net.out_b.data(), adam.m_ob.data(), adam.v_ob.data(), g_ob, OB,
             lr, /*wd=*/0.0f, inv_c1, inv_c2, /*clip=*/false);
}

// =============================================================================
// Data Discovery & Auto-Format Detection
// =============================================================================
enum class FileFormat { Auto, V2, Legacy120 };

struct InputFile {
    std::string path;
    FileFormat  format;
    size_t      recordCount;
};

FileFormat detectFileFormat(const std::string& path, FileFormat hint) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error("cannot open input file: " + path);
    const auto sz = f.tellg();
    if (sz <= 0) throw std::runtime_error("empty input file: " + path);
    const size_t bytes = size_t(sz);

    if (hint == FileFormat::V2) {
        if (bytes % sizeof(LixianV2Record) != 0)
            throw std::runtime_error("v2 file size not a multiple of 32 bytes: " + path);
        return FileFormat::V2;
    }
    if (hint == FileFormat::Legacy120) {
        if (bytes % sizeof(LegacyRecord) != 0)
            throw std::runtime_error("legacy120 file size not a multiple of 120 bytes: " + path);
        return FileFormat::Legacy120;
    }

    // Auto detection: extension hint + divisibility + content validation.
    const std::string ext = std::filesystem::path(path).extension().string();
    const bool div32 = (bytes % sizeof(LixianV2Record) == 0);
    const bool div120 = (bytes % sizeof(LegacyRecord) == 0);

    if (ext == ".v2" || ext == ".v2bin") {
        if (!div32) throw std::runtime_error(".v2 file not multiple of 32 bytes: " + path);
        return FileFormat::V2;
    }
    if (div32 && !div120) return FileFormat::V2;
    if (div120 && !div32) return FileFormat::Legacy120;
    if (!div32 && !div120)
        throw std::runtime_error("file size not divisible by 32 or 120: " + path);

    // Both divisible (multiple of 480 bytes): probe first up to 16 records.
    int v2Valid = 0, legValid = 0;
    f.seekg(0);
    for (int i = 0; i < 16; ++i) {
        LixianV2Record r2{};
        if (!f.read(reinterpret_cast<char*>(&r2), sizeof(r2))) break;
        if (validV2Record(r2, 32000, false)) ++v2Valid;
    }
    f.clear();
    f.seekg(0);
    for (int i = 0; i < 16; ++i) {
        LegacyRecord rl{};
        if (!f.read(reinterpret_cast<char*>(&rl), sizeof(rl))) break;
        LixianV2Record dummy{};
        if (convertLegacyToV2(rl, dummy, 32000, false)) ++legValid;
    }
    return (legValid > v2Valid) ? FileFormat::Legacy120 : FileFormat::V2;
}

std::vector<InputFile> discoverInputs(const std::string& dataSpec, FileFormat formatHint) {
    namespace fs = std::filesystem;
    std::vector<std::string> paths;
    std::stringstream ss(dataSpec);
    std::string token;
    while (std::getline(ss, token, ',')) {
        // Trim whitespace
        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.front()))) token.erase(token.begin());
        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) token.pop_back();
        if (token.empty()) continue;

        const fs::path p(token);
        if (!fs::exists(p)) throw std::runtime_error("data path does not exist: " + token);
        if (fs::is_regular_file(p)) {
            paths.push_back(p.string());
        } else if (fs::is_directory(p)) {
            std::vector<std::string> dirFiles;
            for (const auto& entry : fs::directory_iterator(p)) {
                if (!entry.is_regular_file()) continue;
                const std::string name = entry.path().filename().string();
                if (name.empty() || name[0] == '.') continue;
                const std::string ext = entry.path().extension().string();
                if (ext == ".v2" || ext == ".v2bin" || ext == ".bin" || ext == ".dat") {
                    if (entry.file_size() > 0) dirFiles.push_back(entry.path().string());
                }
            }
            std::sort(dirFiles.begin(), dirFiles.end());
            paths.insert(paths.end(), dirFiles.begin(), dirFiles.end());
        }
    }

    std::vector<InputFile> out;
    for (const auto& p : paths) {
        const FileFormat fmt = detectFileFormat(p, formatHint);
        const size_t bytes = fs::file_size(p);
        const size_t recSize = (fmt == FileFormat::V2) ? sizeof(LixianV2Record) : sizeof(LegacyRecord);
        out.push_back({p, fmt, bytes / recSize});
    }
    return out;
}

// Stream-read records from one file into callback fn(const LixianV2Record&)
template <typename Fn>
void readInputFile(const InputFile& inf, int maxCpV2, int maxCpLegacy,
                   bool skipCheckV2, bool skipCheckLegacy, size_t& rawCount,
                   size_t& invalidCount, Fn&& onRecord) {
    std::ifstream f(inf.path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot read file: " + inf.path);

    if (inf.format == FileFormat::V2) {
        constexpr size_t CHUNK = 65536;
        std::vector<LixianV2Record> buf(CHUNK);
        while (f) {
            f.read(reinterpret_cast<char*>(buf.data()), std::streamsize(CHUNK * sizeof(LixianV2Record)));
            const size_t got = size_t(f.gcount()) / sizeof(LixianV2Record);
            for (size_t i = 0; i < got; ++i) {
                ++rawCount;
                if (!validV2Record(buf[i], maxCpV2, skipCheckV2)) {
                    ++invalidCount;
                    continue;
                }
                if (!onRecord(buf[i])) return;
            }
        }
    } else {
        constexpr size_t CHUNK = 32768;
        std::vector<LegacyRecord> buf(CHUNK);
        while (f) {
            f.read(reinterpret_cast<char*>(buf.data()), std::streamsize(CHUNK * sizeof(LegacyRecord)));
            const size_t got = size_t(f.gcount()) / sizeof(LegacyRecord);
            for (size_t i = 0; i < got; ++i) {
                ++rawCount;
                LixianV2Record v2{};
                if (!convertLegacyToV2(buf[i], v2, maxCpLegacy, skipCheckLegacy)) {
                    ++invalidCount;
                    continue;
                }
                if (!onRecord(v2)) return;
            }
        }
    }
}

// =============================================================================
// Built-in --check-grad & Quantization Verification Suite
// =============================================================================
LixianV2Record makeTestRecord(const std::vector<std::pair<int, int>>& pieces,
                              int stm, int16_t cp, uint8_t wdl, uint8_t flags) {
    LixianV2Record r{};
    int8_t board[64];
    std::memset(board, -1, sizeof(board));
    for (auto [pc, sq] : pieces) {
        r.occ |= (1ULL << sq);
        board[sq] = int8_t(pc);
    }
    uint64_t bb = r.occ;
    int idx = 0;
    while (bb) {
        const int sq = ctz64(bb);
        bb &= bb - 1;
        const int pc = board[sq];
        if (idx & 1) r.pcs[idx >> 1] |= uint8_t(pc << 4);
        else         r.pcs[idx >> 1] |= uint8_t(pc & 0x0F);
        ++idx;
    }
    r.cp = cp;
    r.stm = uint8_t(stm);
    r.wdl = wdl;
    r.flags = flags;
    r.depth = 20;
    return r;
}

double forwardDouble(const Net& net, const DecodedSample& s) {
    std::vector<double> accUs(HL), accThem(HL);
    const int usP = s.stm, themP = s.stm ^ 1;
    for (int i = 0; i < HL; ++i) {
        accUs[i] = double(net.ftb[i]);
        accThem[i] = double(net.ftb[i]);
    }
    for (int k = 0; k < s.count[usP]; ++k) {
        const float* row = &net.ftw[size_t(s.feat[usP][k]) * HL];
        for (int i = 0; i < HL; ++i) accUs[i] += double(row[i]);
    }
    for (int k = 0; k < s.count[themP]; ++k) {
        const float* row = &net.ftw[size_t(s.feat[themP][k]) * HL];
        for (int i = 0; i < HL; ++i) accThem[i] += double(row[i]);
    }
    const float* owUs = &net.out_w[size_t(s.bucket) * 2 * HL];
    const float* owThem = owUs + HL;
    double out = double(net.out_b[s.bucket]);
    for (int i = 0; i < HL; ++i) {
        const double u = std::clamp(accUs[i], 0.0, 1.0);
        const double t = std::clamp(accThem[i], 0.0, 1.0);
        out += u * u * double(owUs[i]) + t * t * double(owThem[i]);
    }
    return out;
}

double lossDouble(const Net& net, const DecodedSample& s, float lossPower) {
    const double out = forwardDouble(net, s);
    const double pred = sigmoid_d(out);
    const double ae = std::abs(pred - double(s.target));
    return double(s.weight) * std::pow(ae, double(lossPower));
}

int32_t evalQuantizedCP(const QuantizedNet& q, const DecodedSample& s) {
    int16_t acc[2][HL];
    for (int p = 0; p < 2; ++p) {
        std::memcpy(acc[p], q.ftb.data(), sizeof(int16_t) * HL);
        for (int k = 0; k < s.count[p]; ++k) {
            const int f = s.feat[p][k];
            const int16_t* row = &q.ftw[size_t(f) * HL];
            for (int i = 0; i < HL; ++i) acc[p][i] = int16_t(acc[p][i] + row[i]);
        }
    }
    const int16_t* us = acc[s.stm];
    const int16_t* them = acc[s.stm ^ 1];
    const int16_t* owUs = &q.out_w[size_t(s.bucket) * 2 * HL];
    const int16_t* owThem = owUs + HL;

    int64_t sum = 0;
    for (int i = 0; i < HL; ++i) {
        const int32_t cu = std::clamp<int32_t>(us[i], 0, QA);
        const int32_t ct = std::clamp<int32_t>(them[i], 0, QA);
        // Verify int16_t product (cu * w) stays strictly within int16 range.
        const int32_t pu = cu * int32_t(owUs[i]);
        const int32_t pt = ct * int32_t(owThem[i]);
        if (std::abs(pu) > 32767 || std::abs(pt) > 32767)
            throw std::runtime_error("int16 overflow in quantized SCReLU product!");
        sum += int64_t(pu) * cu + int64_t(pt) * ct;
    }
    const int64_t numer = (sum + int64_t(q.out_b[s.bucket]) * int64_t(QA)) * int64_t(SCALE);
    const int64_t denom = int64_t(QA) * int64_t(QA) * int64_t(QB);
    const int64_t cp = (numer >= 0) ? ((numer + denom / 2) / denom) : ((numer - denom / 2) / denom);
    return int32_t(std::clamp<int64_t>(cp, -29000, 29000));
}

int runCheckGrad() {
    std::printf("=== LXNN3 --check-grad & Quantization Verification (HL=%d) ===\n", HL);
    std::mt19937 rng(42);
    Net net;
    net.init(rng);
    // Spread biases slightly so units span x <= 0, 0 < x < 1, and x >= 1 regions!
    for (int i = 0; i < HL; ++i) {
        if (i % 7 == 0) net.ftb[i] = 1.15f;       // likely >= 1 (saturated)
        else if (i % 7 == 1) net.ftb[i] = -0.85f; // likely <= 0 (dead)
        else net.ftb[i] = 0.35f;                  // active SCReLU region
    }
    for (int b = 0; b < OB; ++b) net.out_b[b] = -0.2f + 0.06f * float(b);

    // 4 test positions covering WTM/BTM, mirrored/unmirrored kings, shared features, WDL/eval-only, sharp boost.
    struct Case {
        const char* name;
        LixianV2Record rec;
        float lambda;
        float sharpBoost;
        float lossPower;
    };

    const std::vector<Case> cases = {
        {
            "WTM_Wunmirr_Bmirr_WDL_pow2.0",
            makeTestRecord({
                {5, 2}, {11, 62},   // WK c1 (file 2, unmirrored), BK g8 (file 6, mirrored)
                {4, 11}, {10, 51},  // WQ d2, BQ d7
                {3, 0}, {3, 5}, {9, 56}, {9, 61},
                {2, 20}, {1, 18}, {8, 45}, {7, 42},
                {0, 8}, {0, 9}, {0, 10}, {0, 28}, {0, 13}, {0, 14},
                {6, 48}, {6, 49}, {6, 36}, {6, 54}
            }, /*stm=*/0, /*cp=*/210, /*wdl=*/2, /*flags=*/1),
            0.75f, 1.5f, 2.0f
        },
        {
            "BTM_Wmirr_Bunmirr_WDL_pow2.5",
            makeTestRecord({
                {5, 6}, {11, 57},   // WK g1 (mirrored), BK b8 (unmirrored)
                {4, 19}, {10, 44},
                {3, 4}, {9, 59}, {2, 26}, {7, 35},
                {0, 13}, {0, 14}, {0, 15}, {0, 27}, {0, 24},
                {6, 48}, {6, 49}, {6, 50}, {6, 36}, {6, 53}
            }, /*stm=*/1, /*cp=*/-340, /*wdl=*/0, /*flags=*/3),
            0.60f, 2.0f, 2.5f
        },
        {
            "WTM_BothMirr_EvalOnly_pow2.0",
            makeTestRecord({
                {5, 13}, {11, 55},  // WK f2 (mirrored), BK h7 (mirrored)
                {3, 21}, {9, 47}, {0, 30}, {6, 46}
            }, /*stm=*/0, /*cp=*/480, /*wdl=*/255, /*flags=*/0),
            0.75f, 1.0f, 2.0f
        },
        {
            "BTM_BothUnmirr_ColorSymmetricSharedFeatures",
            makeTestRecord({
                {5, 0}, {11, 56},   // WK a1, BK a8 -> exact color-symmetric shared feature indices!
                {3, 1}, {9, 57},
                {0, 8}, {6, 48},
                {1, 18}, {7, 42}
            }, /*stm=*/1, /*cp=*/125, /*wdl=*/1, /*flags=*/0),
            0.50f, 1.0f, 2.0f
        }
    };

    ThreadGrads tg;
    tg.allocate();

    constexpr double eps = 1e-4;
    double worstAbsErr = 0.0, worstRelErr = 0.0;
    int totalChecked = 0;

    for (const auto& c : cases) {
        DecodedSample s{};
        decodeV2Sample(c.rec, c.lambda, c.sharpBoost, 0.0f, s);

        // Check float forward matches double forward
        const float fOut = forwardFloat(net, s);
        const double dOutRef = forwardDouble(net, s);
        if (std::abs(double(fOut) - dOutRef) > 1e-4) {
            std::fprintf(stderr, "FAIL %s: forward mismatch float=%.7f double=%.7f\n",
                         c.name, fOut, dOutRef);
            return 1;
        }

        tg.zeroAll();
        const float lossF = trainOne(net, s, tg, c.lossPower);
        const double lossD = lossDouble(net, s, c.lossPower);
        if (std::abs(double(lossF) - lossD) > 1e-4) {
            std::fprintf(stderr, "FAIL %s: loss mismatch float=%.7f double=%.7f\n",
                         c.name, lossF, lossD);
            return 1;
        }

        auto checkParam = [&](float& param, float analytic, const char* label) -> bool {
            const float orig = param;
            param = float(double(orig) + eps);
            const double lp = lossDouble(net, s, c.lossPower);
            param = float(double(orig) - eps);
            const double lm = lossDouble(net, s, c.lossPower);
            param = orig;
            const double numeric = (lp - lm) / (2.0 * eps);
            const double absErr = std::abs(double(analytic) - numeric);
            const double scale = std::max({1.0, std::abs(double(analytic)), std::abs(numeric)});
            const double relErr = absErr / scale;
            worstAbsErr = std::max(worstAbsErr, absErr);
            worstRelErr = std::max(worstRelErr, relErr);
            ++totalChecked;
            // Skip finite-difference checks right on a kink (0.0 or 1.0) only if tiny; here weights are random so no kinks.
            if (absErr > 2e-3 && relErr > 2e-3) {
                std::fprintf(stderr, "FAIL %s [%s]: analytic=%.7f numeric=%.7f absErr=%.6e relErr=%.6e\n",
                             c.name, label, analytic, numeric, absErr, relErr);
                return false;
            }
            return true;
        };

        // 1. Check all out_b (active + inactive buckets)
        for (int b = 0; b < OB; ++b) {
            if (!checkParam(net.out_b[b], tg.d_out_b[b], "out_b")) return 1;
        }

        // 2. Check sampled out_w (active bucket both halves + one inactive bucket)
        for (int idx = 0; idx < 2 * HL; idx += 17) {
            const size_t pos = size_t(s.bucket) * 2 * HL + size_t(idx);
            if (!checkParam(net.out_w[pos], tg.d_out_w[pos], "out_w_active")) return 1;
        }
        const int otherB = (s.bucket + 1) % OB;
        for (int idx = 0; idx < 2 * HL; idx += 64) {
            const size_t pos = size_t(otherB) * 2 * HL + size_t(idx);
            if (tg.d_out_w[pos] != 0.0f) {
                std::fprintf(stderr, "FAIL %s: non-zero grad on inactive out_w bucket\n", c.name);
                return 1;
            }
        }

        // 3. Check sampled ftb across all 3 SCReLU regions
        for (int i = 0; i < HL; i += 7) {
            if (!checkParam(net.ftb[i], tg.d_ftb[i], "ftb")) return 1;
        }

        // 4. Check active FTW features (both perspectives, including shared features!)
        for (int p = 0; p < 2; ++p) {
            for (int k = 0; k < s.count[p]; k += std::max(1, int(s.count[p]) / 4)) {
                const int f = s.feat[p][k];
                for (int i = 0; i < HL; i += 29) {
                    const size_t pos = size_t(f) * HL + size_t(i);
                    if (!checkParam(net.ftw[pos], tg.d_ftw[pos], "ftw_active")) return 1;
                }
            }
        }

        // 5. Check an inactive feature row is strictly 0
        int inactiveF = -1;
        for (int f = 0; f < INPUT_DIM; ++f) {
            bool active = false;
            for (int p = 0; p < 2; ++p)
                for (int k = 0; k < s.count[p]; ++k)
                    if (s.feat[p][k] == f) active = true;
            if (!active) { inactiveF = f; break; }
        }
        if (inactiveF >= 0) {
            for (int i = 0; i < HL; ++i) {
                if (tg.d_ftw[size_t(inactiveF) * HL + size_t(i)] != 0.0f) {
                    std::fprintf(stderr, "FAIL %s: non-zero grad on inactive ftw row %d\n", c.name, inactiveF);
                    return 1;
                }
            }
        }
        std::printf("  [PASS] %-44s (loss=%.6f, out=%.5f)\n", c.name, lossF, fOut);
    }

    // 6. Verify LXNN3 binary serialization round-trip + float32 vs quantized int16 forward <= 2 cp!
    Net qTestNet;
    qTestNet.init(rng);
    // Use HL-independent realistic weight scale (~0.022) & sparse SCReLU bias so quantization
    // check stays well-conditioned across all LIXIAN_HL values (256, 512, 1024, ...).
    {
        std::normal_distribution<float> dQFt(0.0f, 0.022f);
        for (float& w : qTestNet.ftw) w = std::clamp(dQFt(rng), -WEIGHT_CLIP, WEIGHT_CLIP);
    }
    std::fill(qTestNet.ftb.begin(), qTestNet.ftb.end(), -0.06f);
    for (int b = 0; b < OB; ++b) qTestNet.out_b[b] = -0.3f + 0.1f * float(b);

    // Serialize to in-memory LXNN3 binary stream and parse back to verify exact byte layout.
    std::ostringstream oss(std::ios::binary);
    writeLXNN3Stream(qTestNet, oss);
    const std::string blob = oss.str();
    const size_t expectedBytes = 8 + 6 * sizeof(int32_t)
        + size_t(INPUT_DIM) * HL * sizeof(int16_t)
        + size_t(HL) * sizeof(int16_t)
        + size_t(OB) * 2 * HL * sizeof(int16_t)
        + size_t(OB) * sizeof(int32_t);
    if (blob.size() != expectedBytes) {
        std::fprintf(stderr, "FAIL: LXNN3 blob size %zu != expected %zu\n", blob.size(), expectedBytes);
        return 1;
    }

    std::istringstream iss(blob, std::ios::binary);
    char rdMagic[8] = {};
    int32_t rdHdr[6] = {};
    iss.read(rdMagic, 8);
    iss.read(reinterpret_cast<char*>(rdHdr), sizeof(rdHdr));
    if (std::memcmp(rdMagic, MAGIC_LXNN3, 8) != 0 ||
        rdHdr[0] != K || rdHdr[1] != HL || rdHdr[2] != OB ||
        rdHdr[3] != QA || rdHdr[4] != QB || rdHdr[5] != SCALE) {
        std::fprintf(stderr, "FAIL: LXNN3 magic/header mismatch\n");
        return 1;
    }
    QuantizedNet qn;
    qn.ftw.resize(size_t(INPUT_DIM) * HL);
    qn.ftb.resize(HL);
    qn.out_w.resize(size_t(OB) * 2 * HL);
    qn.out_b.resize(OB);
    iss.read(reinterpret_cast<char*>(qn.ftw.data()), std::streamsize(qn.ftw.size() * sizeof(int16_t)));
    iss.read(reinterpret_cast<char*>(qn.ftb.data()), std::streamsize(qn.ftb.size() * sizeof(int16_t)));
    iss.read(reinterpret_cast<char*>(qn.out_w.data()), std::streamsize(qn.out_w.size() * sizeof(int16_t)));
    iss.read(reinterpret_cast<char*>(qn.out_b.data()), std::streamsize(qn.out_b.size() * sizeof(int32_t)));

    // Also build dequantized float copy to verify exact integer arithmetic equivalence (<= 1.0 cp).
    Net deqNet;
    deqNet.allocate();
    for (size_t i = 0; i < qn.ftw.size(); ++i) deqNet.ftw[i] = float(qn.ftw[i]) / float(QA);
    for (size_t i = 0; i < qn.ftb.size(); ++i) deqNet.ftb[i] = float(qn.ftb[i]) / float(QA);
    for (size_t i = 0; i < qn.out_w.size(); ++i) deqNet.out_w[i] = float(qn.out_w[i]) / float(QB);
    for (size_t i = 0; i < qn.out_b.size(); ++i) deqNet.out_b[i] = float(qn.out_b[i]) / float(QA * QB);

    double maxCpDiff = 0.0;
    double maxArithDiff = 0.0;
    for (int t = 0; t < 20; ++t) {
        // Generate valid random board spanning all king buckets, piece counts, stm.
        const int wk = (t * 7 + 1) % 64;
        int bk = (t * 13 + 37) % 64;
        if (bk == wk) bk = (bk + 1) % 64;
        std::vector<std::pair<int, int>> pcs = {{5, wk}, {11, bk}};
        uint64_t used = (1ULL << wk) | (1ULL << bk);
        const int extra = (t % 8) * 4;  // hits all 8 output buckets!
        for (int e = 0; e < extra; ++e) {
            int sq = int(rng() % 64);
            while (used & (1ULL << sq)) sq = (sq + 1) % 64;
            used |= (1ULL << sq);
            int pt = int(rng() % 5);  // P..Q
            int col = int(rng() & 1);
            if (pt == 0 && (sq < 8 || sq >= 56)) pt = 1;
            pcs.push_back({col * 6 + pt, sq});
        }
        const LixianV2Record r = makeTestRecord(pcs, t & 1, int16_t((t - 10) * 40), 255, 0);
        DecodedSample s{};
        decodeV2Sample(r, 0.75f, 1.0f, 0.0f, s);

        const float cpFloat = forwardFloat(qTestNet, s) * float(SCALE);
        const float cpDequant = forwardFloat(deqNet, s) * float(SCALE);
        const int32_t cpQuant = evalQuantizedCP(qn, s);
        maxCpDiff = std::max(maxCpDiff, std::abs(double(cpFloat) - double(cpQuant)));
        maxArithDiff = std::max(maxArithDiff, std::abs(double(cpDequant) - double(cpQuant)));
    }
    if (maxCpDiff > 2.0 || maxArithDiff > 1.0) {
        std::fprintf(stderr, "FAIL: quantized cp error too large (float=%.3f > 2.0 or arith=%.3f > 1.0)\n",
                     maxCpDiff, maxArithDiff);
        return 1;
    }
    std::printf("  [PASS] LXNN3 binary round-trip (%zu bytes) | float vs int16 max=%.3f cp, dequant vs int16 max=%.3f cp\n",
                blob.size(), maxCpDiff, maxArithDiff);

    // 7. Verify LegacyRecord -> LixianV2Record conversion + in-check detection
    {
        LegacyRecord lr{};
        lr.piece[5] = 1ULL << 4;   // WK e1
        lr.piece[11] = 1ULL << 60; // BK e8
        lr.piece[9] = 1ULL << 28;  // BR e4 (checks WK on e1!)
        lr.occ[0] = lr.piece[5];
        lr.occ[1] = lr.piece[11] | lr.piece[9];
        lr.turn = 0;
        lr.cp = -500;
        LixianV2Record out{};
        if (convertLegacyToV2(lr, out, 2500, /*skipCheck=*/true)) {
            std::fprintf(stderr, "FAIL: failed to detect rook check on WK\n");
            return 1;
        }
        lr.turn = 1;  // Black to move (BK not in check)
        if (!convertLegacyToV2(lr, out, 2500, /*skipCheck=*/true)) {
            std::fprintf(stderr, "FAIL: false positive check on BK\n");
            return 1;
        }
        if (popcount64(out.occ) != 3 || out.wdl != 255 || out.stm != 1 || out.cp != -500) {
            std::fprintf(stderr, "FAIL: legacy->v2 field mismatch\n");
            return 1;
        }
        std::printf("  [PASS] Legacy120->V2 conversion & exact in-check filter\n");
    }

    std::printf("ALL CHECKS PASSED! (%d params checked, worstAbs=%.2e, worstRel=%.2e, maxQuantErr=%.3f cp)\n",
                totalChecked, worstAbsErr, worstRelErr, maxCpDiff);
    return 0;
}

// =============================================================================
// Validation Evaluation
// =============================================================================
struct ValStats {
    double loss = 0.0;
    double whiteLoss = 0.0;
    double blackLoss = 0.0;
    double maeCp = 0.0;
    double sharpLoss = 0.0;
    size_t sharpCount = 0;
};

ValStats evaluateValidation(const Net& net, const std::vector<LixianV2Record>& valRecs,
                            float lambda, float lossPower) {
    double totalLoss = 0.0, wLoss = 0.0, bLoss = 0.0, maeCp = 0.0, sLoss = 0.0;
    size_t wCount = 0, bCount = 0, sCount = 0;

    #pragma omp parallel for reduction(+:totalLoss,wLoss,bLoss,maeCp,sLoss,wCount,bCount,sCount) schedule(static)
    for (int64_t i = 0; i < int64_t(valRecs.size()); ++i) {
        const auto& rec = valRecs[size_t(i)];
        DecodedSample s{};
        decodeV2Sample(rec, lambda, 1.0f, 0.0f, s);
        const float out = forwardFloat(net, s);
        const float pred = sigmoidf_safe(out);
        const double ae = std::abs(double(pred) - double(s.target));
        const double err = (lossPower == 2.0f) ? (ae * ae) : std::pow(ae, double(lossPower));

        totalLoss += err;
        maeCp += std::abs(double(out) * double(SCALE) - double(rec.cp));
        if (rec.stm == 0) { wLoss += err; ++wCount; }
        else              { bLoss += err; ++bCount; }
        if ((rec.flags & 3u) != 0) { sLoss += err; ++sCount; }
    }

    ValStats vs;
    const double inv = 1.0 / double(std::max<size_t>(1, valRecs.size()));
    vs.loss = totalLoss * inv;
    vs.whiteLoss = wLoss / double(std::max<size_t>(1, wCount));
    vs.blackLoss = bLoss / double(std::max<size_t>(1, bCount));
    vs.maeCp = maeCp * inv;
    vs.sharpLoss = sCount ? (sLoss / double(sCount)) : 0.0;
    vs.sharpCount = sCount;
    return vs;
}

void printUsage() {
    std::puts(
        "Lixian V2 NNUE v3 (LXNN3) Trainer\n"
        "Options:\n"
        "  --data <paths>           Comma-separated files or directories (.v2 / shard*.bin)\n"
        "  --format <auto|v2|legacy120>  Input format (default: auto)\n"
        "  --out <path>             Output quantized LXNN3 binary (default: weights/nnue_v3.bin)\n"
        "  --ckpt-out <path>        Output float32 checkpoint (default: <out>.ckpt)\n"
        "  --resume <path>          Resume from .ckpt (float32) or .bin (LXNN3)\n"
        "  --reset-adam             Reset AdamW state & LR schedule when resuming (Stage-2 fine-tune)\n"
        "  --epochs <int>           Number of epochs (default: 20)\n"
        "  --batch <int>            Batch size (default: 8192)\n"
        "  --lr <float>             Initial learning rate (default: 0.001)\n"
        "  --lr-min <float>         Minimum cosine LR (default: 0.00001)\n"
        "  --warmup-steps <int>     Linear LR warmup steps (default: 0)\n"
        "  --wd <float>             AdamW weight decay on weights only (default: 0.01)\n"
        "  --lambda <float>         Eval weight when wdl!=255: lam*sig(cp/400)+(1-lam)*wdl/2 (default: 0.75)\n"
        "  --loss-power <float>     Loss power p in |pred-target|^p (default: 2.0, e.g. 2.5)\n"
        "  --sharp-boost <float>    Sample weight multiplier for sharp/sac positions (default: 1.0)\n"
        "  --sac-boost <float>      Optional override weight for flags&2 sacrifice positions (default: 0=use sharp-boost)\n"
        "  --threads <int>          OpenMP thread count (default: all available)\n"
        "  --max-ram-samples <N>    Max compact 32B records held in RAM before streaming chunks (default: 50000000)\n"
        "  --max-samples <N>        Optional cap on total training samples loaded (default: 0=unlimited)\n"
        "  --val-samples <N>        Max held-out validation samples (default: 200000)\n"
        "  --max-cp <int>           Override max |cp| filter (default: 3000 for v2, 2500 for legacy120)\n"
        "  --skip-check             Skip in-check positions for v2 inputs too (always on for legacy120)\n"
        "  --no-skip-check          Disable in-check filter for both formats\n"
        "  --dedup                  Deduplicate boards while loading into RAM\n"
        "  --patience <int>         Early stopping patience in epochs (default: 0=disabled)\n"
        "  --save-every <int>       Save snapshot <out>.epN.bin every N epochs (default: 0=best only)\n"
        "  --seed <uint>            RNG seed (default: 20261201)\n"
        "  --check-grad             Run analytic vs finite-diff gradient & int16 quantization check\n"
    );
}

}  // namespace

int main(int argc, char** argv) {
    try {
        std::string dataSpec;
        std::string outPath = "weights/nnue_v3.bin";
        std::string ckptOutPath;
        std::string resumePath;
        FileFormat formatHint = FileFormat::Auto;
        bool resetAdam = false;
        bool checkGrad = false;
        bool dedup = false;
        bool skipCheckV2 = false;
        bool skipCheckLegacy = true;

        int epochs = 20;
        int batchSize = 8192;
        int threads = omp_get_max_threads();
        int warmupSteps = 0;
        int patience = 0;
        int saveEvery = 0;
        int maxCpV2 = 3000;
        int maxCpLegacy = 2500;
        float lrMax = 0.001f;
        float lrMin = 1e-5f;
        float wd = 0.01f;
        float lambda = 0.75f;
        float lossPower = 2.0f;
        float sharpBoost = 1.0f;
        float sacBoost = 0.0f;
        size_t maxRamSamples = 50000000ULL;  // 50M * 32B = 1.6 GB
        size_t maxSamples = 0;
        size_t valLimit = 200000ULL;
        uint32_t seed = 20261201U;

        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--help" || a == "-h") { printUsage(); return 0; }
            if (a == "--check-grad") { checkGrad = true; continue; }
            if (a == "--reset-adam") { resetAdam = true; continue; }
            if (a == "--dedup") { dedup = true; continue; }
            if (a == "--skip-check") { skipCheckV2 = true; skipCheckLegacy = true; continue; }
            if (a == "--no-skip-check") { skipCheckV2 = false; skipCheckLegacy = false; continue; }

            if (i + 1 >= argc) throw std::runtime_error("missing value for option: " + a);
            const std::string v = argv[++i];
            if (a == "--data") dataSpec = v;
            else if (a == "--format") {
                if (v == "auto") formatHint = FileFormat::Auto;
                else if (v == "v2") formatHint = FileFormat::V2;
                else if (v == "legacy120") formatHint = FileFormat::Legacy120;
                else throw std::runtime_error("unknown format: " + v);
            }
            else if (a == "--out") outPath = v;
            else if (a == "--ckpt-out") ckptOutPath = v;
            else if (a == "--resume") resumePath = v;
            else if (a == "--epochs") epochs = std::stoi(v);
            else if (a == "--batch") batchSize = std::stoi(v);
            else if (a == "--lr") lrMax = std::stof(v);
            else if (a == "--lr-min") lrMin = std::stof(v);
            else if (a == "--warmup-steps") warmupSteps = std::stoi(v);
            else if (a == "--wd") wd = std::stof(v);
            else if (a == "--lambda") lambda = std::stof(v);
            else if (a == "--loss-power") lossPower = std::stof(v);
            else if (a == "--sharp-boost") sharpBoost = std::stof(v);
            else if (a == "--sac-boost") sacBoost = std::stof(v);
            else if (a == "--threads") threads = std::stoi(v);
            else if (a == "--max-ram-samples") maxRamSamples = std::stoull(v);
            else if (a == "--max-samples") maxSamples = std::stoull(v);
            else if (a == "--val-samples") valLimit = std::stoull(v);
            else if (a == "--max-cp") { maxCpV2 = maxCpLegacy = std::stoi(v); }
            else if (a == "--patience") patience = std::stoi(v);
            else if (a == "--save-every") saveEvery = std::stoi(v);
            else if (a == "--seed") seed = uint32_t(std::stoul(v));
            else throw std::runtime_error("unknown option: " + a);
        }

        if (checkGrad) return runCheckGrad();

        if (dataSpec.empty()) throw std::runtime_error("missing required --data option");
        if (epochs < 1 || batchSize < 1 || threads < 1 || maxRamSamples < 1024 ||
            lrMax <= 0.0f || lrMin < 0.0f || lrMin > lrMax || wd < 0.0f ||
            lambda < 0.0f || lambda > 1.0f || lossPower < 1.0f || sharpBoost <= 0.0f) {
            throw std::runtime_error("invalid training hyperparameters");
        }
        if (ckptOutPath.empty()) ckptOutPath = outPath + ".ckpt";

        omp_set_num_threads(threads);
        std::mt19937 rng(seed);

        const auto inputs = discoverInputs(dataSpec, formatHint);
        if (inputs.empty()) throw std::runtime_error("no input data files found in: " + dataSpec);

        size_t totalRawRecs = 0;
        size_t v2Files = 0, legacyFiles = 0;
        for (const auto& inf : inputs) {
            totalRawRecs += inf.recordCount;
            if (inf.format == FileFormat::V2) ++v2Files;
            else ++legacyFiles;
        }
        const size_t effectiveCap = (maxSamples > 0) ? std::min(maxSamples, maxRamSamples) : maxRamSamples;
        const bool streamingMode = (maxSamples == 0 && totalRawRecs > maxRamSamples);
        const uint64_t valMod = (totalRawRecs < 250000ULL) ? 10ULL : 50ULL;

        std::printf("LXNN3 trainer_v3 | K=%d HL=%d OB=%d QA=%d QB=%d SCALE=%d | threads=%d\n",
                    K, HL, OB, QA, QB, SCALE, threads);
        std::printf("inputs=%zu (v2=%zu, legacy120=%zu) est_records=%zu mode=%s batch=%d epochs=%d\n",
                    inputs.size(), v2Files, legacyFiles, totalRawRecs,
                    streamingMode ? "STREAMING" : "IN_RAM", batchSize, epochs);
        std::printf("lr=%.6g->%.6g wd=%.4g lambda=%.2f loss_power=%.2f sharp_boost=%.2f sac_boost=%.2f\n",
                    lrMax, lrMin, wd, lambda, lossPower, sharpBoost, sacBoost);
        std::fflush(stdout);

        std::vector<LixianV2Record> trainData;
        std::vector<LixianV2Record> valData;
        valData.reserve(valLimit);

        auto reservoirPush = [&](std::vector<LixianV2Record>& dst, size_t cap,
                                 size_t& seen, const LixianV2Record& rec) {
            ++seen;
            if (dst.size() < cap) {
                dst.push_back(rec);
            } else {
                std::uniform_int_distribution<size_t> dist(0, seen - 1);
                const size_t slot = dist(rng);
                if (slot < cap) dst[slot] = rec;
            }
        };

        size_t rawRead = 0, invalidRead = 0, dupSkipped = 0;
        size_t valSeen = 0, trainSeen = 0;
        size_t estTrainPerEpoch = 0;

        if (!streamingMode) {
            trainData.reserve(std::min(effectiveCap, totalRawRecs));
            std::unordered_set<uint64_t> seenKeys;
            if (dedup) seenKeys.reserve(std::min<size_t>(effectiveCap, totalRawRecs));

            for (const auto& inf : inputs) {
                readInputFile(inf, maxCpV2, maxCpLegacy, skipCheckV2, skipCheckLegacy,
                              rawRead, invalidRead, [&](const LixianV2Record& rec) -> bool {
                    const uint64_t key = recordSplitKey(rec);
                    if (dedup && !seenKeys.insert(key).second) {
                        ++dupSkipped;
                        return true;
                    }
                    if (key % valMod == 0) {
                        reservoirPush(valData, valLimit, valSeen, rec);
                    } else {
                        if (maxSamples > 0) {
                            reservoirPush(trainData, effectiveCap, trainSeen, rec);
                        } else if (trainData.size() < effectiveCap) {
                            trainData.push_back(rec);
                            ++trainSeen;
                        } else {
                            reservoirPush(trainData, effectiveCap, trainSeen, rec);
                        }
                    }
                    return true;
                });
            }
            seenKeys.clear();
            seenKeys.rehash(0);
            estTrainPerEpoch = trainData.size();
            std::printf("loaded raw=%zu invalid=%zu dup=%zu train=%zu (%.2f GB) val=%zu\n",
                        rawRead, invalidRead, dupSkipped, trainData.size(),
                        double(trainData.size() * sizeof(LixianV2Record)) / (1024.0 * 1024.0 * 1024.0),
                        valData.size());
        } else {
            // Streaming mode: build deterministic validation split in one lightweight pass
            // over evenly sampled files (or all files if fast) so validation is held out.
            std::printf("collecting validation split (target=%zu) for streaming mode...\n", valLimit);
            std::fflush(stdout);
            for (const auto& inf : inputs) {
                readInputFile(inf, maxCpV2, maxCpLegacy, skipCheckV2, skipCheckLegacy,
                              rawRead, invalidRead, [&](const LixianV2Record& rec) -> bool {
                    const uint64_t key = recordSplitKey(rec);
                    if (key % valMod == 0) {
                        reservoirPush(valData, valLimit, valSeen, rec);
                    } else {
                        ++trainSeen;
                    }
                    return true;
                });
            }
            estTrainPerEpoch = trainSeen;
            std::printf("scanned raw=%zu invalid=%zu train_per_epoch=%zu val=%zu chunk_ram=%zu (%.2f GB)\n",
                        rawRead, invalidRead, estTrainPerEpoch, valData.size(), maxRamSamples,
                        double(maxRamSamples * sizeof(LixianV2Record)) / (1024.0 * 1024.0 * 1024.0));
        }
        std::fflush(stdout);

        if (estTrainPerEpoch == 0 || valData.empty()) {
            throw std::runtime_error("empty training or validation split after filtering");
        }

        // Initialize or resume model + AdamW state
        Net net;
        AdamState adam;
        int startEpoch = 0;
        if (!resumePath.empty()) {
            startEpoch = loadResume(resumePath, net, adam, resetAdam);
            std::printf("resumed from %s (start_epoch=%d, adam_step=%lld, reset_adam=%s)\n",
                        resumePath.c_str(), startEpoch, (long long)adam.step,
                        resetAdam ? "true" : "false");
        } else {
            net.init(rng);
            adam.reset(net);
        }

        std::vector<ThreadGrads> locals(static_cast<size_t>(threads));
        for (auto& lg : locals) lg.allocate();
        std::vector<DecodedSample> batchDecoded(static_cast<size_t>(batchSize));

        const int64_t stepsPerEpoch = int64_t((estTrainPerEpoch + size_t(batchSize) - 1) / size_t(batchSize));
        const int64_t totalScheduledSteps = std::max<int64_t>(1, int64_t(epochs) * stepsPerEpoch);
        int64_t schedStep = 0;

        auto computeLR = [&](int64_t s) -> float {
            if (warmupSteps > 0 && s < warmupSteps) {
                return lrMax * float(s + 1) / float(warmupSteps);
            }
            const int64_t decaySteps = std::max<int64_t>(1, totalScheduledSteps - warmupSteps);
            const double prog = std::clamp(double(s - warmupSteps) / double(decaySteps), 0.0, 1.0);
            constexpr double PI = 3.14159265358979323846;
            return float(double(lrMin) + 0.5 * double(lrMax - lrMin) * (1.0 + std::cos(PI * prog)));
        };

        const double tStart = omp_get_wtime();
        double bestVal = std::numeric_limits<double>::infinity();
        int staleEpochs = 0;

        // Train helper over one in-RAM chunk of records
        auto trainChunk = [&](std::vector<LixianV2Record>& chunk, int epochNum,
                              double& epochLossSum, double& epochWeightSum, size_t& epochSamples) {
            std::shuffle(chunk.begin(), chunk.end(), rng);
            const size_t N = chunk.size();
            for (size_t off = 0; off < N; off += size_t(batchSize)) {
                const int n = int(std::min<size_t>(size_t(batchSize), N - off));

                double batchLoss = 0.0;
                double batchWeight = 0.0;

                #pragma omp parallel reduction(+:batchLoss,batchWeight)
                {
                    ThreadGrads& tg = locals[size_t(omp_get_thread_num())];
                    #pragma omp for schedule(static)
                    for (int i = 0; i < n; ++i) {
                        decodeV2Sample(chunk[off + size_t(i)], lambda, sharpBoost, sacBoost,
                                       batchDecoded[size_t(i)]);
                        batchWeight += double(batchDecoded[size_t(i)].weight);
                        batchLoss += double(trainOne(net, batchDecoded[size_t(i)], tg, lossPower));
                    }
                }

                if (!std::isfinite(batchLoss) || batchWeight <= 0.0) {
                    throw std::runtime_error("non-finite training loss encountered");
                }

                const float lrNow = computeLR(schedStep);
                ++schedStep;
                reduceAndStepParallel(net, adam, locals, float(1.0 / batchWeight), lrNow, wd);

                epochLossSum += batchLoss;
                epochWeightSum += batchWeight;
                epochSamples += size_t(n);

                if (adam.step % 200 == 0) {
                    const double elapsed = omp_get_wtime() - tStart;
                    const double posPerSec = double(adam.step * int64_t(batchSize)) / std::max(1e-6, elapsed);
                    std::printf("  step %lld | ep %d | batch_loss %.6f | lr %.6g | %.0f pos/s | %.1fs\n",
                                (long long)adam.step, epochNum, batchLoss / batchWeight, lrNow,
                                posPerSec, elapsed);
                    std::fflush(stdout);
                }
            }
        };

        std::vector<LixianV2Record> streamChunk;
        if (streamingMode) streamChunk.reserve(maxRamSamples);

        for (int ep = 1; ep <= epochs; ++ep) {
            const int globalEpoch = startEpoch + ep;
            const double epT0 = omp_get_wtime();
            double epLoss = 0.0, epWeight = 0.0;
            size_t epSamples = 0;

            if (!streamingMode) {
                trainChunk(trainData, globalEpoch, epLoss, epWeight, epSamples);
            } else {
                std::vector<size_t> fileOrder(inputs.size());
                std::iota(fileOrder.begin(), fileOrder.end(), 0);
                std::shuffle(fileOrder.begin(), fileOrder.end(), rng);
                streamChunk.clear();
                size_t dummyRaw = 0, dummyInv = 0;
                for (size_t fi : fileOrder) {
                    readInputFile(inputs[fi], maxCpV2, maxCpLegacy, skipCheckV2, skipCheckLegacy,
                                  dummyRaw, dummyInv, [&](const LixianV2Record& rec) -> bool {
                        if (recordSplitKey(rec) % valMod == 0) return true;  // held out
                        streamChunk.push_back(rec);
                        if (streamChunk.size() >= maxRamSamples) {
                            trainChunk(streamChunk, globalEpoch, epLoss, epWeight, epSamples);
                            streamChunk.clear();
                        }
                        return true;
                    });
                }
                if (!streamChunk.empty()) {
                    trainChunk(streamChunk, globalEpoch, epLoss, epWeight, epSamples);
                    streamChunk.clear();
                }
            }

            const ValStats vs = evaluateValidation(net, valData, lambda, lossPower);
            if (!std::isfinite(vs.loss)) throw std::runtime_error("non-finite validation loss");

            const double epTime = omp_get_wtime() - epT0;
            const double trainLoss = epLoss / std::max(1.0, epWeight);
            const double speed = double(epSamples) / std::max(1e-6, epTime);

            std::printf(
                "epoch %3d | train %.6f | val %.6f (W %.6f B %.6f sharp %.6f) | val_mae %.1f cp | "
                "lr %.6g | %.0f pos/s | ep %.1fs total %.1fs\n",
                globalEpoch, trainLoss, vs.loss, vs.whiteLoss, vs.blackLoss, vs.sharpLoss,
                vs.maeCp, computeLR(std::max<int64_t>(0, schedStep - 1)), speed, epTime,
                omp_get_wtime() - tStart);

            if (vs.loss < bestVal) {
                bestVal = vs.loss;
                staleEpochs = 0;
                writeLXNN3(net, outPath);
                writeCheckpoint(net, adam, globalEpoch, ckptOutPath);
                std::printf("  -> saved best %s + %s (val=%.6f)\n",
                            outPath.c_str(), ckptOutPath.c_str(), bestVal);
            } else {
                ++staleEpochs;
            }

            if (saveEvery > 0 && (ep % saveEvery == 0)) {
                const std::string snap = outPath + ".ep" + std::to_string(globalEpoch) + ".bin";
                writeLXNN3(net, snap);
                std::printf("  -> saved snapshot %s\n", snap.c_str());
            }
            std::fflush(stdout);

            if (patience > 0 && staleEpochs >= patience) {
                std::printf("early_stop after %d stale epochs (best val=%.6f)\n", staleEpochs, bestVal);
                break;
            }
        }

        std::printf("training complete | best_val=%.6f | elapsed=%.1fs | out=%s\n",
                    bestVal, omp_get_wtime() - tStart, outPath.c_str());
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "trainer_v3 error: %s\n", e.what());
        return 1;
    }
}
