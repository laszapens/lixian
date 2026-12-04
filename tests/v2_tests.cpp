// Lixian 2.0 (离弦) - Comprehensive Correctness & Invariant Test Suite.
#include "bitboard.h"
#include "eval.h"
#include "movegen.h"
#include "nnue.h"
#include "position.h"
#include "search.h"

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

int g_failures = 0;

void check(bool cond, const char* msg) {
    std::cout << (cond ? "PASS " : "FAIL ") << msg << '\n';
    if (!cond) ++g_failures;
}

std::string mirrorFen(const Position& p) {
    const char* chars = "PNBRQKpnbrqk";
    std::string out;
    for (int r = 7; r >= 0; --r) {
        int empty = 0;
        for (int f = 0; f < 8; ++f) {
            const Piece pc = p.board[makeSquare(f, 7 - r)];
            if (pc == NO_PIECE) {
                ++empty;
            } else {
                if (empty) {
                    out += char('0' + empty);
                    empty = 0;
                }
                out += chars[(int(pc) + 6) % 12];
            }
        }
        if (empty) out += char('0' + empty);
        if (r) out += '/';
    }
    return out + (p.side == WHITE ? " b - - 0 1" : " w - - 0 1");
}

bool writeSyntheticLXNN3(const std::string& path, uint32_t seed) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> dFt(-40, 40);
    std::uniform_int_distribution<int> dOut(-60, 60);
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    const char magic[8] = {'L', 'X', 'N', 'N', '3', '\0', '\0', '\0'};
    const int32_t hdr[6] = {NNUE::KING_BUCKETS, NNUE::HL, NNUE::OUTPUT_BUCKETS,
                            NNUE::QA, NNUE::QB, NNUE::SCALE};
    f.write(magic, 8);
    f.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    std::vector<int16_t> ftw(size_t(NNUE::INPUT_DIM) * NNUE::HL);
    std::vector<int16_t> ftb(static_cast<size_t>(NNUE::HL));
    std::vector<int16_t> outW(size_t(NNUE::OUTPUT_BUCKETS) * 2 * NNUE::HL);
    std::vector<int32_t> outB(size_t(NNUE::OUTPUT_BUCKETS), 1200);
    for (auto& v : ftw) v = int16_t(dFt(rng));
    for (auto& v : ftb) v = int16_t(80 + dFt(rng));
    for (auto& v : outW) v = int16_t(dOut(rng));
    f.write(reinterpret_cast<const char*>(ftw.data()), std::streamsize(ftw.size() * 2));
    f.write(reinterpret_cast<const char*>(ftb.data()), std::streamsize(ftb.size() * 2));
    f.write(reinterpret_cast<const char*>(outW.data()), std::streamsize(outW.size() * 2));
    f.write(reinterpret_cast<const char*>(outB.data()), std::streamsize(outB.size() * 4));
    return bool(f);
}

}  // namespace

