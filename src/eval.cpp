#include "eval.h"

#include <algorithm>
#include <cmath>

namespace Eval {
int aggression = 140;
}

namespace {

constexpr int MatMg[PT_NB] = {100, 320, 330, 500, 900, 0};
constexpr int MatEg[PT_NB] = {120, 310, 330, 540, 950, 0};

constexpr int MobMg[PT_NB] = {0, 4, 5, 2, 1, 0};
constexpr int MobEg[PT_NB] = {0, 4, 5, 4, 2, 0};

constexpr int KingAttackWeight[PT_NB] = {0, 2, 2, 3, 5, 0};

constexpr int PST_MG[PT_NB][64] = {
    {// Pawn
     0, 0, 0, 0, 0, 0, 0, 0,
     50, 50, 50, 50, 50, 50, 50, 50,
     10, 10, 20, 30, 30, 20, 10, 10,
     5, 5, 10, 25, 25, 10, 5, 5,
     0, 0, 0, 20, 20, 0, 0, 0,
     5, -5, -10, 0, 0, -10, -5, 5,
     5, 10, 10, -20, -20, 10, 10, 5,
     0, 0, 0, 0, 0, 0, 0, 0},
    {// Knight
     -50, -40, -30, -30, -30, -30, -40, -50,
     -40, -20, 0, 0, 0, 0, -20, -40,
     -30, 0, 10, 15, 15, 10, 0, -30,
     -30, 5, 15, 20, 20, 15, 5, -30,
     -30, 0, 15, 20, 20, 15, 0, -30,
     -30, 5, 10, 15, 15, 10, 5, -30,
     -40, -20, 0, 5, 5, 0, -20, -40,
     -50, -40, -30, -30, -30, -30, -40, -50},
    {// Bishop
     -20, -10, -10, -10, -10, -10, -10, -20,
     -10, 0, 0, 0, 0, 0, 0, -10,
     -10, 0, 5, 10, 10, 5, 0, -10,
     -10, 5, 5, 10, 10, 5, 5, -10,
     -10, 0, 10, 10, 10, 10, 0, -10,
     -10, 10, 10, 10, 10, 10, 10, -10,
     -10, 5, 0, 0, 0, 0, 5, -10,
     -20, -10, -10, -10, -10, -10, -10, -20},
    {// Rook
     0, 0, 0, 0, 0, 0, 0, 0,
     5, 10, 10, 10, 10, 10, 10, 5,
     -5, 0, 0, 0, 0, 0, 0, -5,
     -5, 0, 0, 0, 0, 0, 0, -5,
     -5, 0, 0, 0, 0, 0, 0, -5,
     -5, 0, 0, 0, 0, 0, 0, -5,
     -5, 0, 0, 0, 0, 0, 0, -5,
     0, 0, 0, 5, 5, 0, 0, 0},
    {// Queen
     -20, -10, -10, -5, -5, -10, -10, -20,
     -10, 0, 0, 0, 0, 0, 0, -10,
     -10, 0, 5, 5, 5, 5, 0, -10,
     -5, 0, 5, 5, 5, 5, 0, -5,
     0, 0, 5, 5, 5, 5, 0, -5,
     -10, 5, 5, 5, 5, 5, 0, -10,
     -10, 0, 5, 0, 0, 0, 0, -10,
     -20, -10, -10, -5, -5, -10, -10, -20},
    {// King
     -30, -40, -40, -50, -50, -40, -40, -30,
     -30, -40, -40, -50, -50, -40, -40, -30,
     -30, -40, -40, -50, -50, -40, -40, -30,
     -30, -40, -40, -50, -50, -40, -40, -30,
     -20, -30, -30, -40, -40, -30, -30, -20,
     -10, -20, -20, -20, -20, -20, -20, -10,
     20, 20, 0, 0, 0, 0, 20, 20,
     20, 30, 10, 0, 0, 10, 30, 20}};

constexpr int PST_EG[PT_NB][64] = {
    {// Pawn
     0, 0, 0, 0, 0, 0, 0, 0,
     90, 90, 90, 90, 90, 90, 90, 90,
     55, 55, 55, 55, 55, 55, 55, 55,
     30, 30, 30, 30, 30, 30, 30, 30,
     15, 15, 15, 15, 15, 15, 15, 15,
     5, 5, 5, 5, 5, 5, 5, 5,
     0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0},
    {// Knight
     -40, -30, -20, -20, -20, -20, -30, -40,
     -30, -15, 0, 5, 5, 0, -15, -30,
     -20, 5, 15, 20, 20, 15, 5, -20,
     -20, 10, 20, 25, 25, 20, 10, -20,
     -20, 10, 20, 25, 25, 20, 10, -20,
     -20, 5, 15, 20, 20, 15, 5, -20,
     -30, -15, 0, 5, 5, 0, -15, -30,
     -40, -30, -20, -20, -20, -20, -30, -40},
    {// Bishop
     -15, -10, -5, -5, -5, -5, -10, -15,
     -10, 0, 5, 5, 5, 5, 0, -10,
     -5, 5, 10, 10, 10, 10, 5, -5,
     -5, 5, 10, 15, 15, 10, 5, -5,
     -5, 5, 10, 15, 15, 10, 5, -5,
     -5, 5, 10, 10, 10, 10, 5, -5,
     -10, 0, 5, 5, 5, 5, 0, -10,
     -15, -10, -5, -5, -5, -5, -10, -15},
    {// Rook
     0, 0, 0, 0, 0, 0, 0, 0,
     10, 15, 15, 15, 15, 15, 15, 10,
     5, 5, 5, 5, 5, 5, 5, 5,
     0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0},
    {// Queen
     -20, -10, -10, -5, -5, -10, -10, -20,
     -10, 0, 0, 0, 0, 0, 0, -10,
     -10, 0, 5, 5, 5, 5, 0, -10,
     -5, 0, 5, 5, 5, 5, 0, -5,
     0, 0, 5, 5, 5, 5, 0, -5,
     -10, 5, 5, 5, 5, 5, 0, -10,
     -10, 0, 5, 0, 0, 0, 0, -10,
     -20, -10, -10, -5, -5, -10, -10, -20},
    {// King
     -50, -40, -30, -20, -20, -30, -40, -50,
     -30, -20, -10, 0, 0, -10, -20, -30,
     -30, -10, 20, 30, 30, 20, -10, -30,
     -30, -10, 30, 40, 40, 30, -10, -30,
     -30, -10, 30, 40, 40, 30, -10, -30,
     -30, -10, 20, 30, 30, 20, -10, -30,
     -30, -30, 0, 0, 0, 0, -30, -30,
     -50, -30, -30, -30, -30, -30, -30, -50}};

constexpr int PassedMg[8] = {0, 0, 8, 18, 32, 55, 90, 0};
constexpr int PassedEg[8] = {0, 4, 12, 24, 45, 80, 130, 0};

inline int pstIndex(Color c, Square s) { return c == WHITE ? (s ^ 56) : s; }
inline int chebyshev(Square a, Square b) {
    return std::max(std::abs(fileOf(a) - fileOf(b)), std::abs(rankOf(a) - rankOf(b)));
}

Bitboard g_adjacent[8];
Bitboard g_frontSpan[2][64];
Bitboard g_outpostSpan[2][64];  // adjacent files strictly ahead
Bitboard g_behindSpan[2][64];   // adjacent files same rank or behind
Bitboard g_kingZoneFiles[8];    // king file + adjacent files
Bitboard g_kingBigZone[64];     // 5x5 Chebyshev radius <= 2 around king

struct EvalTables {
    EvalTables() {
        for (int f = 0; f < 8; ++f) {
            g_adjacent[f] = 0;
            if (f > 0) g_adjacent[f] |= BB::FILE_A << (f - 1);
            if (f < 7) g_adjacent[f] |= BB::FILE_A << (f + 1);
            g_kingZoneFiles[f] = g_adjacent[f] | (BB::FILE_A << f);
        }
        for (int s = 0; s < 64; ++s) {
            Bitboard bz = 0;
            for (int t = 0; t < 64; ++t) {
                if (chebyshev(Square(s), Square(t)) <= 2) bz |= squareBB(Square(t));
            }
            g_kingBigZone[s] = bz;
        }
        for (int c = 0; c < 2; ++c) {
            const int step = (c == WHITE ? 1 : -1);
            for (int s = 0; s < 64; ++s) {
                Bitboard front = 0, outpost = 0, behind = 0;
                const int f = fileOf(s);
                const int r0 = rankOf(s);
                for (int r = r0 + step; r >= 0 && r < 8; r += step) {
                    for (int df = -1; df <= 1; ++df) {
                        const int nf = f + df;
                        if (nf >= 0 && nf < 8) {
                            const Bitboard b = squareBB(makeSquare(nf, r));
                            front |= b;
                            if (df != 0) outpost |= b;
                        }
                    }
                }
                for (int r = r0; r >= 0 && r < 8; r -= step) {
                    for (int df = -1; df <= 1; df += 2) {
                        const int nf = f + df;
                        if (nf >= 0 && nf < 8) behind |= squareBB(makeSquare(nf, r));
                    }
                }
                g_frontSpan[c][s] = front;
                g_outpostSpan[c][s] = outpost;
                g_behindSpan[c][s] = behind;
            }
        }
    }
};
const EvalTables g_evalTables;

inline int kingDanger(int units, int attackers) {
    int d = units * units / 16 + attackers * 6;
    return std::min(d, 650);
}

// Ultra-fast O(1) bitboard king-zone pressure (~8 ns, ZERO slider lookups!).
inline int fastKingPressure(const Position& pos, Color att, Color def) {
    const Square dk = pos.kingSquare(def);
    const int kf = fileOf(dk);
    const Bitboard zone = g_kingBigZone[dk];
    const Bitboard kFiles = g_kingZoneFiles[kf];

    const Bitboard attQ = pos.pieces(att, QUEEN);
    const Bitboard attR = pos.pieces(att, ROOK);
    const Bitboard attB = pos.pieces(att, BISHOP);
    const Bitboard attN = pos.pieces(att, KNIGHT);

    int pressure = 0;
    // Attacking pieces physically infiltrating the 5x5 enemy king zone
    pressure += popcount(attQ & zone) * 14;
    pressure += popcount(attR & (zone | kFiles)) * 7;
    pressure += popcount(attN & zone) * 7;
    pressure += popcount(attB & zone) * 6;

    // Queen presence + open/shattered pawn shelter on enemy king files
    if (attQ) pressure += 5;
    if (attQ | attR) {
        const int shieldPawns = popcount(pos.pieces(def, PAWN) & kFiles);
        if (shieldPawns < 2) pressure += (2 - shieldPawns) * 6;
    }
    return std::min(pressure, 60);
}

}  // namespace

