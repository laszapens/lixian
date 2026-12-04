#include "movegen.h"

namespace {

enum GenType { GEN_ALL, GEN_CAPTURES, GEN_QUIETS };

inline void addPawnPromotions(MoveList& ml, Square from, Square to, bool capture) {
    const int base = capture ? PROMO_CAP_N : PROMO_N;
    ml.add(makeMove(from, to, base + 3));  // queen first for better ordering
    ml.add(makeMove(from, to, base + 0));  // knight
    ml.add(makeMove(from, to, base + 2));  // rook
    ml.add(makeMove(from, to, base + 1));  // bishop
}

inline void addPawnPromotionQueen(MoveList& ml, Square from, Square to, bool capture) {
    ml.add(makeMove(from, to, (capture ? PROMO_CAP_N : PROMO_N) + 3));
}

template <GenType GT>
void generatePawnMoves(const Position& pos, MoveList& ml) {
    const Color us = Color(pos.side);
    const Color them = Color(us ^ 1);
    const Bitboard pawns = pos.pieces(us, PAWN);
    const Bitboard empty = ~pos.occupied;
    const Bitboard enemies = pos.pieces(them);

    if (us == WHITE) {
        const Bitboard rank8 = BB::RANK_8;
        if constexpr (GT != GEN_CAPTURES) {
            Bitboard push = (pawns << 8) & empty;
            Bitboard promoPush = push & rank8;
            push &= ~rank8;
            while (push) {
                const Square to = popLsb(push);
                ml.add(makeMove(Square(to - 8), to, QUIET));
            }
            if constexpr (GT == GEN_ALL) {
                while (promoPush) {
                    const Square to = popLsb(promoPush);
                    addPawnPromotions(ml, Square(to - 8), to, false);
                }
            } else if constexpr (GT == GEN_QUIETS) {
                // Underpromotions (Q promotion was already generated in GEN_CAPTURES stage)
                while (promoPush) {
                    const Square to = popLsb(promoPush);
                    const Square from = Square(to - 8);
                    ml.add(makeMove(from, to, PROMO_N));
                    ml.add(makeMove(from, to, PROMO_R));
                    ml.add(makeMove(from, to, PROMO_B));
                }
            }
            Bitboard dbl = ((pawns & BB::RANK_2) << 16) & empty & (empty << 8);
            while (dbl) {
                const Square to = popLsb(dbl);
                ml.add(makeMove(Square(to - 16), to, DOUBLE_PUSH));
            }
        }

        if constexpr (GT != GEN_QUIETS) {
            Bitboard capL = ((pawns & ~BB::FILE_A) << 7) & enemies;
            Bitboard capR = ((pawns & ~BB::FILE_H) << 9) & enemies;
            while (capL) {
                const Square to = popLsb(capL);
                const Square from = Square(to - 7);
                if (to >= 56)
                    addPawnPromotions(ml, from, to, true);
                else
                    ml.add(makeMove(from, to, CAPTURE));
            }
            while (capR) {
                const Square to = popLsb(capR);
                const Square from = Square(to - 9);
                if (to >= 56)
                    addPawnPromotions(ml, from, to, true);
                else
                    ml.add(makeMove(from, to, CAPTURE));
            }
            if (pos.ep != NO_SQ) {
                Bitboard epAttackers = PawnAttacks[BLACK][pos.ep] & pawns;
                while (epAttackers) {
                    const Square from = popLsb(epAttackers);
                    ml.add(makeMove(from, pos.ep, EP_CAPTURE));
                }
            }
        }
    } else {
        const Bitboard rank1 = BB::RANK_1;
        if constexpr (GT != GEN_CAPTURES) {
            Bitboard push = (pawns >> 8) & empty;
            Bitboard promoPush = push & rank1;
            push &= ~rank1;
            while (push) {
                const Square to = popLsb(push);
                ml.add(makeMove(Square(to + 8), to, QUIET));
            }
            if constexpr (GT == GEN_ALL) {
                while (promoPush) {
                    const Square to = popLsb(promoPush);
                    addPawnPromotions(ml, Square(to + 8), to, false);
                }
            } else if constexpr (GT == GEN_QUIETS) {
                while (promoPush) {
                    const Square to = popLsb(promoPush);
                    const Square from = Square(to + 8);
                    ml.add(makeMove(from, to, PROMO_N));
                    ml.add(makeMove(from, to, PROMO_R));
                    ml.add(makeMove(from, to, PROMO_B));
                }
            }
            Bitboard dbl = ((pawns & BB::RANK_7) >> 16) & empty & (empty >> 8);
            while (dbl) {
                const Square to = popLsb(dbl);
                ml.add(makeMove(Square(to + 16), to, DOUBLE_PUSH));
            }
        }

        if constexpr (GT != GEN_QUIETS) {
            Bitboard capL = ((pawns & ~BB::FILE_A) >> 9) & enemies;
            Bitboard capR = ((pawns & ~BB::FILE_H) >> 7) & enemies;
            while (capL) {
                const Square to = popLsb(capL);
                const Square from = Square(to + 9);
                if (to <= 7)
                    addPawnPromotions(ml, from, to, true);
                else
                    ml.add(makeMove(from, to, CAPTURE));
            }
            while (capR) {
                const Square to = popLsb(capR);
                const Square from = Square(to + 7);
                if (to <= 7)
                    addPawnPromotions(ml, from, to, true);
                else
                    ml.add(makeMove(from, to, CAPTURE));
            }
            if (pos.ep != NO_SQ) {
                Bitboard epAttackers = PawnAttacks[WHITE][pos.ep] & pawns;
                while (epAttackers) {
                    const Square from = popLsb(epAttackers);
                    ml.add(makeMove(from, pos.ep, EP_CAPTURE));
                }
            }
        }
    }
}

template <GenType GT>
void generatePieceMoves(const Position& pos, MoveList& ml, PieceType pt) {
    const Color us = Color(pos.side);
    const Color them = Color(us ^ 1);
    const Bitboard own = pos.pieces(us);
    const Bitboard enemies = pos.pieces(them);
    const Bitboard targets =
        (GT == GEN_CAPTURES) ? enemies : ((GT == GEN_QUIETS) ? ~pos.occupied : ~own);

    Bitboard pieces = pos.pieces(us, pt);
    while (pieces) {
        const Square from = popLsb(pieces);
        Bitboard attacks;
        switch (pt) {
            case KNIGHT: attacks = KnightAttacks[from]; break;
            case BISHOP: attacks = bishopAttacks(from, pos.occupied); break;
            case ROOK: attacks = rookAttacks(from, pos.occupied); break;
            case QUEEN: attacks = queenAttacks(from, pos.occupied); break;
            default: attacks = 0; break;
        }
        attacks &= targets;
        while (attacks) {
            const Square to = popLsb(attacks);
            if constexpr (GT == GEN_CAPTURES)
                ml.add(makeMove(from, to, CAPTURE));
            else if constexpr (GT == GEN_QUIETS)
                ml.add(makeMove(from, to, QUIET));
            else
                ml.add(makeMove(from, to, (enemies & squareBB(to)) ? CAPTURE : QUIET));
        }
    }
}

template <GenType GT>
void generateKingMoves(const Position& pos, MoveList& ml) {
    const Color us = Color(pos.side);
    const Color them = Color(us ^ 1);
    const Square from = pos.kingSquare(us);
    const Bitboard own = pos.pieces(us);
    const Bitboard enemies = pos.pieces(them);
    const Bitboard targets =
        (GT == GEN_CAPTURES) ? enemies : ((GT == GEN_QUIETS) ? ~pos.occupied : ~own);
    Bitboard attacks = KingAttacks[from] & targets;
    while (attacks) {
        const Square to = popLsb(attacks);
        if constexpr (GT == GEN_CAPTURES)
            ml.add(makeMove(from, to, CAPTURE));
        else if constexpr (GT == GEN_QUIETS)
            ml.add(makeMove(from, to, QUIET));
        else
            ml.add(makeMove(from, to, (enemies & squareBB(to)) ? CAPTURE : QUIET));
    }

    if constexpr (GT == GEN_CAPTURES) return;

    constexpr Square E1 = 4, F1 = 5, G1 = 6, D1 = 3, C1 = 2, B1 = 1, A1 = 0, H1 = 7;
    constexpr Square E8 = 60, F8 = 61, G8 = 62, D8 = 59, C8 = 58, B8 = 57, A8 = 56, H8 = 63;

    if (us == WHITE) {
        if ((pos.castling & 1) && from == E1 &&
            pos.pieceOn(H1) == W_ROOK && pos.pieceOn(F1) == NO_PIECE &&
            pos.pieceOn(G1) == NO_PIECE &&
            !pos.isSquareAttacked(E1, them) && !pos.isSquareAttacked(F1, them) &&
            !pos.isSquareAttacked(G1, them)) {
            ml.add(makeMove(E1, G1, KING_CASTLE));
        }
        if ((pos.castling & 2) && from == E1 &&
            pos.pieceOn(A1) == W_ROOK && pos.pieceOn(D1) == NO_PIECE &&
            pos.pieceOn(C1) == NO_PIECE && pos.pieceOn(B1) == NO_PIECE &&
            !pos.isSquareAttacked(E1, them) && !pos.isSquareAttacked(D1, them) &&
            !pos.isSquareAttacked(C1, them)) {
            ml.add(makeMove(E1, C1, QUEEN_CASTLE));
        }
    } else {
        if ((pos.castling & 4) && from == E8 &&
            pos.pieceOn(H8) == B_ROOK && pos.pieceOn(F8) == NO_PIECE &&
            pos.pieceOn(G8) == NO_PIECE &&
            !pos.isSquareAttacked(E8, them) && !pos.isSquareAttacked(F8, them) &&
            !pos.isSquareAttacked(G8, them)) {
            ml.add(makeMove(E8, G8, KING_CASTLE));
        }
        if ((pos.castling & 8) && from == E8 &&
            pos.pieceOn(A8) == B_ROOK && pos.pieceOn(D8) == NO_PIECE &&
            pos.pieceOn(C8) == NO_PIECE && pos.pieceOn(B8) == NO_PIECE &&
            !pos.isSquareAttacked(E8, them) && !pos.isSquareAttacked(D8, them) &&
            !pos.isSquareAttacked(C8, them)) {
            ml.add(makeMove(E8, C8, QUEEN_CASTLE));
        }
    }
}

}  // namespace