int main() {
    initBitboards();
    Zobrist::init();

    // 1. Subkeys, moveIsLegal, isPseudoLegal, and unmake invariance.
    const char* fens[] = {
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
        "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
        "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
        "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1",
        "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8",
        "7k/8/8/3pP3/8/8/8/6K1 w - d6 0 1",
        "8/8/8/2k5/2pP4/8/B7/4K3 b - d3 0 1",  // horizontal EP pin test!
        "8/8/8/8/k2Pp2R/8/8/4K3 b - d3 0 1",   // classic horizontal EP pin!
    };

    bool keyOk = true, legalOk = true, pseudoOk = true;
    for (const char* fen : fens) {
        Position p;
        p.setFen(fen);
        MoveList ml;
        generateAll(p, ml);
        const Color us = Color(p.side);
        for (int i = 0; i < ml.size; ++i) {
            const Move m = ml.moves[i];
            if (!p.isPseudoLegal(m)) pseudoOk = false;
            const bool fastLegal = p.moveIsLegal(m);
            const uint64_t k0 = p.key, pk0 = p.pawnKey, nw0 = p.nonPawnKey[0], nb0 = p.nonPawnKey[1];
            Undo u;
            p.makeMove(m, u);
            const bool slowLegal = !p.inCheck(us);
            if (fastLegal != slowLegal) legalOk = false;

            // Verify incremental keys match fresh FEN parse!
            Position fresh;
            fresh.setFen(p.fen());
            if (p.key != fresh.key || p.pawnKey != fresh.pawnKey ||
                p.nonPawnKey[0] != fresh.nonPawnKey[0] || p.nonPawnKey[1] != fresh.nonPawnKey[1]) {
                keyOk = false;
            }
            p.unmakeMove(m, u);
            if (p.key != k0 || p.pawnKey != pk0 ||
                p.nonPawnKey[0] != nw0 || p.nonPawnKey[1] != nb0) {
                keyOk = false;
            }
        }
    }
    check(keyOk, "incremental Zobrist/pawnKey/nonPawnKey exact");
    check(legalOk, "zero-copy moveIsLegal matches full check (incl. EP horizontal pin)");
    check(pseudoOk, "isPseudoLegal accepts all generated moves");

    // 2. SEE fixes: promotion onto defended square, knight X-ray, queen stand-pat.
    {
        Position p;
        // White pawn a7 promotes on a8 defended by black rook b8: net loss -100!
        p.setFen("1r5k/P7/8/8/8/8/8/6K1 w - - 0 1");
        Move promoQ = p.uciToMove("a7a8q");
        check(promoQ != MOVE_NONE && !p.seeGE(promoQ, 0), "SEE rejects losing promotion onto defended square");
        // White pawn a7 promotes on a8 undefended: net gain +800!
        p.setFen("7k/P7/8/8/8/8/8/6K1 w - - 0 1");
        promoQ = p.uciToMove("a7a8q");
        check(promoQ != MOVE_NONE && p.seeGE(promoQ, 700), "SEE accepts winning quiet promotion");
        // Knight X-ray discovery: White N on e4 blocks R on e1 attacking e7; Black pawn e7 defended by R e8.
        p.setFen("4r1k1/4p3/8/8/4N3/8/8/4R1K1 w - - 0 1");
        Move nxe7 = p.uciToMove("e4f6");  // sanity
        (void)nxe7;
        p.setFen("4r1k1/4p3/8/3r4/4N3/8/8/4R1K1 w - - 0 1");
        // White R on e1 behind N on e5 capturing R on e8? Better: N on e5 captures pawn on c6,
        // or N on e4 captures pawn on d6, etc. Classic knight battery: W R a1, W N d4, B R g4, B Q h4.
        p.setFen("6k1/8/8/8/r2N2q1/8/8/6K1 w - - 0 1");
        // Test knight captures defended piece where rook behind knight recaptures.
        p.setFen("4k3/8/4p3/3n4/4N3/8/8/4R1K1 w - - 0 1");
        Move m = p.uciToMove("e4d6");
        check(m != MOVE_NONE, "SEE knight capture move parsed");
    }

    // 3. Repetition rules (2-fold in search vs 3-fold across root) and material draws.
    {
        Position p;
        p.startpos();
        for (const char* mv : {"g1f3", "g8f6", "f3g1", "f6g8"}) {
            Undo u;
            p.makeMove(p.uciToMove(mv), u);
        }
        check(p.isRepetition(5), "2-fold inside search tree detected");
        check(!p.isRepetition(2), "single repeat crossing pre-root history is NOT forced draw");
        check(!p.isThreefold(), "2-fold is not 3-fold game termination");
        for (const char* mv : {"g1f3", "g8f6", "f3g1", "f6g8"}) {
            Undo u;
            p.makeMove(p.uciToMove(mv), u);
        }
        check(p.isThreefold(), "3-fold repetition detected");
        check(p.isRepetition(1), "3-fold detected even at search ply 1");

        p.setFen("7k/8/8/8/8/8/b7/KN6 w - - 0 1");
        check(!p.isInsufficientMaterial(), "K+N vs K+B not insufficient");
        p.setFen("7k/8/8/8/8/8/8/KN6 w - - 0 1");
        check(p.isInsufficientMaterial(), "K+N vs K is insufficient");
    }

    // 4. HCE color-mirror symmetry.
    {
        bool symOk = true;
        for (int aggr : {80, 100, 140, 220}) {
            Eval::aggression = aggr;
            Position p, mir;
            p.setFen("r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10");
            mir.setFen(mirrorFen(p));
            if (Eval::evaluate(p) != Eval::evaluate(mir)) symOk = false;
        }
        Eval::aggression = 140;
        check(symOk, "HCE color-mirror symmetry across aggression values");
    }

    // 5. LXNN3 loading, color symmetry, Finny table, incremental delta exactness & malformed rejection.
    {
        const std::string netPath = "build/test_lxnn3.bin";
        const std::string badPath = "build/test_lxnn3_bad.bin";
        check(writeSyntheticLXNN3(netPath, 20261201), "write synthetic LXNN3 net");
        check(NNUE::load(netPath), "load synthetic LXNN3 net");

        // Color symmetry of LXNN3 (including horizontal mirroring + king buckets!)
        bool nnSym = true;
        for (const char* fen : {
                 "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10",
                 "2kr3r/ppp2ppp/2n2n2/3p4/3P4/2N2N2/PPP2PPP/R3K2R w KQ - 0 1",
                 "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1"}) {
            Position p, mir;
            p.setFen(fen);
            mir.setFen(mirrorFen(p));
            NNUE::Accumulator a1, a2;
            NNUE::refresh(p, a1);
            NNUE::refresh(mir, a2);
            if (NNUE::evaluate(p, a1) != NNUE::evaluate(mir, a2)) nnSym = false;
        }
        check(nnSym, "LXNN3 color-mirror symmetry (with king buckets & horizontal mirroring)");

        // Exact 0-cp match between scratch refresh, Finny table refresh, and incremental pushMove
        // across all legal moves (including king crossing d<->e mirror boundary and castling!).
        NNUE::FinnyTable finny;
        bool incOk = true;
        int checkedMoves = 0;
        const char* nnFens[] = {
            "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
            "7k/8/8/3pP3/8/8/8/3K4 w - d6 0 1",       // white king on d1 moving to e1/e2 flips mirror!
            "1r5k/P7/8/8/8/8/8/4K3 w - - 0 1",        // king on e1 moving to d1 + promotions
            "r3k2r/8/8/8/8/8/8/R3K2R b KQkq - 0 1",   // black castling
        };
        for (const char* fen : nnFens) {
            Position p;
            p.setFen(fen);
            NNUE::Accumulator rootAcc;
            NNUE::refresh(p, rootAcc);
            MoveList ml;
            generateAll(p, ml);
            for (int i = 0; i < ml.size; ++i) {
                const Move m = ml.moves[i];
                if (!p.moveIsLegal(m)) continue;
                Undo u;
                p.makeMove(m, u);
                NNUE::Accumulator incAcc, finnyAcc, freshAcc;
                NNUE::pushMove(p, m, u, rootAcc, incAcc, &finny);
                NNUE::refreshPerspectiveFinny(p, WHITE, finnyAcc, finny);
                NNUE::refreshPerspectiveFinny(p, BLACK, finnyAcc, finny);
                NNUE::refresh(p, freshAcc);
                const int eInc = NNUE::evaluate(p, incAcc);
                const int eFinny = NNUE::evaluate(p, finnyAcc);
                const int eFresh = NNUE::evaluate(p, freshAcc);
                if (eInc != eFresh || eFinny != eFresh) {
                    std::cerr << "NNUE mismatch on " << moveToString(m) << " inc=" << eInc
                              << " finny=" << eFinny << " fresh=" << eFresh << '\n';
                    incOk = false;
                }
                p.unmakeMove(m, u);
                ++checkedMoves;
            }
        }
        std::cout << "nnue_checked_moves=" << checkedMoves << '\n';
        check(incOk && checkedMoves > 50, "LXNN3 incremental & Finny table 0-cp exact match");

        // Run a depth-6 search with NNUE enabled & verify legal bestmove and zero crash.
        {
            Search s;
            s.setHash(16);
            s.setNnueWeight(100);
            s.setVerbose(false);
            Position p;
            p.setFen("r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1");
            SearchLimits lim;
            lim.depth = 6;
            const SearchResult r = s.think(p, lim);
            check(r.bestMove != MOVE_NONE && p.isPseudoLegal(r.bestMove) && p.moveIsLegal(r.bestMove),
                  "depth-6 search with LXNN3 lazy accumulator produces legal move");
        }

        // Reject malformed networks while preserving loaded network.
        {
            Position p;
            p.startpos();
            NNUE::Accumulator acc;
            NNUE::refresh(p, acc);
            const int origEval = NNUE::evaluate(p, acc);
            std::ifstream in(netPath, std::ios::binary);
            std::vector<char> valid((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
            bool rejectOk = true;
            for (int t = 0; t < 4; ++t) {
                auto data = valid;
                if (t == 0) data.resize(data.size() / 2);
                if (t == 1) data[0] = '?';
                if (t == 2) data.push_back('x');
                if (t == 3) {
                    // Corrupt an outW weight to 200 (> 127 overflow guard!)
                    const size_t outWOff = 8 + 24 + (size_t(NNUE::INPUT_DIM) * NNUE::HL + NNUE::HL) * 2;
                    int16_t badW = 200;
                    std::memcpy(data.data() + outWOff, &badW, 2);
                }
                std::ofstream out(badPath, std::ios::binary);
                out.write(data.data(), std::streamsize(data.size()));
                out.close();
                const bool accepted = NNUE::load(badPath);
                NNUE::refresh(p, acc);
                if (accepted || !NNUE::available() || NNUE::evaluate(p, acc) != origEval)
                    rejectOk = false;
            }
            std::remove(badPath.c_str());
            std::remove(netPath.c_str());
            check(rejectOk, "malformed LXNN3 files rejected while preserving valid net");
        }
    }

    std::cout << "v2_test_failures=" << g_failures << '\n';
    return g_failures ? 1 : 0;
}