int Eval::applyStyle(const Position& pos, int rawNnue, Color rootColor, int rootMatDiff, int aggr) {
    const int a = clampInt(aggr, 50, 250);
    // Neutral mode: pure NNUE with zero bias.
    if (a == 100) return rawNnue;

    const int phase = pos.gamePhase();  // 0..24
    if (phase <= 6) return rawNnue;     // Endgames: never distort pure technique!

    const int absEval = std::abs(rawNnue);
    if (absEval >= 450) return rawNnue;  // Decided games: let NNUE + search convert cleanly!

    const Color us = Color(pos.side);
    const Color them = Color(us ^ 1);
    const int styleScale = a - 100;  // +40 at default 140, up to +150 at 250

    // Taper smoothly: full in sharp middlegame (phase 16..24), zero by phase 6.
    // Concentrate style strictly inside the balanced/unclear band (|rawNnue| <= 200)
    // so Lixian breaks ties toward ruthless king attacks & sound sacrifices without
    // ever mistaking an unsound blunder (-70 cp) for a good move!
    const int phaseFactor = std::min(24, (phase - 6) * 24 / 12);  // 0..24
    const int certaintyFactor = (absEval <= 180) ? 100 : std::max(0, 100 - (absEval - 180) * 100 / 270);

    int bonus = 0;

    // 1. Symmetric King-Zone Firepower Tiebreaker (scaled gently so NNUE stays boss).
    const int ourHeat = fastKingPressure(pos, us, them);
    const int theirHeat = fastKingPressure(pos, them, us);
    const int heatDiff = ourHeat - theirHeat;
    bonus += (heatDiff * styleScale) / 280;

    // 2. Precision Sound-Sacrifice & Tension Tiebreaker (only when aggr > 100 AND not losing!).
    if (styleScale > 0) {
        const int matUs = pos.simpleMaterial(us);
        const int matThem = pos.simpleMaterial(them);
        const int matDiff = matUs - matThem;  // STM POV
        const int compensation = rawNnue - matDiff;

        const int rootSign = (us == rootColor) ? 1 : -1;
        const int rootHeat = (us == rootColor) ? ourHeat : theirHeat;
        const int rootMatNow = (us == rootColor) ? matDiff : -matDiff;
        const int rootComp = (us == rootColor) ? compensation : -compensation;
        const int rootEval = (us == rootColor) ? rawNnue : -rawNnue;

        int rootBoost = 0;

        // (a) Keep queens & attacking tension when objectively equal or better (rootEval >= -30).
        if (rootEval >= -30) {
            const int hasQueens = (pos.pieces(QUEEN) != 0) ? 4 : 0;
            rootBoost += ((rootHeat / 6 + hasQueens) * styleScale) / 140;
        }

        // (b) Sound Sacrifice Tiebreaker: ONLY when NNUE ITSELF confirms the sacrifice is
        // genuinely sound (rootEval >= -35, strong dynamic compensation >= 120, active attack)!
        const int sacDepth = std::max(0, rootMatDiff - rootMatNow);
        if ((sacDepth >= 80 || rootMatNow <= -80) && rootEval >= -35 && rootComp >= 120 && rootHeat >= 12) {
            const int sacTerm = std::min(16, (rootComp / 16) + (rootHeat / 6));
            rootBoost += (sacTerm * styleScale) / 120;
        }

        rootBoost = std::min(rootBoost, (styleScale * 22) / 100);
        bonus += rootSign * rootBoost;
    }

    bonus = (bonus * phaseFactor * certaintyFactor) / (24 * 100);
    const int maxCap = std::max(10, std::min(45, std::abs(styleScale) * 40 / 100));
    bonus = clampInt(bonus, -maxCap, maxCap);
    return clampInt(rawNnue + bonus, -29000, 29000);
}