void generateAll(const Position& pos, MoveList& ml) {
    ml.clear();
    generatePawnMoves<GEN_ALL>(pos, ml);
    generatePieceMoves<GEN_ALL>(pos, ml, KNIGHT);
    generatePieceMoves<GEN_ALL>(pos, ml, BISHOP);
    generatePieceMoves<GEN_ALL>(pos, ml, ROOK);
    generatePieceMoves<GEN_ALL>(pos, ml, QUEEN);
    generateKingMoves<GEN_ALL>(pos, ml);
}

void generateCaptures(const Position& pos, MoveList& ml) {
    ml.clear();
    generatePawnMoves<GEN_CAPTURES>(pos, ml);
    generatePieceMoves<GEN_CAPTURES>(pos, ml, KNIGHT);
    generatePieceMoves<GEN_CAPTURES>(pos, ml, BISHOP);
    generatePieceMoves<GEN_CAPTURES>(pos, ml, ROOK);
    generatePieceMoves<GEN_CAPTURES>(pos, ml, QUEEN);
    generateKingMoves<GEN_CAPTURES>(pos, ml);

    // Quiet queen promotions belong in tactical / capture stages.
    const Color us = Color(pos.side);
    const Bitboard pawns = pos.pieces(us, PAWN);
    const Bitboard empty = ~pos.occupied;
    if (us == WHITE) {
        Bitboard promo = (pawns << 8) & empty & BB::RANK_8;
        while (promo) {
            const Square to = popLsb(promo);
            addPawnPromotionQueen(ml, Square(to - 8), to, false);
        }
    } else {
        Bitboard promo = (pawns >> 8) & empty & BB::RANK_1;
        while (promo) {
            const Square to = popLsb(promo);
            addPawnPromotionQueen(ml, Square(to + 8), to, false);
        }
    }
}

void generateQuiets(const Position& pos, MoveList& ml) {
    ml.clear();
    generatePawnMoves<GEN_QUIETS>(pos, ml);
    generatePieceMoves<GEN_QUIETS>(pos, ml, KNIGHT);
    generatePieceMoves<GEN_QUIETS>(pos, ml, BISHOP);
    generatePieceMoves<GEN_QUIETS>(pos, ml, ROOK);
    generatePieceMoves<GEN_QUIETS>(pos, ml, QUEEN);
    generateKingMoves<GEN_QUIETS>(pos, ml);
}
