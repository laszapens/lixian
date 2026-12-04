// Lixian 2.0 (离弦) - 4,096-position Float32 (.ckpt) vs Quantized Int16 (LXNN3 .bin) Gate.
// Verifies requirement #4 of tools/research_benchmark.md:
//   p99 <= 3.0 cp and max <= 10.0 cp across 4,096 deterministic legal-game positions.
#include "../../src/bitboard.h"
#include "../../src/movegen.h"
#include "../../src/nnue.h"
#include "../../src/position.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

struct FloatNet {
    std::vector<float> ftw;
    std::vector<float> ftb;
    std::vector<float> out_w;
    std::vector<float> out_b;

    bool loadCkpt(const std::string& path) {
        std::ifstream f(path, std::ios::binary);
        if (!f) return false;
        char magic[8] = {};
        int32_t hdr[6] = {};
        int64_t step = 0;
        int32_t epoch = 0, hasAdam = 0;
        f.read(magic, 8);
        f.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
        if (!f || std::memcmp(magic, "LXCK3\0\0\0", 8) != 0) return false;
        if (hdr[0] != NNUE::KING_BUCKETS || hdr[1] != NNUE::HL || hdr[2] != NNUE::OUTPUT_BUCKETS ||
            hdr[3] != NNUE::QA || hdr[4] != NNUE::QB || hdr[5] != NNUE::SCALE) {
            std::fprintf(stderr, "Header mismatch: expected HL=%d got HL=%d\n", NNUE::HL, hdr[1]);
            return false;
        }
        f.read(reinterpret_cast<char*>(&step), sizeof(step));
        f.read(reinterpret_cast<char*>(&epoch), sizeof(epoch));
        f.read(reinterpret_cast<char*>(&hasAdam), sizeof(hasAdam));

        ftw.resize(size_t(NNUE::INPUT_DIM) * NNUE::HL);
        ftb.resize(size_t(NNUE::HL));
        out_w.resize(size_t(NNUE::OUTPUT_BUCKETS) * 2 * NNUE::HL);
        out_b.resize(size_t(NNUE::OUTPUT_BUCKETS));
        f.read(reinterpret_cast<char*>(ftw.data()), std::streamsize(ftw.size() * sizeof(float)));
        f.read(reinterpret_cast<char*>(ftb.data()), std::streamsize(ftb.size() * sizeof(float)));
        f.read(reinterpret_cast<char*>(out_w.data()), std::streamsize(out_w.size() * sizeof(float)));
        f.read(reinterpret_cast<char*>(out_b.data()), std::streamsize(out_b.size() * sizeof(float)));
        return bool(f);
    }

    double evalCp(const Position& pos) const {
        double acc[2][NNUE::HL];
        for (int p = 0; p < 2; ++p) {
            const Color persp = Color(p);
            const Square ksq = pos.kingSquare(persp);
            for (int i = 0; i < NNUE::HL; ++i) acc[p][i] = double(ftb[i]);
            Bitboard occ = pos.occupied;
            while (occ) {
                const Square sq = popLsb(occ);
                const Piece pc = pos.pieceOn(sq);
                const int f = NNUE::featureIndex(persp, ksq, colorOf(pc), typeOf(pc), sq);
                const float* row = &ftw[size_t(f) * NNUE::HL];
                for (int i = 0; i < NNUE::HL; ++i) acc[p][i] += double(row[i]);
            }
        }
        const int stm = pos.side;
        const int opp = stm ^ 1;
        const int bucket = NNUE::outputBucket(pos);
        const float* wUs = &out_w[size_t(bucket) * 2 * NNUE::HL];
        const float* wThem = wUs + NNUE::HL;
        double sum = double(out_b[bucket]);
        for (int i = 0; i < NNUE::HL; ++i) {
            const double u = std::clamp(acc[stm][i], 0.0, 1.0);
            const double t = std::clamp(acc[opp][i], 0.0, 1.0);
            sum += u * u * double(wUs[i]) + t * t * double(wThem[i]);
        }
        return sum * double(NNUE::SCALE);
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "Usage: %s <net.ckpt> <net.bin> [count=4096]\n", argv[0]);
        return 2;
    }
    initBitboards();
    Zobrist::init();

    const std::string ckptPath = argv[1];
    const std::string binPath = argv[2];
    const int targetCount = (argc >= 4) ? std::atoi(argv[3]) : 4096;

    FloatNet fnet;
    if (!fnet.loadCkpt(ckptPath)) {
        std::fprintf(stderr, "Failed to load ckpt: %s\n", ckptPath.c_str());
        return 1;
    }
    if (!NNUE::load(binPath)) {
        std::fprintf(stderr, "Failed to load LXNN3 bin: %s\n", binPath.c_str());
        return 1;
    }

    std::mt19937_64 rng(20261201ULL);
    std::vector<double> errs;
    errs.reserve(size_t(targetCount));

    int tested = 0;
    while (tested < targetCount) {
        Position pos;
        pos.startpos();
        const int maxPlies = 120;
        for (int ply = 0; ply < maxPlies && tested < targetCount; ++ply) {
            if (ply >= 4) {
                NNUE::Accumulator acc;
                NNUE::refresh(pos, acc);
                const int qCp = NNUE::evaluate(pos, acc);
                const double fCp = fnet.evalCp(pos);
                errs.push_back(std::abs(fCp - double(qCp)));
                ++tested;
            }
            MoveList ml;
            generateAll(pos, ml);
            Move legal[MAX_MOVES];
            int n = 0;
            for (int i = 0; i < ml.size; ++i)
                if (pos.moveIsLegal(ml.moves[i])) legal[n++] = ml.moves[i];
            if (n == 0 || pos.isInsufficientMaterial() || pos.halfmove >= 100) break;
            Undo u;
            pos.makeMove(legal[rng() % n], u);
        }
    }

    std::sort(errs.begin(), errs.end());
    const double p50 = errs[errs.size() * 50 / 100];
    const double p95 = errs[errs.size() * 95 / 100];
    const double p99 = errs[errs.size() * 99 / 100];
    const double maxE = errs.back();
    const bool pass = (p99 <= 3.0 && maxE <= 10.0);
    std::printf(
        "QUANT_GATE HL=%d n=%zu | p50=%.3f cp | p95=%.3f cp | p99=%.3f cp | max=%.3f cp | %s\n",
        NNUE::HL, errs.size(), p50, p95, p99, maxE, pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