bool Eval::isKingAttackMove(const Position& pos, Move m) {
    const Color them = Color(pos.side ^ 1);
    const Square ek = pos.kingSquare(them);
    const Square to = toSq(m);
    const Bitboard toBB = squareBB(to);
    const Bitboard ring = KingAttacks[ek] | squareBB(ek);
    if (ring & toBB) return true;
    const PieceType pt = typeOf(pos.pieceOn(fromSq(m)));
    if (pt == KNIGHT && (KnightAttacks[to] & ring)) return true;
    if (pt == QUEEN && (g_kingBigZone[ek] & toBB)) return true;
    if (pt == ROOK && (g_kingZoneFiles[fileOf(ek)] & toBB)) {
        const int relRank = (pos.side == WHITE) ? rankOf(to) : (7 - rankOf(to));
        if (relRank >= 2) return true;
    }
    // Pawn storm approaching enemy king
    if (pt == PAWN && (g_kingZoneFiles[fileOf(ek)] & toBB)) {
        const int dist = std::abs(rankOf(to) - rankOf(ek));
        if (dist <= 3) return true;
    }
    return false;
}

int Eval::evaluate(const Position& pos) {
    int mg = 0, eg = 0;
    int materialW = 0, materialB = 0;
    const Color us = Color(pos.side);

    Bitboard pawnsBB[2] = {pos.pieces(WHITE, PAWN), pos.pieces(BLACK, PAWN)};
    int pawnFileCount[2][8] = {};
    for (int c = 0; c < 2; ++c) {
        Bitboard b = pawnsBB[c];
        while (b) {
            const Square s = popLsb(b);
            ++pawnFileCount[c][fileOf(s)];
        }
    }

    Bitboard pawnAtt[2] = {shiftNE(pawnsBB[0]) | shiftNW(pawnsBB[0]),
                           shiftSE(pawnsBB[1]) | shiftSW(pawnsBB[1])};
    Bitboard kingRing[2] = {KingAttacks[pos.kingSquare(WHITE)] | squareBB(pos.kingSquare(WHITE)),
                            KingAttacks[pos.kingSquare(BLACK)] | squareBB(pos.kingSquare(BLACK))};
    Bitboard mobilityArea[2];
    for (int c = 0; c < 2; ++c) {
        const Bitboard ownKing = squareBB(pos.kingSquare(Color(c)));
        mobilityArea[c] = ~(pawnsBB[c] | ownKing | pawnAtt[c ^ 1]);
    }

    int attackUnits[2] = {0, 0};
    int attackCount[2] = {0, 0};

    for (int c = 0; c < 2; ++c) {
        const Bitboard intoRing = pawnAtt[c] & kingRing[c ^ 1];
        if (intoRing) {
            attackUnits[c] += popcount(intoRing);
            attackCount[c] += 1;
        }
    }

    for (int c = 0; c < 2; ++c) {
        const Color col = Color(c);
        const int sign = (c == WHITE ? 1 : -1);
        for (int pt = PAWN; pt <= KING; ++pt) {
            Bitboard b = pos.pieces(col, PieceType(pt));
            while (b) {
                const Square s = popLsb(b);
                const int idx = pstIndex(col, s);
                mg += sign * (MatMg[pt] + PST_MG[pt][idx]);
                eg += sign * (MatEg[pt] + PST_EG[pt][idx]);
                if (c == WHITE) materialW += MatMg[pt]; else materialB += MatMg[pt];

                if (pt == KNIGHT || pt == BISHOP || pt == ROOK || pt == QUEEN) {
                    Bitboard att;
                    switch (pt) {
                        case KNIGHT: att = KnightAttacks[s]; break;
                        case BISHOP: att = bishopAttacks(s, pos.occupied); break;
                        case ROOK: att = rookAttacks(s, pos.occupied); break;
                        default: att = queenAttacks(s, pos.occupied); break;
                    }
                    att &= ~pos.pieces(col);

                    const int mob = popcount(att & mobilityArea[c]);
                    mg += sign * MobMg[pt] * mob;
                    eg += sign * MobEg[pt] * mob;

                    const Bitboard intoRing = att & kingRing[c ^ 1];
                    if (intoRing) {
                        const int cnt = popcount(intoRing);
                        attackUnits[c] += KingAttackWeight[pt] * cnt;
                        attackCount[c] += 1;
                    }

                    Bitboard targets = att & pos.pieces(Color(c ^ 1));
                    while (targets) {
                        const Square ts = popLsb(targets);
                        if (pawnAtt[c ^ 1] & squareBB(ts)) continue;
                        const PieceType tpt = typeOf(pos.pieceOn(ts));
                        const int bonus = 6 + MatMg[tpt] / 32;
                        mg += sign * bonus;
                        eg += sign * bonus / 2;
                    }
                }
            }
        }
    }

    for (int c = 0; c < 2; ++c) {
        const int sign = (c == WHITE ? 1 : -1);
        const Bitboard targets = pawnAtt[c] & pos.pieces(Color(c ^ 1)) &
                                 ~pos.pieces(Color(c ^ 1), PAWN);
        const int bonus = 8 * popcount(targets);
        mg += sign * bonus;
        eg += sign * bonus / 2;
    }

    // Pawn structure (fixed backward pawn & candidate passer).
    for (int c = 0; c < 2; ++c) {
        const Color col = Color(c);
        const Color opp = Color(c ^ 1);
        const int sign = (c == WHITE ? 1 : -1);
        const Bitboard ownPawns = pawnsBB[c];
        const Bitboard enemyPawns = pawnsBB[c ^ 1];
        Bitboard b = ownPawns;
        int islands = 0;
        for (int f = 0; f < 8; ++f)
            if (pawnFileCount[c][f] && (f == 0 || !pawnFileCount[c][f - 1])) ++islands;
        if (islands > 1) {
            mg -= sign * 8 * (islands - 1);
            eg -= sign * 6 * (islands - 1);
        }

        while (b) {
            const Square s = popLsb(b);
            const int f = fileOf(s);
            const int relRank = (c == WHITE ? rankOf(s) : 7 - rankOf(s));
            const Bitboard adj = g_adjacent[f];

            const bool isolated = !(ownPawns & adj);
            if (isolated) {
                mg -= sign * 12;
                eg -= sign * 8;
            }
            if (pawnFileCount[c][f] > 1) {
                mg -= sign * 8;
                eg -= sign * 14;
            }
            const Bitboard support = PawnAttacks[opp][s] & ownPawns;
            if (support) {
                mg += sign * 4;
                eg += sign * 3;
            }
            if (ownPawns & adj & (BB::RANK_1 << (rankOf(s) * 8))) {
                mg += sign * 4;
                eg += sign * 3;
            }

            const Bitboard front = g_frontSpan[c][s];
            const bool passed = !(front & enemyPawns);
            if (passed) {
                mg += sign * PassedMg[relRank];
                eg += sign * PassedEg[relRank];

                const Square promo = makeSquare(f, c == WHITE ? 7 : 0);
                const int ownDist = chebyshev(pos.kingSquare(col), promo);
                const int oppDist = chebyshev(pos.kingSquare(opp), promo);
                eg += sign * (oppDist - ownDist) * 5;

                const Square ahead = Square(s + (c == WHITE ? 8 : -8));
                if (ahead >= 0 && ahead < 64 && pos.isOccupied(ahead)) {
                    mg -= sign * 15;
                    eg -= sign * 25;
                }
                if (support) {
                    mg += sign * 8;
                    eg += sign * 12;
                }
            } else {
                // Candidate passer: open on own file and supported
                if (!(front & enemyPawns & (BB::FILE_A << f)) && support) {
                    mg += sign * 6;
                    eg += sign * 10;
                }
            }

            // True backward pawn: not isolated, no friendly pawn behind/beside on adjacent files,
            // and stop square controlled by enemy pawn.
            const Square stop = Square(s + (c == WHITE ? 8 : -8));
            if (!isolated && stop >= 0 && stop < 64 &&
                !(ownPawns & g_behindSpan[c][s]) &&
                (pawnAtt[c ^ 1] & squareBB(stop))) {
                mg -= sign * 8;
                eg -= sign * 5;
            }
        }
    }

    // Rooks, bishop pair, outposts (fixed to check adjacent files only), bad bishops.
    for (int c = 0; c < 2; ++c) {
        const Color col = Color(c);
        const Color opp = Color(c ^ 1);
        const int sign = (c == WHITE ? 1 : -1);
        const Bitboard ownPawns = pawnsBB[c];
        const Bitboard enemyPawns = pawnsBB[c ^ 1];
        const Bitboard allPawns = ownPawns | enemyPawns;

        Bitboard rooks = pos.pieces(col, ROOK);
        while (rooks) {
            const Square s = popLsb(rooks);
            const int f = fileOf(s);
            if (!(allPawns & (BB::FILE_A << f))) {
                mg += sign * 22;
                eg += sign * 10;
            } else if (!(ownPawns & (BB::FILE_A << f))) {
                mg += sign * 10;
                eg += sign * 5;
            }
            if ((c == WHITE ? rankOf(s) : 7 - rankOf(s)) == 6) {
                mg += sign * 16;
                eg += sign * 10;
            }
        }
        Bitboard rooks2 = pos.pieces(col, ROOK);
        while (rooks2) {
            const Square s1 = popLsb(rooks2);
            Bitboard rooks3 = rooks2;
            while (rooks3) {
                const Square s2 = popLsb(rooks3);
                if (rookAttacks(s1, pos.occupied) & squareBB(s2)) {
                    mg += sign * 8;
                    eg += sign * 5;
                }
            }
        }

        if (popcount(pos.pieces(col, BISHOP)) >= 2) {
            mg += sign * 28;
            eg += sign * 42;
        }

        Bitboard bishops = pos.pieces(col, BISHOP);
        while (bishops) {
            const Square s = popLsb(bishops);
            const Bitboard colorMask =
                (squareBB(s) & BB::DARK_SQUARES) ? BB::DARK_SQUARES : BB::LIGHT_SQUARES;
            const Bitboard sameColorPawns = ownPawns & colorMask;
            mg -= sign * 3 * popcount(sameColorPawns);
            eg -= sign * 2 * popcount(sameColorPawns);
        }

        Bitboard knights = pos.pieces(col, KNIGHT);
        while (knights) {
            const Square s = popLsb(knights);
            const int relRank = (c == WHITE ? rankOf(s) : 7 - rankOf(s));
            if (relRank >= 3 && relRank <= 5 && (PawnAttacks[opp][s] & ownPawns) &&
                !(g_outpostSpan[c][s] & enemyPawns)) {
                mg += sign * 22;
                eg += sign * 12;
            }
        }
    }

    // King shelter and pawn storm (middlegame only).
    for (int c = 0; c < 2; ++c) {
        const Color col = Color(c);
        const int sign = (c == WHITE ? 1 : -1);
        const Square ks = pos.kingSquare(col);
        const int kf = fileOf(ks);
        const int kr = rankOf(ks);
        const int dir = (c == WHITE ? 1 : -1);
        const int relRank = (c == WHITE ? kr : 7 - kr);
        if (relRank <= 1) {
            int shield = 0;
            for (int df = -1; df <= 1; ++df) {
                const int f = kf + df;
                if (f < 0 || f > 7) continue;
                int dist = -1;
                for (int d = 1; d <= 3; ++d) {
                    const int r = kr + dir * d;
                    if (r < 0 || r > 7) break;
                    if (pos.pieces(col, PAWN) & squareBB(makeSquare(f, r))) {
                        dist = d;
                        break;
                    }
                }
                if (dist < 0)
                    shield -= 18;
                else
                    shield += (4 - dist) * 8;

                const Bitboard fileMask = BB::FILE_A << f;
                if (!(pawnsBB[c] & fileMask) && !(pawnsBB[c ^ 1] & fileMask))
                    shield -= 8;

                Bitboard storm = pawnsBB[c ^ 1] & (BB::FILE_A << f);
                while (storm) {
                    const Square ps = popLsb(storm);
                    const int pr = rankOf(ps);
                    const int advance = (c == WHITE ? pr - kr : kr - pr);
                    if (advance > 0 && advance <= 3) shield -= 12;
                }
            }
            mg += sign * shield;
        }
    }

    // Symmetric king danger scaled by aggression.
    const int aggr = clampInt(Eval::aggression, 50, 250);
    const int dangerWhite = kingDanger(attackUnits[BLACK], attackCount[BLACK]);
    const int dangerBlack = kingDanger(attackUnits[WHITE], attackCount[WHITE]);
    mg += (dangerBlack - dangerWhite) * aggr / 100;

    // Single-scaled initiative compensation (fixed double aggr scaling bug).
    const int matDiff = materialW - materialB;
    if (matDiff < 0)
        mg += std::min(-matDiff / 4, dangerBlack / 2) * aggr / 100;
    else if (matDiff > 0)
        mg -= std::min(matDiff / 4, dangerWhite / 2) * aggr / 100;

    int phase = pos.gamePhase();
    if (phase <= 8 && std::abs(matDiff) >= 350) {
        const Color strong = (matDiff > 0 ? WHITE : BLACK);
        const Color weak = Color(strong ^ 1);
        if (pos.nonPawnMaterial(weak) <= 1) {
            const Square wk = pos.kingSquare(weak);
            const Square sk = pos.kingSquare(strong);
            const int edge = std::max(std::abs(2 * fileOf(wk) - 7),
                                      std::abs(2 * rankOf(wk) - 7));
            const int prox = 14 - chebyshev(sk, wk);
            const int bonus = edge * 9 + prox * 6;
            if (strong == WHITE)
                eg += bonus;
            else
                eg -= bonus;
        }
    }

    int score = (mg * phase + eg * (24 - phase)) / 24;
    const int tempo = 12;
    score += (us == WHITE ? tempo : -tempo);
    return (us == WHITE ? score : -score);
}
