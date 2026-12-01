#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#include "eval.h"
#include "nnue.h"
#include "position.h"
#define private public
#include "search.h"
#undef private
#include "movegen.h"

static int failures = 0;
void require(bool pass, const char* label) {
    std::cout << (pass ? "PASS " : "FAIL ") << label << '\n';
    if (!pass) ++failures;
}
std::string mirrorFen(const Position& p) {
    const char* chars = "PNBRQKpnbrqk";
    std::string out;
    for (int r = 7; r >= 0; --r) {
        int empty = 0;
        for (int f = 0; f < 8; ++f) {
            const Piece pc = p.board[makeSquare(f, 7-r)];
            if (pc == NO_PIECE) ++empty;
            else {
                if (empty) { out += char('0' + empty); empty = 0; }
                out += chars[(int(pc) + 6) % 12];
            }
        }
        if (empty) out += char('0'+empty);
        if (r) out += '/';
    }
    return out + (p.side == WHITE ? " b - - 0 1" : " w - - 0 1");
}
int main(int argc, char** argv) {
    initBitboards(); Zobrist::init();
    Position p, mirrored;
    for (int aggression : {80, 100, 140, 220}) {
        Eval::aggression = aggression;
        p.setFen("r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10");
        mirrored.setFen(mirrorFen(p));
        require(Eval::evaluate(p) == Eval::evaluate(mirrored), "color-mirror evaluation");
    }
    Eval::aggression = 140;
    p.setFen("7k/8/8/8/8/8/b7/KN6 w - - 0 1");
    require(!p.isInsufficientMaterial(), "K+N versus K+B is not a dead position");
    p.setFen("7k/8/8/8/8/8/n7/KN6 w - - 0 1");
    require(!p.isInsufficientMaterial(), "K+N versus K+N is not a dead position");
    p.setFen("7k/8/8/8/8/8/8/KN6 w - - 0 1");
    require(p.isInsufficientMaterial(), "lone minor versus king is drawn");
    Search search; search.setHash(16); search.setVerbose(false);
    search.startMs = 0; search.hardMs = 0; search.softMs = 0;
    p.setFen("7k/P7/7p/8/8/8/8/6K1 w - - 0 1");
    const int promotion = search.quiescence(p, 600, 2000, 0);
    std::cout << "promotion_score=" << promotion << '\n';
    require(promotion > 600, "quiescence retains winning quiet promotion");
    p.startpos();
    for (const char* text : {"g1f3", "g8f6", "f3g1", "f6g8"}) {
        Undo u; const Move m=p.uciToMove(text); p.makeMove(m,u);
    }
    require(search.quiescence(p, -INF, INF, 0) == 0, "quiescence recognizes repetition history");
    if (argc > 1) {
        require(NNUE::load(argv[1]), "network loads");
        const char* fens[] = {
            "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
            "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1",
            "7k/8/8/3pP3/8/8/8/6K1 w - d6 0 1",
            "1r5k/P7/8/8/8/8/8/6K1 w - - 0 1"
        };
        int compared = 0;
        for (const char* fen : fens) {
            p.setFen(fen); NNUE::Accumulator root; NNUE::refresh(p, root);
            NNUE::evaluate(p, root);
            MoveList ml; generateAll(p,ml);
            for (int i=0;i<ml.size;++i) {
                const Move m=ml.moves[i]; if (!p.moveIsLegal(m)) continue;
                const std::string before=p.fen(); const auto key=p.key;
                NNUE::Accumulator inc=root, fresh;
                Undo u; p.makeMove(m,u); NNUE::pushMove(p,m,u,inc); NNUE::refresh(p,fresh);
                const int delta=std::abs(NNUE::evaluate(p,inc)-NNUE::evaluate(p,fresh));
                if (delta > 1) { ++failures; std::cerr << "incremental mismatch " << moveToString(m) << '\n'; }
                p.unmakeMove(m,u);
                if (p.fen()!=before || p.key!=key) ++failures;
                ++compared;
            }
        }
        std::cout << "incremental_positions=" << compared << '\n';
        // A null child must inherit its parent's piece features at this exact ply.
        p.startpos(); search.acc.resize(MAX_PLY+2); search.setNnueWeight(100);
        NNUE::refresh(p,search.acc[1]);
        std::fill(&search.acc[2].v[0][0], &search.acc[2].v[0][0]+2*NNUE::L1, -9999.0f);
        search.acc[2].actValid=false;
        search.nodes=0; search.stop.store(false);
        search.tt.clear();
        search.tt.store(p.key, 0, 0, TranspositionTable::UPPER, MOVE_NONE, 1);
        search.negamax(p,7,-20001,-20000,1,true);
        bool equal=true;
        for (int c=0;c<2;++c) for(int i=0;i<NNUE::L1;++i)
            equal &= std::abs(search.acc[2].v[c][i]-search.acc[1].v[c][i]) < 0.0001f;
        require(equal,"null-move accumulator inheritance");
    }
    std::cout << "regression_failures=" << failures << '\n';
    return failures ? 1 : 0;
}
