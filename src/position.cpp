#include "position.h"

#include "movegen.h"

#include <cctype>
#include <cstring>
#include <iostream>
#include <sstream>

namespace Zobrist {
uint64_t psq[PIECE_NB][64];
uint64_t side;
uint64_t castling[16];
uint64_t epFile[8];

static uint64_t splitmix64(uint64_t& state) {
    uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

void init() {
    static bool initialized = false;
    if (initialized) return;
    initialized = true;
    uint64_t seed = 0x4C697869616E2026ULL;  // "Lixian &"
    for (int p = 0; p < PIECE_NB; ++p)
        for (int s = 0; s < 64; ++s) psq[p][s] = splitmix64(seed);
    side = splitmix64(seed);
    for (int i = 0; i < 16; ++i) castling[i] = splitmix64(seed);
    for (int i = 0; i < 8; ++i) epFile[i] = splitmix64(seed);
}
}  // namespace Zobrist

namespace {

constexpr Square E1 = 4, A1 = 0, H1 = 7;
constexpr Square E8 = 60, A8 = 56, H8 = 63;

constexpr int CASTLING_MASK[64] = {
    0xD, 0xF, 0xF, 0xF, 0xC, 0xF, 0xF, 0xE,
    0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF,
    0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF,
    0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF,
    0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF,
    0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF,
    0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF,
    0x7, 0xF, 0xF, 0xF, 0x3, 0xF, 0xF, 0xB
};

constexpr int SEE_VALUE[PT_NB] = {100, 320, 330, 500, 900, 20000};

inline int promoValue(PieceType pt) {
    switch (pt) {
        case KNIGHT: return 320;
        case BISHOP: return 330;
        case ROOK: return 500;
        case QUEEN: return 900;
        default: return 0;
    }
}

inline void xorPieceSubKeys(Piece p, Square s, uint64_t& pawnKey, uint64_t nonPawnKey[2]) {
    const uint64_t h = Zobrist::psq[p][s];
    if (typeOf(p) == PAWN)
        pawnKey ^= h;
    else
        nonPawnKey[colorOf(p)] ^= h;
}

}  // namespace

std::string squareToString(Square s) {
    if (!isValidSquare(s)) return "-";
    std::string out;
    out += char('a' + fileOf(s));
    out += char('1' + rankOf(s));
    return out;
}

Square parseSquare(const std::string& s) {
    if (s.size() < 2) return NO_SQ;
    const int f = std::tolower((unsigned char)s[0]) - 'a';
    const int r = s[1] - '1';
    if (f < 0 || f > 7 || r < 0 || r > 7) return NO_SQ;
    return makeSquare(f, r);
}

std::string moveToString(Move m) {
    std::string out = squareToString(fromSq(m)) + squareToString(toSq(m));
    if (isPromotion(m)) {
        const PieceType pt = promotionType(m);
        const char c = (pt == KNIGHT ? 'n' : pt == BISHOP ? 'b' : pt == ROOK ? 'r' : 'q');
        out += c;
    }
    return out;
}

Position::Position() { clear(); }

void Position::clear() {
    for (int i = 0; i < PT_NB; ++i) byType[i] = 0;
    for (int i = 0; i < COLOR_NB; ++i) byColor[i] = 0;
    occupied = 0;
    for (int s = 0; s < 64; ++s) board[s] = NO_PIECE;
    side = WHITE;
    castling = 0;
    ep = NO_SQ;
    halfmove = 0;
    fullmove = 1;
    key = 0;
    pawnKey = 0;
    nonPawnKey[WHITE] = nonPawnKey[BLACK] = 0;
    kingSq[WHITE] = kingSq[BLACK] = NO_SQ;
    historyPly = 0;
}

void Position::startpos() {
    setFen("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1");
}

uint64_t Position::computeKey() const {
    uint64_t k = 0;
    for (int s = 0; s < 64; ++s)
        if (board[s] != NO_PIECE) k ^= Zobrist::psq[board[s]][s];
    if (side == BLACK) k ^= Zobrist::side;
    k ^= Zobrist::castling[castling];
    if (ep != NO_SQ) k ^= Zobrist::epFile[fileOf(ep)];
    return k;
}

void Position::computeSubKeys() {
    pawnKey = 0;
    nonPawnKey[WHITE] = nonPawnKey[BLACK] = 0;
    for (int s = 0; s < 64; ++s) {
        if (board[s] != NO_PIECE)
            xorPieceSubKeys(board[s], Square(s), pawnKey, nonPawnKey);
    }
}

static PieceType pieceTypeFromChar(char c) {
    switch (std::tolower((unsigned char)c)) {
        case 'p': return PAWN;
        case 'n': return KNIGHT;
        case 'b': return BISHOP;
        case 'r': return ROOK;
        case 'q': return QUEEN;
        case 'k': return KING;
        default: return NO_PT;
    }
}

void Position::setFen(const std::string& fenText) {
    clear();
    std::istringstream ss(fenText);
    std::string boardPart, sidePart, castlePart, epPart;
    ss >> boardPart >> sidePart >> castlePart >> epPart;
    if (!ss) {
        if (fenText != "startpos" && !fenText.empty()) {
            setFen("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1");
        }
        return;
    }

    int rank = 7, file = 0;
    for (char c : boardPart) {
        if (c == '/') {
            --rank;
            file = 0;
        } else if (std::isdigit((unsigned char)c)) {
            file += c - '0';
        } else {
            const PieceType pt = pieceTypeFromChar(c);
            if (pt == NO_PT || rank < 0 || file > 7) continue;
            const Color col = std::isupper((unsigned char)c) ? WHITE : BLACK;
            const Square s = makeSquare(file, rank);
            addPiece(s, makePiece(col, pt));
            ++file;
        }
    }

    side = (sidePart.size() && (sidePart[0] == 'b' || sidePart[0] == 'B')) ? BLACK : WHITE;

    for (char c : castlePart) {
        switch (c) {
            case 'K': if (board[E1] == W_KING && board[H1] == W_ROOK) castling |= 1; break;
            case 'Q': if (board[E1] == W_KING && board[A1] == W_ROOK) castling |= 2; break;
            case 'k': if (board[E8] == B_KING && board[H8] == B_ROOK) castling |= 4; break;
            case 'q': if (board[E8] == B_KING && board[A8] == B_ROOK) castling |= 8; break;
            default: break;
        }
    }

    if (epPart != "-" && epPart.size() >= 2) ep = parseSquare(epPart);
    if (ep != NO_SQ) {
        const Color us = Color(side);
        const Color them = Color(us ^ 1);
        if (!(PawnAttacks[them][ep] & pieces(us, PAWN))) ep = NO_SQ;
    }

    if (!(ss >> halfmove)) halfmove = 0;
    if (!(ss >> fullmove)) fullmove = 1;
    if (fullmove < 1) fullmove = 1;
    if (halfmove < 0) halfmove = 0;

    key = computeKey();
    computeSubKeys();
    historyPly = 0;
    keyHistory[historyPly++] = key;
}

std::string Position::fen() const {
    std::string out;
    for (int r = 7; r >= 0; --r) {
        int empty = 0;
        for (int f = 0; f < 8; ++f) {
            const Piece p = board[makeSquare(f, r)];
            if (p == NO_PIECE) {
                ++empty;
                continue;
            }
            if (empty) {
                out += char('0' + empty);
                empty = 0;
            }
            const PieceType pt = typeOf(p);
            char c = (pt == PAWN ? 'p' : pt == KNIGHT ? 'n' : pt == BISHOP ? 'b'
                     : pt == ROOK ? 'r' : pt == QUEEN ? 'q' : 'k');
            if (colorOf(p) == WHITE) c = char(std::toupper((unsigned char)c));
            out += c;
        }
        if (empty) out += char('0' + empty);
        if (r) out += '/';
    }
    out += ' ';
    out += (side == WHITE ? 'w' : 'b');
    out += ' ';
    if (!castling) out += '-';
    else {
        if (castling & 1) out += 'K';
        if (castling & 2) out += 'Q';
        if (castling & 4) out += 'k';
        if (castling & 8) out += 'q';
    }
    out += ' ';
    out += (ep == NO_SQ ? "-" : squareToString(ep));
    out += ' ';
    out += std::to_string(halfmove);
    out += ' ';
    out += std::to_string(fullmove);
    return out;
}

bool Position::isValid() const {
    if (kingSq[WHITE] == NO_SQ || kingSq[BLACK] == NO_SQ) return false;
    if (popcount(byType[KING]) != 2) return false;
    if (byType[PAWN] & (BB::RANK_1 | BB::RANK_8)) return false;
    if (side != WHITE && side != BLACK) return false;
    return true;
}

void Position::addPiece(Square s, Piece p) {
    board[s] = p;
    const Bitboard b = squareBB(s);
    byType[typeOf(p)] |= b;
    byColor[colorOf(p)] |= b;
    occupied |= b;
    if (typeOf(p) == KING) kingSq[colorOf(p)] = s;
}

void Position::removePiece(Square s, Piece p) {
    const Bitboard b = squareBB(s);
    byType[typeOf(p)] &= ~b;
    byColor[colorOf(p)] &= ~b;
    occupied &= ~b;
    board[s] = NO_PIECE;
}

void Position::movePiece(Square from, Square to, Piece p) {
    const Bitboard mask = squareBB(from) | squareBB(to);
    byType[typeOf(p)] ^= mask;
    byColor[colorOf(p)] ^= mask;
    occupied ^= mask;
    board[from] = NO_PIECE;
    board[to] = p;
    if (typeOf(p) == KING) kingSq[colorOf(p)] = to;
}

bool Position::isSquareAttacked(Square sq, Color by) const {
    const Color other = Color(by ^ 1);
    if (PawnAttacks[other][sq] & pieces(by, PAWN)) return true;
    if (KnightAttacks[sq] & pieces(by, KNIGHT)) return true;
    if (KingAttacks[sq] & pieces(by, KING)) return true;
    const Bitboard bq = pieces(by, BISHOP) | pieces(by, QUEEN);
    if (bq && (bishopAttacks(sq, occupied) & bq)) return true;
    const Bitboard rq = pieces(by, ROOK) | pieces(by, QUEEN);
    if (rq && (rookAttacks(sq, occupied) & rq)) return true;
    return false;
}

Bitboard Position::attackersTo(Square sq, Bitboard occ) const {
    Bitboard att = 0;
    att |= PawnAttacks[BLACK][sq] & pieces(WHITE, PAWN);
    att |= PawnAttacks[WHITE][sq] & pieces(BLACK, PAWN);
    att |= KnightAttacks[sq] & byType[KNIGHT];
    att |= KingAttacks[sq] & byType[KING];
    att |= bishopAttacks(sq, occ) & (byType[BISHOP] | byType[QUEEN]);
    att |= rookAttacks(sq, occ) & (byType[ROOK] | byType[QUEEN]);
    return att;
}

Bitboard Position::pawnAttacks(Color c) const {
    const Bitboard p = pieces(c, PAWN);
    return (c == WHITE) ? (shiftNE(p) | shiftNW(p)) : (shiftSE(p) | shiftSW(p));
}

Bitboard Position::attackedSquares(Color c) const {
    Bitboard att = pawnAttacks(c);
    Bitboard b = pieces(c, KNIGHT);
    while (b) att |= KnightAttacks[popLsb(b)];
    b = pieces(c, BISHOP);
    while (b) att |= bishopAttacks(popLsb(b), occupied);
    b = pieces(c, ROOK);
    while (b) att |= rookAttacks(popLsb(b), occupied);
    b = pieces(c, QUEEN);
    while (b) att |= queenAttacks(popLsb(b), occupied);
    att |= KingAttacks[kingSq[c]];
    return att;
}

void Position::makeMove(Move m, Undo& u) {
    const Color us = Color(side);
    const Color them = Color(side ^ 1);
    const Square from = fromSq(m);
    const Square to = toSq(m);
    const int flags = moveFlags(m);
    const Piece pc = board[from];
    const PieceType pt = typeOf(pc);
    const bool promotion = flags >= PROMO_N;
    const bool capture = (flags == CAPTURE || flags == EP_CAPTURE || flags >= PROMO_CAP_N);

    u.key = key;
    u.pawnKey = pawnKey;
    u.nonPawnKey[WHITE] = nonPawnKey[WHITE];
    u.nonPawnKey[BLACK] = nonPawnKey[BLACK];
    u.castling = castling;
    u.ep = ep;
    u.halfmove = halfmove;
    u.captured = NO_PIECE;
    u.capturedSq = NO_SQ;
    u.kingSq[0] = kingSq[0];
    u.kingSq[1] = kingSq[1];

    if (ep != NO_SQ) key ^= Zobrist::epFile[fileOf(ep)];

    Square capSq = NO_SQ;
    if (flags == EP_CAPTURE) {
        capSq = Square(us == WHITE ? to - 8 : to + 8);
    } else if (capture) {
        capSq = to;
    }
    if (capSq != NO_SQ) {
        const Piece cap = board[capSq];
        u.captured = cap;
        u.capturedSq = capSq;
        key ^= Zobrist::psq[cap][capSq];
        xorPieceSubKeys(cap, capSq, pawnKey, nonPawnKey);
        if (typeOf(cap) == ROOK) castling &= CASTLING_MASK[capSq];
        removePiece(capSq, cap);
    }

    key ^= Zobrist::psq[pc][from];
    xorPieceSubKeys(pc, from, pawnKey, nonPawnKey);
    removePiece(from, pc);

    if (promotion) {
        const Piece promo = makePiece(us, promotionType(m));
        key ^= Zobrist::psq[promo][to];
        xorPieceSubKeys(promo, to, pawnKey, nonPawnKey);
        addPiece(to, promo);
    } else {
        key ^= Zobrist::psq[pc][to];
        xorPieceSubKeys(pc, to, pawnKey, nonPawnKey);
        addPiece(to, pc);
    }

    if (flags == KING_CASTLE) {
        const Square rf = (us == WHITE ? H1 : H8);
        const Square rt = (us == WHITE ? H1 - 2 : H8 - 2);
        const Piece rook = makePiece(us, ROOK);
        key ^= Zobrist::psq[rook][rf] ^ Zobrist::psq[rook][rt];
        xorPieceSubKeys(rook, rf, pawnKey, nonPawnKey);
        xorPieceSubKeys(rook, rt, pawnKey, nonPawnKey);
        movePiece(rf, rt, rook);
    } else if (flags == QUEEN_CASTLE) {
        const Square rf = (us == WHITE ? A1 : A8);
        const Square rt = (us == WHITE ? A1 + 3 : A8 + 3);
        const Piece rook = makePiece(us, ROOK);
        key ^= Zobrist::psq[rook][rf] ^ Zobrist::psq[rook][rt];
        xorPieceSubKeys(rook, rf, pawnKey, nonPawnKey);
        xorPieceSubKeys(rook, rt, pawnKey, nonPawnKey);
        movePiece(rf, rt, rook);
    }

    if (pt == KING) {
        kingSq[us] = to;
        castling &= CASTLING_MASK[from];
    } else if (pt == ROOK) {
        castling &= CASTLING_MASK[from];
    }

    ep = NO_SQ;
    if (flags == DOUBLE_PUSH) {
        const Square candidate = Square((from + to) / 2);
        if (PawnAttacks[us][candidate] & pieces(them, PAWN)) ep = candidate;
    }

    key ^= Zobrist::castling[u.castling] ^ Zobrist::castling[castling];
    if (ep != NO_SQ) key ^= Zobrist::epFile[fileOf(ep)];

    if (pt == PAWN || capture)
        halfmove = 0;
    else
        ++halfmove;
    if (us == BLACK) ++fullmove;

    side = them;
    key ^= Zobrist::side;

    if (historyPly < MAX_GAME_PLY)
        keyHistory[historyPly++] = key;
    else
        ++historyPly;
}

void Position::unmakeMove(Move m, const Undo& u) {
    side ^= 1;
    const Color us = Color(side);
    const Square from = fromSq(m);
    const Square to = toSq(m);
    const int flags = moveFlags(m);

    const Piece placed = board[to];
    const PieceType placedType = typeOf(placed);
    removePiece(to, placed);

    const Piece original = makePiece(us, (flags >= PROMO_N) ? PAWN : placedType);
    addPiece(from, original);

    if (flags == KING_CASTLE) {
        const Square rf = (us == WHITE ? H1 : H8);
        const Square rt = (us == WHITE ? H1 - 2 : H8 - 2);
        const Piece rook = makePiece(us, ROOK);
        movePiece(rt, rf, rook);
    } else if (flags == QUEEN_CASTLE) {
        const Square rf = (us == WHITE ? A1 : A8);
        const Square rt = (us == WHITE ? A1 + 3 : A8 + 3);
        const Piece rook = makePiece(us, ROOK);
        movePiece(rt, rf, rook);
    }

    if (u.captured != NO_PIECE) addPiece(u.capturedSq, u.captured);

    key = u.key;
    pawnKey = u.pawnKey;
    nonPawnKey[WHITE] = u.nonPawnKey[WHITE];
    nonPawnKey[BLACK] = u.nonPawnKey[BLACK];
    castling = u.castling;
    ep = u.ep;
    halfmove = u.halfmove;
    kingSq[0] = u.kingSq[0];
    kingSq[1] = u.kingSq[1];
    if (us == BLACK) --fullmove;

    if (historyPly > 0) --historyPly;
}

void Position::makeNullMove(Undo& u) {
    u.key = key;
    u.castling = castling;
    u.ep = ep;
    u.halfmove = halfmove;

    if (ep != NO_SQ) key ^= Zobrist::epFile[fileOf(ep)];
    ep = NO_SQ;
    halfmove = 0;  // Null-move subtrees must not claim rule-50/repetition draws.
    side ^= 1;
    key ^= Zobrist::side;
}

void Position::unmakeNullMove(const Undo& u) {
    side ^= 1;
    key = u.key;
    castling = u.castling;
    ep = u.ep;
    halfmove = u.halfmove;
}

bool Position::isPseudoLegal(Move m) const {
    if (m == MOVE_NONE) return false;
    const Square from = fromSq(m);
    const Square to = toSq(m);
    const int flags = moveFlags(m);
    const Color us = Color(side);
    const Color them = Color(side ^ 1);

    const Piece pc = board[from];
    if (pc == NO_PIECE || colorOf(pc) != us) return false;
    const PieceType pt = typeOf(pc);

    if (flags == KING_CASTLE) {
        if (pt != KING) return false;
        if (us == WHITE) {
            return (castling & 1) && from == E1 && to == 6 && board[H1] == W_ROOK &&
                   board[5] == NO_PIECE && board[6] == NO_PIECE &&
                   !isSquareAttacked(E1, them) && !isSquareAttacked(5, them) &&
                   !isSquareAttacked(6, them);
        } else {
            return (castling & 4) && from == E8 && to == 62 && board[H8] == B_ROOK &&
                   board[61] == NO_PIECE && board[62] == NO_PIECE &&
                   !isSquareAttacked(E8, them) && !isSquareAttacked(61, them) &&
                   !isSquareAttacked(62, them);
        }
    }
    if (flags == QUEEN_CASTLE) {
        if (pt != KING) return false;
        if (us == WHITE) {
            return (castling & 2) && from == E1 && to == 2 && board[A1] == W_ROOK &&
                   board[3] == NO_PIECE && board[2] == NO_PIECE && board[1] == NO_PIECE &&
                   !isSquareAttacked(E1, them) && !isSquareAttacked(3, them) &&
                   !isSquareAttacked(2, them);
        } else {
            return (castling & 8) && from == E8 && to == 58 && board[A8] == B_ROOK &&
                   board[59] == NO_PIECE && board[58] == NO_PIECE && board[57] == NO_PIECE &&
                   !isSquareAttacked(E8, them) && !isSquareAttacked(59, them) &&
                   !isSquareAttacked(58, them);
        }
    }

    const Piece dst = board[to];
    if (flags == EP_CAPTURE) {
        return pt == PAWN && to == ep && dst == NO_PIECE &&
               (PawnAttacks[us][from] & squareBB(to)) != 0;
    }

    const bool cap = (flags == CAPTURE || flags >= PROMO_CAP_N);
    if (cap) {
        if (dst == NO_PIECE || colorOf(dst) != them || typeOf(dst) == KING) return false;
    } else {
        if (dst != NO_PIECE) return false;
    }

    if (pt == PAWN) {
        const int rTo = rankOf(to);
        const bool promoRank = (us == WHITE ? rTo == 7 : rTo == 0);
        if (isPromotion(m) != promoRank) return false;
        if (flags == DOUBLE_PUSH) {
            const int delta = (us == WHITE ? 16 : -16);
            const int mid = (us == WHITE ? from + 8 : from - 8);
            const int startRank = (us == WHITE ? 1 : 6);
            return rankOf(from) == startRank && to == from + delta && board[mid] == NO_PIECE;
        }
        if (cap) {
            return (PawnAttacks[us][from] & squareBB(to)) != 0;
        }
        const int step = (us == WHITE ? 8 : -8);
        return to == from + step;
    }

    if (flags != QUIET && flags != CAPTURE) return false;
    switch (pt) {
        case KNIGHT: return (KnightAttacks[from] & squareBB(to)) != 0;
        case BISHOP: return (bishopAttacks(from, occupied) & squareBB(to)) != 0;
        case ROOK: return (rookAttacks(from, occupied) & squareBB(to)) != 0;
        case QUEEN: return (queenAttacks(from, occupied) & squareBB(to)) != 0;
        case KING: return (KingAttacks[from] & squareBB(to)) != 0;
        default: return false;
    }
}

bool Position::moveIsLegal(Move m) const {
    // Fast zero-allocation legality test on the bitboards.
    const Color us = Color(side);
    const Color them = Color(side ^ 1);
    const Square from = fromSq(m);
    const Square to = toSq(m);
    const int flags = moveFlags(m);

    if (flags == KING_CASTLE || flags == QUEEN_CASTLE) return true;

    Bitboard occ = occupied ^ squareBB(from);
    Bitboard enemyMask = byColor[them];
    Square capSq = NO_SQ;
    if (flags == EP_CAPTURE) {
        capSq = Square(us == WHITE ? to - 8 : to + 8);
        occ ^= squareBB(capSq);
        enemyMask ^= squareBB(capSq);
        occ |= squareBB(to);
    } else {
        if (board[to] != NO_PIECE) enemyMask ^= squareBB(to);
        occ |= squareBB(to);
    }

    const Square ks = (typeOf(board[from]) == KING) ? to : kingSq[us];
    if (PawnAttacks[us][ks] & (byType[PAWN] & enemyMask)) return false;
    if (KnightAttacks[ks] & (byType[KNIGHT] & enemyMask)) return false;
    if (KingAttacks[ks] & (byType[KING] & enemyMask)) return false;
    const Bitboard bq = (byType[BISHOP] | byType[QUEEN]) & enemyMask;
    if (bq && (bishopAttacks(ks, occ) & bq)) return false;
    const Bitboard rq = (byType[ROOK] | byType[QUEEN]) & enemyMask;
    if (rq && (rookAttacks(ks, occ) & rq)) return false;
    return true;
}

Move Position::uciToMove(const std::string& text) const {
    if (text.size() < 4) return MOVE_NONE;
    const Square from = parseSquare(text.substr(0, 2));
    const Square to = parseSquare(text.substr(2, 2));
    if (from == NO_SQ || to == NO_SQ) return MOVE_NONE;
    PieceType promo = NO_PT;
    if (text.size() >= 5) {
        switch (std::tolower((unsigned char)text[4])) {
            case 'n': promo = KNIGHT; break;
            case 'b': promo = BISHOP; break;
            case 'r': promo = ROOK; break;
            case 'q': promo = QUEEN; break;
            default: break;
        }
    }

    MoveList ml;
    generateAll(*this, ml);
    for (int i = 0; i < ml.size; ++i) {
        const Move m = ml.moves[i];
        if (fromSq(m) != from || toSq(m) != to) continue;
        if (promo != NO_PT && (!isPromotion(m) || promotionType(m) != promo)) continue;
        if (!moveIsLegal(m)) continue;
        return m;
    }
    return MOVE_NONE;
}

bool Position::isRepetition(int searchPly) const {
    const int current = std::min(historyPly, MAX_GAME_PLY) - 1;
    if (current < 2) return false;
    const int maxDist = std::min(halfmove, current);
    int seen = 0;
    for (int dist = 2; dist <= maxDist; dist += 2) {
        if (keyHistory[current - dist] == key) {
            if (dist < searchPly) return true;  // 2-fold strictly within search tree
            if (++seen >= 2) return true;        // 3-fold crossing game history
        }
    }
    return false;
}

bool Position::isRepetition() const {
    const int current = std::min(historyPly, MAX_GAME_PLY) - 1;
    if (current < 2) return false;
    const int maxDist = std::min(halfmove, current);
    for (int dist = 2; dist <= maxDist; dist += 2)
        if (keyHistory[current - dist] == key) return true;
    return false;
}

bool Position::isThreefold() const {
    const int current = std::min(historyPly, MAX_GAME_PLY) - 1;
    if (current < 4) return false;
    const int maxDist = std::min(halfmove, current);
    int seen = 0;
    for (int dist = 2; dist <= maxDist; dist += 2) {
        if (keyHistory[current - dist] == key && ++seen >= 2) return true;
    }
    return false;
}

bool Position::isDraw(int searchPly) const {
    if (halfmove >= 100) {
        if (!inCheck(Color(side))) return true;
        MoveList ml;
        generateAll(*this, ml);
        for (int i = 0; i < ml.size; ++i)
            if (moveIsLegal(ml.moves[i])) return true;
        return false;
    }
    if (halfmove >= 4 && isRepetition(searchPly)) return true;
    return isInsufficientMaterial();
}

bool Position::isDraw() const {
    if (halfmove >= 100) {
        if (!inCheck(Color(side))) return true;
        MoveList ml;
        generateAll(*this, ml);
        for (int i = 0; i < ml.size; ++i)
            if (moveIsLegal(ml.moves[i])) return true;
        return false;
    }
    if (halfmove >= 4 && isRepetition()) return true;
    return isInsufficientMaterial();
}

bool Position::isInsufficientMaterial() const {
    if (byType[PAWN] | byType[ROOK] | byType[QUEEN]) return false;
    const int minors = popcount(byType[KNIGHT] | byType[BISHOP]);
    if (minors <= 1) return true;
    if (byType[KNIGHT] == 0) {
        const Bitboard bishops = byType[BISHOP];
        if (!(bishops & BB::DARK_SQUARES)) return true;
        if (!(bishops & BB::LIGHT_SQUARES)) return true;
    }
    return false;
}

bool Position::hasNonPawnMaterial(Color c) const {
    return (byColor[c] & (byType[KNIGHT] | byType[BISHOP] | byType[ROOK] | byType[QUEEN])) != 0;
}

int Position::nonPawnMaterial(Color c) const {
    return popcount(byColor[c] & (byType[KNIGHT] | byType[BISHOP] |
                                 byType[ROOK] | byType[QUEEN]));
}

int Position::simpleMaterial(Color c) const {
    return 100 * popcount(pieces(c, PAWN)) +
           320 * popcount(pieces(c, KNIGHT)) +
           330 * popcount(pieces(c, BISHOP)) +
           500 * popcount(pieces(c, ROOK)) +
           900 * popcount(pieces(c, QUEEN));
}

int Position::gamePhase() const {
    const int p = 4 * popcount(byType[QUEEN]) + 2 * popcount(byType[ROOK]) +
                  popcount(byType[KNIGHT]) + popcount(byType[BISHOP]);
    return clampInt(p, 0, 24);
}

bool Position::seeGE(Move m, int threshold) const {
    if (isCastle(m)) return VALUE_DRAW >= threshold;

    const Square from = fromSq(m);
    const Square to = toSq(m);
    const bool promo = isPromotion(m);
    const PieceType movedType = promo ? promotionType(m) : typeOf(board[from]);

    int gain = 0;
    if (moveFlags(m) == EP_CAPTURE)
        gain = SEE_VALUE[PAWN];
    else if (isCapture(m))
        gain = SEE_VALUE[typeOf(board[to])];
    if (promo) gain += promoValue(movedType) - SEE_VALUE[PAWN];

    int swap = gain - threshold;
    if (swap < 0) return false;

    // Opponent may recapture the piece now standing on `to` (which is `movedType` after promotion!).
    swap = SEE_VALUE[movedType] - swap;
    if (swap <= 0) return true;

    Bitboard occ = occupied ^ squareBB(from) ^ squareBB(to);
    if (moveFlags(m) == EP_CAPTURE) {
        const Square capSq = Square(side == WHITE ? to - 8 : to + 8);
        occ ^= squareBB(capSq);
    }

    const Bitboard diagSliders = byType[BISHOP] | byType[QUEEN];
    const Bitboard orthSliders = byType[ROOK] | byType[QUEEN];

    Color stm = Color(side);
    Bitboard attackers = attackersTo(to, occ);
    int res = 1;

    while (true) {
        stm = Color(stm ^ 1);
        attackers &= occ;
        const Bitboard stmAttackers = attackers & byColor[stm];
        if (!stmAttackers) break;

        res ^= 1;
        Bitboard bb;
        if ((bb = stmAttackers & byType[PAWN])) {
            if ((swap = SEE_VALUE[PAWN] - swap) < res) break;
            occ ^= squareBB(lsb(bb));
            attackers |= bishopAttacks(to, occ) & diagSliders;
        } else if ((bb = stmAttackers & byType[KNIGHT])) {
            if ((swap = SEE_VALUE[KNIGHT] - swap) < res) break;
            occ ^= squareBB(lsb(bb));
            // Removing a knight can discover either diagonal or orthogonal X-rays.
            attackers |= (bishopAttacks(to, occ) & diagSliders) |
                         (rookAttacks(to, occ) & orthSliders);
        } else if ((bb = stmAttackers & byType[BISHOP])) {
            if ((swap = SEE_VALUE[BISHOP] - swap) < res) break;
            occ ^= squareBB(lsb(bb));
            attackers |= bishopAttacks(to, occ) & diagSliders;
        } else if ((bb = stmAttackers & byType[ROOK])) {
            if ((swap = SEE_VALUE[ROOK] - swap) < res) break;
            occ ^= squareBB(lsb(bb));
            attackers |= rookAttacks(to, occ) & orthSliders;
        } else if ((bb = stmAttackers & byType[QUEEN])) {
            if ((swap = SEE_VALUE[QUEEN] - swap) < res) break;
            occ ^= squareBB(lsb(bb));
            attackers |= (bishopAttacks(to, occ) & diagSliders) |
                         (rookAttacks(to, occ) & orthSliders);
        } else {
            return (attackers & ~byColor[stm]) ? (res ^ 1) : res;
        }
    }
    return bool(res);
}

void Position::print(std::ostream& os) const {
    os << "\n +---+---+---+---+---+---+---+---+\n";
    for (int r = 7; r >= 0; --r) {
        for (int f = 0; f < 8; ++f) {
            const Piece p = board[makeSquare(f, r)];
            char c = '.';
            if (p != NO_PIECE) {
                const PieceType pt = typeOf(p);
                c = (pt == PAWN ? 'p' : pt == KNIGHT ? 'n' : pt == BISHOP ? 'b'
                     : pt == ROOK ? 'r' : pt == QUEEN ? 'q' : 'k');
                if (colorOf(p) == WHITE) c = char(std::toupper((unsigned char)c));
            }
            os << " | " << c;
        }
        os << " | " << (r + 1) << "\n +---+---+---+---+---+---+---+---+\n";
    }
    os << "   a   b   c   d   e   f   g   h\n";
    os << "Fen: " << fen() << "\nKey: " << std::hex << key << std::dec << "\n";
}
