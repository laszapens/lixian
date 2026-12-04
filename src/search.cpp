#include "search.h"

#include "eval.h"
#include "movegen.h"
#include "tbprobe_glue.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>

#if defined(__GNUC__) || defined(__clang__)
#define LX_PREFETCH(addr) __builtin_prefetch(addr)
#elif defined(_MSC_VER)
#include <xmmintrin.h>
#define LX_PREFETCH(addr) _mm_prefetch(reinterpret_cast<const char*>(addr), _MM_HINT_T0)
#else
#define LX_PREFETCH(addr) ((void)0)
#endif

namespace {

constexpr int MAX_SEARCH_DEPTH = MAX_PLY - 4;
constexpr int PIECE_VALUE[PT_NB] = {100, 320, 330, 500, 900, 20000};
constexpr int CORR_MASK = 16383;
constexpr int CORR_SCALE = 256;
constexpr int MAX_CORR = 1024;
constexpr int HIST_LIMIT = 16384;

int LMR_TABLE[64][64];

struct SearchTablesInit {
    SearchTablesInit() {
        for (int d = 0; d < 64; ++d) {
            for (int m = 0; m < 64; ++m) {
                if (d == 0 || m == 0)
                    LMR_TABLE[d][m] = 0;
                else
                    LMR_TABLE[d][m] = int(0.75 + std::log(double(d)) * std::log(double(m)) / 2.25);
            }
        }
    }
};
const SearchTablesInit g_searchTables;

inline int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

inline int scoreToTT(int score, int ply) {
    if (score > MATE_THRESHOLD) return score + ply;
    if (score < -MATE_THRESHOLD) return score - ply;
    return score;
}

inline int scoreFromTT(int score, int ply) {
    if (score > MATE_THRESHOLD) return score - ply;
    if (score < -MATE_THRESHOLD) return score + ply;
    return score;
}

inline int capturedValue(const Position& pos, Move m) {
    if (moveFlags(m) == EP_CAPTURE) return PIECE_VALUE[PAWN];
    if (isCapture(m)) return PIECE_VALUE[typeOf(pos.pieceOn(toSq(m)))];
    return 0;
}

inline PieceType capturedTypeOf(const Position& pos, Move m) {
    if (moveFlags(m) == EP_CAPTURE) return PAWN;
    if (isCapture(m)) return typeOf(pos.pieceOn(toSq(m)));
    return PAWN;
}

inline void updateGravity(int16_t& entry, int bonus) {
    const int clamped = clampInt(bonus, -HIST_LIMIT, HIST_LIMIT);
    int v = int(entry);
    v += clamped - (v * std::abs(clamped)) / HIST_LIMIT;
    entry = int16_t(clampInt(v, -HIST_LIMIT, HIST_LIMIT));
}

inline uint64_t packTTData(Move move, int score, int staticEval, int depth, int bound,
                           bool ttPV, uint8_t gen) {
    const uint64_t m = uint64_t(uint16_t(move & 0xFFFFu));
    const uint64_t sc = uint64_t(uint16_t(int16_t(score)));
    const uint64_t ev = uint64_t(uint16_t(int16_t(staticEval)));
    const uint64_t dp = uint64_t(uint8_t(int8_t(clampInt(depth, -120, 127))));
    const uint64_t fl = uint64_t((bound & 3) | ((ttPV ? 1 : 0) << 2) | ((gen & 31) << 3));
    return m | (sc << 16) | (ev << 32) | (dp << 48) | (fl << 56);
}

inline void unpackTTData(uint64_t d, Move& move, int& score, int& staticEval, int& depth,
                         int& bound, bool& ttPV, uint8_t& gen) {
    move = Move(d & 0xFFFFu);
    score = int(int16_t((d >> 16) & 0xFFFFu));
    staticEval = int(int16_t((d >> 32) & 0xFFFFu));
    depth = int(int8_t((d >> 48) & 0xFFu));
    const uint8_t fl = uint8_t((d >> 56) & 0xFFu);
    bound = fl & 3;
    ttPV = ((fl >> 2) & 1) != 0;
    gen = uint8_t((fl >> 3) & 31);
}

// Staged move picker: avoids full quiet movegen when TT move or winning capture cuts off!
class MovePicker {
public:
    enum Stage : int {
        STAGE_TT,
        STAGE_GEN_CAPTURES,
        STAGE_GOOD_CAPTURES,
        STAGE_KILLER_1,
        STAGE_KILLER_2,
        STAGE_COUNTER,
        STAGE_GEN_QUIETS,
        STAGE_QUIETS,
        STAGE_BAD_CAPTURES,
        STAGE_DONE
    };

    MovePicker(const Position& p, Move ttM, Move k1, Move k2, Move cm,
               const int16_t (*capH)[64][PT_NB], const int16_t (*mainH)[64][64],
               const int16_t (*pawnH)[64], const SearchStack* stack, bool qsearchOnly,
               bool checkMode)
        : pos(p),
          ttMove(ttM),
          killer1(k1),
          killer2(k2),
          counter(cm),
          capHist(capH),
          mainHist(mainH),
          pawnHist(pawnH),
          ss(stack),
          qsearch(qsearchOnly),
          inCheck(checkMode) {
        stage = STAGE_TT;
    }

    Move next(int& outScore) {
        outScore = 0;
        const Color us = Color(pos.side);

        while (true) {
            switch (stage) {
                case STAGE_TT:
                    stage = STAGE_GEN_CAPTURES;
                    if (ttMove != MOVE_NONE && pos.isPseudoLegal(ttMove)) {
                        if (!qsearch || inCheck || isCapture(ttMove) || isPromotion(ttMove)) {
                            outScore = 1 << 30;
                            return ttMove;
                        }
                    }
                    break;

                case STAGE_GEN_CAPTURES:
                    if (qsearch && inCheck) {
                        generateAll(pos, caps);
                        scoreAllCheckEvasions();
                    } else {
                        generateCaptures(pos, caps);
                        scoreCaptures();
                    }
                    capIdx = 0;
                    badCaps.clear();
                    stage = STAGE_GOOD_CAPTURES;
                    break;

                case STAGE_GOOD_CAPTURES:
                    while (capIdx < caps.size) {
                        caps.pickBest(capIdx);
                        const Move m = caps.moves[capIdx];
                        const int s = caps.scores[capIdx];
                        ++capIdx;
                        if (m == ttMove) continue;
                        if (qsearch && inCheck) {
                            outScore = s;
                            return m;
                        }
                        if (isPromotion(m) || pos.seeGE(m, -s / 128)) {
                            outScore = s;
                            return m;
                        }
                        if (!qsearch) badCaps.add(m, s);
                    }
                    if (qsearch) {
                        stage = STAGE_DONE;
                        return MOVE_NONE;
                    }
                    stage = STAGE_KILLER_1;
                    break;

                case STAGE_KILLER_1:
                    stage = STAGE_KILLER_2;
                    if (killer1 != MOVE_NONE && killer1 != ttMove &&
                        !isCapture(killer1) && !isPromotion(killer1) &&
                        pos.isPseudoLegal(killer1)) {
                        outScore = 1 << 25;
                        return killer1;
                    }
                    break;

                case STAGE_KILLER_2:
                    stage = STAGE_COUNTER;
                    if (killer2 != MOVE_NONE && killer2 != ttMove && killer2 != killer1 &&
                        !isCapture(killer2) && !isPromotion(killer2) &&
                        pos.isPseudoLegal(killer2)) {
                        outScore = 1 << 24;
                        return killer2;
                    }
                    break;

                case STAGE_COUNTER:
                    stage = STAGE_GEN_QUIETS;
                    if (counter != MOVE_NONE && counter != ttMove &&
                        counter != killer1 && counter != killer2 &&
                        !isCapture(counter) && !isPromotion(counter) &&
                        pos.isPseudoLegal(counter)) {
                        outScore = 1 << 23;
                        return counter;
                    }
                    break;

                case STAGE_GEN_QUIETS:
                    generateQuiets(pos, quiets);
                    scoreQuiets(us);
                    quietIdx = 0;
                    stage = STAGE_QUIETS;
                    break;

                case STAGE_QUIETS:
                    while (quietIdx < quiets.size) {
                        quiets.pickBest(quietIdx);
                        const Move m = quiets.moves[quietIdx];
                        const int s = quiets.scores[quietIdx];
                        ++quietIdx;
                        if (m == ttMove || m == killer1 || m == killer2 || m == counter) continue;
                        outScore = s;
                        return m;
                    }
                    badIdx = 0;
                    stage = STAGE_BAD_CAPTURES;
                    break;

                case STAGE_BAD_CAPTURES:
                    if (badIdx < badCaps.size) {
                        outScore = badCaps.scores[badIdx];
                        return badCaps.moves[badIdx++];
                    }
                    stage = STAGE_DONE;
                    return MOVE_NONE;

                case STAGE_DONE:
                default:
                    return MOVE_NONE;
            }
        }
    }

    int currentStage() const { return stage; }

private:
    void scoreCaptures() {
        for (int i = 0; i < caps.size; ++i) {
            const Move m = caps.moves[i];
            const Piece pc = pos.pieceOn(fromSq(m));
            const Square to = toSq(m);
            const PieceType victim = capturedTypeOf(pos, m);
            int s = 0;
            if (isCapture(m)) {
                s = PIECE_VALUE[victim] * 32 - PIECE_VALUE[typeOf(pc)] +
                    int(capHist[pc][to][victim]);
            }
            if (isPromotion(m)) s += PIECE_VALUE[promotionType(m)] * 32;
            caps.scores[i] = s;
        }
    }

    void scoreAllCheckEvasions() {
        const Color us = Color(pos.side);
        for (int i = 0; i < caps.size; ++i) {
            const Move m = caps.moves[i];
            if (isCapture(m)) {
                const PieceType victim = capturedTypeOf(pos, m);
                caps.scores[i] = (1 << 20) + PIECE_VALUE[victim] * 32 -
                                 PIECE_VALUE[typeOf(pos.pieceOn(fromSq(m)))];
            } else if (isPromotion(m)) {
                caps.scores[i] = (1 << 20) + PIECE_VALUE[promotionType(m)] * 32;
            } else {
                caps.scores[i] = int(mainHist[us][fromSq(m)][toSq(m)]);
            }
        }
    }

    void scoreQuiets(Color us) {
        const auto* ch1 = (ss - 1)->contHist;
        const auto* ch2 = (ss - 2)->contHist;
        const auto* ch4 = (ss - 4)->contHist;
        for (int i = 0; i < quiets.size; ++i) {
            const Move m = quiets.moves[i];
            const Square from = fromSq(m);
            const Square to = toSq(m);
            const Piece pc = pos.pieceOn(from);
            int s = int(mainHist[us][from][to]);
            if (pawnHist) s += int(pawnHist[pc][to]);
            if (ch1) s += int(ch1[pc][to]);
            if (ch2) s += int(ch2[pc][to]);
            if (ch4) s += int(ch4[pc][to]) / 2;
            quiets.scores[i] = s;
        }
    }

    const Position& pos;
    Move ttMove, killer1, killer2, counter;
    const int16_t (*capHist)[64][PT_NB];
    const int16_t (*mainHist)[64][64];
    const int16_t (*pawnHist)[64];
    const SearchStack* ss;
    bool qsearch;
    bool inCheck;
    int stage = STAGE_TT;
    MoveList caps;
    MoveList badCaps;
    MoveList quiets;
    int capIdx = 0;
    int badIdx = 0;
    int quietIdx = 0;
};

}  // namespace

// ---------------------------------------------------------------------------
// Shared Lockless 4-Way Transposition Table
// ---------------------------------------------------------------------------
TranspositionTable::TranspositionTable() { resize(16); }

TranspositionTable::~TranspositionTable() {
    if (clusters) {
        delete[] clusters;
        clusters = nullptr;
    }
}

void TranspositionTable::resize(int megabytes) {
    if (clusters) {
        delete[] clusters;
        clusters = nullptr;
    }
    const size_t bytes = size_t(std::max(1, megabytes)) * 1024ULL * 1024ULL;
    size_t count = bytes / sizeof(TTCluster);
    size_t power = 1;
    while (power * 2 <= count) power *= 2;
    if (power < 1024) power = 1024;
    clusters = new TTCluster[power];
    clusterCount = power;
    mask = power - 1;
    generation = 0;
}

void TranspositionTable::clear() {
    if (!clusters) return;
    for (size_t i = 0; i < clusterCount; ++i) {
        for (int j = 0; j < 4; ++j) {
            clusters[i].entries[j].keyXorData.store(0, std::memory_order_relaxed);
            clusters[i].entries[j].data.store(0, std::memory_order_relaxed);
        }
    }
    generation = 0;
}

void TranspositionTable::prefetch(uint64_t key) const {
    if (!clusters) return;
    LX_PREFETCH(&clusters[size_t(key) & mask]);
}

bool TranspositionTable::probe(uint64_t key, int ply, Move& move, int& score, int& staticEval,
                               int& depth, int& bound, bool& ttPV) const {
    move = MOVE_NONE;
    staticEval = VALUE_NONE;
    ttPV = false;
    if (!clusters) return false;

    const TTCluster& c = clusters[size_t(key) & mask];
    for (int i = 0; i < 4; ++i) {
        const uint64_t d = c.entries[i].data.load(std::memory_order_relaxed);
        const uint64_t k = c.entries[i].keyXorData.load(std::memory_order_relaxed) ^ d;
        if (k == key) {
            Move m;
            int sc, ev, dp, bnd;
            bool pv;
            uint8_t gen;
            unpackTTData(d, m, sc, ev, dp, bnd, pv, gen);
            if (bnd == BOUND_NONE) continue;
            move = m;
            score = scoreFromTT(sc, ply);
            staticEval = ev;
            depth = dp;
            bound = bnd;
            ttPV = pv;
            return true;
        }
    }
    return false;
}

void TranspositionTable::store(uint64_t key, int depth, int score, int staticEval, int bound,
                               Move move, int ply, bool ttPV) {
    if (!clusters) return;
    TTCluster& c = clusters[size_t(key) & mask];

    int victim = 0;
    int worstVal = 1 << 30;
    Move preservedMove = move;

    for (int i = 0; i < 4; ++i) {
        const uint64_t d = c.entries[i].data.load(std::memory_order_relaxed);
        const uint64_t k = c.entries[i].keyXorData.load(std::memory_order_relaxed) ^ d;

        Move oldMove;
        int oldScore, oldEval, oldDepth, oldBound;
        bool oldPV;
        uint8_t oldGen;
        unpackTTData(d, oldMove, oldScore, oldEval, oldDepth, oldBound, oldPV, oldGen);

        if (oldBound == BOUND_NONE) {
            victim = i;
            break;
        }
        if (k == key) {
            // Preserve previous best move if current store has no move (fail-low UPPER).
            if (preservedMove == MOVE_NONE) preservedMove = oldMove;
            // Do not overwrite a significantly deeper entry from the same generation
            // unless we have an EXACT bound.
            if (bound != EXACT && oldGen == generation && depth + 3 < oldDepth) {
                return;
            }
            victim = i;
            break;
        }
        const int age = int((generation - oldGen) & 31);
        const int val = oldDepth - 8 * age + (oldBound == EXACT ? 2 : 0);
        if (val < worstVal) {
            worstVal = val;
            victim = i;
        }
    }

    const int ttScore = scoreToTT(score, ply);
    const uint64_t newData =
        packTTData(preservedMove, ttScore, staticEval, depth, bound, ttPV, generation);
    c.entries[victim].data.store(newData, std::memory_order_relaxed);
    c.entries[victim].keyXorData.store(key ^ newData, std::memory_order_relaxed);
}

int TranspositionTable::hashfull() const {
    if (!clusters) return 0;
    const size_t sample = std::min<size_t>(250, clusterCount);
    int used = 0;
    for (size_t i = 0; i < sample; ++i) {
        for (int j = 0; j < 4; ++j) {
            const uint64_t d = clusters[i].entries[j].data.load(std::memory_order_relaxed);
            const uint8_t fl = uint8_t((d >> 56) & 0xFFu);
            if ((fl & 3) != BOUND_NONE && ((fl >> 3) & 31) == generation) ++used;
        }
    }
    return int(used * 1000 / (sample * 4));
}

// ---------------------------------------------------------------------------
// Search worker
// ---------------------------------------------------------------------------
Search::Search() {
    contHistory = std::make_unique<int16_t[][64][PIECE_NB][64]>(PIECE_NB);
    pawnHistory = std::make_unique<int16_t[][PIECE_NB][64]>(512);
    accStack.resize(MAX_PLY + 4);
    dirtyStack.resize(MAX_PLY + 4);
    newGame();
}

void Search::setHash(int megabytes) {
    if (!externalTT) ownedTT.resize(megabytes);
}

void Search::newGame() {
    if (!externalTT) ownedTT.clear();
    std::memset(mainHist, 0, sizeof(mainHist));
    std::memset(capHist, 0, sizeof(capHist));
    std::memset(counterMoves, 0, sizeof(counterMoves));
    std::memset(contHistory.get(), 0, sizeof(int16_t) * PIECE_NB * 64 * PIECE_NB * 64);
    std::memset(pawnHistory.get(), 0, sizeof(int16_t) * 512 * PIECE_NB * 64);
    std::memset(pawnCorr, 0, sizeof(pawnCorr));
    std::memset(nonPawnCorr, 0, sizeof(nonPawnCorr));
    std::memset(contCorr, 0, sizeof(contCorr));
    finny.clear();
}

int64_t Search::elapsedMs() const { return nowMs() - startMs; }

void Search::initTime(const SearchLimits& lim, Color side) {
    startMs = nowMs();
    softMs = hardMs = 0;
    if (lim.movetime > 0) {
        softMs = hardMs = std::max<int64_t>(1, int64_t(lim.movetime) * 95 / 100);
        return;
    }
    if (lim.infinite) return;
    const int64_t myTime = (side == WHITE ? lim.wtime : lim.btime);
    const int64_t inc = (side == WHITE ? lim.winc : lim.binc);
    if (myTime > 0) {
        const int moves = lim.movestogo > 0 ? std::min(lim.movestogo + 2, 40) : 28;
        const int64_t overhead = 20;
        const int64_t avail = std::max<int64_t>(1, myTime - overhead);
        const int64_t base = avail / moves + inc * 3 / 4;
        softMs = std::min<int64_t>(avail * 45 / 100, base * 7 / 10);
        hardMs = std::min<int64_t>(avail * 80 / 100, base * 3 + inc);
        softMs = std::max<int64_t>(softMs, 3);
        hardMs = std::max<int64_t>(hardMs, softMs + 3);
    } else if (lim.depth == 0 && lim.nodes == 0) {
        softMs = hardMs = 1000;
    }
}

void Search::checkLimits() {
    if (sharedStop && sharedStop->load(std::memory_order_relaxed))
        stop.store(true, std::memory_order_relaxed);
    if (stop.load(std::memory_order_relaxed)) return;
    if (limits.nodes && nodes >= limits.nodes) {
        stop.store(true, std::memory_order_relaxed);
        return;
    }
    if (hardMs > 0 && elapsedMs() >= hardMs) stop.store(true, std::memory_order_relaxed);
}

int Search::drawScore(const Position& pos, Color side) const {
    // Dynamic contempt: refuse sterile middlegame draws when aggressive, accept endgame draws.
    int effContempt = contempt;
    const int aggr = clampInt(Eval::aggression, 50, 250);
    if (aggr > 100) {
        const int phase = pos.gamePhase();
        // Up to ~12 cp contempt at Aggr=140 in full middlegame, 0 in endgames.
        effContempt += ((aggr - 100) * phase) / 80;
    }
    // Tiny node-parity noise breaks symmetric repetition blindness.
    const int noise = (nodes & 2) ? 1 : -1;
    const int base = (side == rootColor) ? -effContempt : effContempt;
    return base + noise;
}

void Search::printInfo(int depth, int score) {
    if (!verbose) return;
    const int elapsed = int(std::max<int64_t>(1, elapsedMs()));
    std::cout << "info depth " << depth << " seldepth " << seldepth;
    if (isMateScore(score)) {
        const int mate = score > 0 ? (MATE - score + 1) / 2 : -(MATE + score + 1) / 2;
        std::cout << " score mate " << mate;
    } else {
        std::cout << " score cp " << score;
    }
    std::cout << " nodes " << nodes << " nps " << (nodes * 1000ULL / uint64_t(elapsed))
              << " hashfull " << activeTT().hashfull() << " time " << elapsed << " pv";
    if (pvLength[0] > 0) {
        for (int i = 0; i < pvLength[0]; ++i) std::cout << ' ' << moveToString(pvTable[0][i]);
    } else if (!rootMoves.empty()) {
        std::cout << ' ' << moveToString(rootMoves[0].move);
    }
    std::cout << std::endl;
}

void Search::recordDirtyMove(const Position& pos, Move m, const Undo& u, Piece movedPiece,
                             int childPly) {
    NNUE::DirtyState& d = dirtyStack[childPly];
    d.move = m;
    d.moverColor = Color(pos.side ^ 1);
    d.movedPiece = movedPiece;
    d.capturedPiece = u.captured;
    d.capturedSq = u.capturedSq;
    d.oldKingSq[WHITE] = u.kingSq[WHITE];
    d.oldKingSq[BLACK] = u.kingSq[BLACK];
    d.newKingSq[WHITE] = pos.kingSquare(WHITE);
    d.newKingSq[BLACK] = pos.kingSquare(BLACK);
    d.computed[WHITE] = false;
    d.computed[BLACK] = false;
}

void Search::recordDirtyNull(int childPly) {
    NNUE::DirtyState& d = dirtyStack[childPly];
    d.move = MOVE_NONE;
    d.computed[WHITE] = false;
    d.computed[BLACK] = false;
}

void Search::ensureAccumulator(const Position& pos, int ply) {
    if (nnueWeight <= 0 || !NNUE::available()) return;

    for (int p = 0; p < 2; ++p) {
        const Color persp = Color(p);
        if (dirtyStack[ply].computed[p]) continue;

        // Walk back to nearest already-computed ancestor; if any step changed
        // this perspective's king bucket or horizontal mirror, refresh via Finny directly!
        int k = ply;
        bool needRefresh = false;
        while (k > 0 && !dirtyStack[k].computed[p]) {
            const NNUE::DirtyState& d = dirtyStack[k];
            if (d.move != MOVE_NONE) {
                const Square ok = d.oldKingSq[p];
                const Square nk = d.newKingSq[p];
                if (ok != nk && (NNUE::kingBucket(persp, ok) != NNUE::kingBucket(persp, nk) ||
                                 NNUE::shouldMirror(persp, ok) != NNUE::shouldMirror(persp, nk))) {
                    needRefresh = true;
                    break;
                }
            }
            --k;
        }

        if (needRefresh || !dirtyStack[k].computed[p]) {
            NNUE::refreshPerspectiveFinny(pos, persp, accStack[ply], finny);
            dirtyStack[ply].computed[p] = true;
        } else {
            // Pure delta chain: never touches `pos` because no bucket/mirror switch occurred.
            for (int j = k + 1; j <= ply; ++j) {
                const NNUE::DirtyState& d = dirtyStack[j];
                if (d.move == MOVE_NONE) {
                    std::memcpy(accStack[j].v[p], accStack[j - 1].v[p],
                                size_t(NNUE::HL) * sizeof(int16_t));
                } else {
                    NNUE::updatePerspective(pos, persp, accStack[j - 1], d, accStack[j], nullptr);
                }
                dirtyStack[j].computed[p] = true;
            }
        }
    }
}

int Search::evalRaw(const Position& pos, int ply) {
    int score = 0;
    if (nnueWeight <= 0 || !NNUE::available()) {
        score = Eval::evaluate(pos);
    } else {
        ensureAccumulator(pos, ply);
        const int rawNnue = (nnueWeight >= 100)
                                ? NNUE::evaluate(pos, accStack[ply])
                                : NNUE::evaluateBlended(pos, accStack[ply], nnueWeight);
        score = Eval::applyStyle(pos, rawNnue, rootColor, rootMatDiff, Eval::aggression);

        // Bare-king mop-up assist for sparse endgames (<=6 pieces): ensures instant
        // KQvK / KRvK / KBBvK checkmate conversion even without Syzygy tablebases.
        if (popcount(pos.occupied) <= 6) {
            const int matW = pos.simpleMaterial(WHITE);
            const int matB = pos.simpleMaterial(BLACK);
            const int diff = matW - matB;
            if (std::abs(diff) >= 450) {
                const Color strong = (diff > 0 ? WHITE : BLACK);
                const Color weak = Color(strong ^ 1);
                if (pos.nonPawnMaterial(weak) == 0 && pos.pieces(weak, PAWN) == 0) {
                    const Square wk = pos.kingSquare(weak);
                    const Square sk = pos.kingSquare(strong);
                    const int edge = std::max(std::abs(fileOf(wk) * 2 - 7),
                                              std::abs(rankOf(wk) * 2 - 7));
                    const int dist =
                        std::abs(fileOf(wk) - fileOf(sk)) + std::abs(rankOf(wk) - rankOf(sk));
                    const int mop = 250 + edge * 22 + (14 - dist) * 10;
                    score += (strong == Color(pos.side)) ? mop : -mop;
                }
            }
        }
    }

    // Smooth 50-move decay: prevents fortress/repetition blindness near halfmove 100.
    if (pos.halfmove > 14) {
        score = score * (200 - std::min(pos.halfmove, 100)) / 200;
    }
    return clampInt(score, -MATE_THRESHOLD + 1, MATE_THRESHOLD - 1);
}

int Search::applyCorrection(const Position& pos, int rawEval, const SearchStack* ss) const {
    const Color us = Color(pos.side);
    const int pCorr = int(pawnCorr[us][pos.pawnKey & CORR_MASK]);
    const int wCorr = int(nonPawnCorr[us][WHITE][pos.nonPawnKey[WHITE] & CORR_MASK]);
    const int bCorr = int(nonPawnCorr[us][BLACK][pos.nonPawnKey[BLACK] & CORR_MASK]);
    int cCorr = 0;
    if (ss && (ss - 1)->currentMove != MOVE_NONE && (ss - 1)->movedPiece != NO_PIECE) {
        cCorr = int(contCorr[us][(ss - 1)->movedPiece][toSq((ss - 1)->currentMove)]);
    }
    const int corr = (pCorr * 120 + wCorr * 65 + bCorr * 65 + cCorr * 80) / (CORR_SCALE * 100);
    return clampInt(rawEval + corr, -MATE_THRESHOLD + 1, MATE_THRESHOLD - 1);
}

void Search::updateCorrection(const Position& pos, const SearchStack* ss, int depth, int diff) {
    const Color us = Color(pos.side);
    const int weight = std::min(16, 1 + depth);
    const int scaledDiff = clampInt(diff * CORR_SCALE, -MAX_CORR * 4, MAX_CORR * 4);
    auto upd = [&](int16_t& slot) {
        const int next = (int(slot) * (CORR_SCALE - weight) + scaledDiff * weight) / CORR_SCALE;
        slot = int16_t(clampInt(next, -MAX_CORR * CORR_SCALE / 16, MAX_CORR * CORR_SCALE / 16));
    };
    upd(pawnCorr[us][pos.pawnKey & CORR_MASK]);
    upd(nonPawnCorr[us][WHITE][pos.nonPawnKey[WHITE] & CORR_MASK]);
    upd(nonPawnCorr[us][BLACK][pos.nonPawnKey[BLACK] & CORR_MASK]);
    if (ss && (ss - 1)->currentMove != MOVE_NONE && (ss - 1)->movedPiece != NO_PIECE) {
        upd(contCorr[us][(ss - 1)->movedPiece][toSq((ss - 1)->currentMove)]);
    }
}

int Search::getQuietScore(const Position& pos, Color us, Move m, Piece pc, const SearchStack* ss) const {
    const Square from = fromSq(m);
    const Square to = toSq(m);
    int s = int(mainHist[us][from][to]) + int(pawnHistory[pos.pawnKey & 511][pc][to]);
    if ((ss - 1)->contHist) s += int((ss - 1)->contHist[pc][to]);
    if ((ss - 2)->contHist) s += int((ss - 2)->contHist[pc][to]);
    if ((ss - 4)->contHist) s += int((ss - 4)->contHist[pc][to]) / 2;
    return s;
}

void Search::updateQuietHistory(const Position& pos, Color us, Move m, Piece pc,
                                const SearchStack* ss, int bonus) {
    const Square from = fromSq(m);
    const Square to = toSq(m);
    updateGravity(mainHist[us][from][to], bonus);
    updateGravity(pawnHistory[pos.pawnKey & 511][pc][to], bonus);
    if ((ss - 1)->contHist) updateGravity((ss - 1)->contHist[pc][to], bonus);
    if ((ss - 2)->contHist) updateGravity((ss - 2)->contHist[pc][to], bonus);
    if ((ss - 4)->contHist) updateGravity((ss - 4)->contHist[pc][to], bonus / 2);
}

void Search::updateCaptureHistory(Piece pc, Square to, PieceType cap, int bonus) {
    updateGravity(capHist[pc][to][cap], bonus);
}

void Search::updateQuietStats(const Position& pos, Color us, Move bestMove, Piece bestPc, int depth,
                              SearchStack* ss, const Move* quietsTried, const Piece* quietPieces,
                              int quietCount) {
    if (ss->killers[0] != bestMove) {
        ss->killers[1] = ss->killers[0];
        ss->killers[0] = bestMove;
    }
    if ((ss - 1)->currentMove != MOVE_NONE && (ss - 1)->movedPiece != NO_PIECE) {
        counterMoves[(ss - 1)->movedPiece][toSq((ss - 1)->currentMove)] = bestMove;
    }
    const int bonus = std::min(16 * depth * depth + 120 * depth, 2000);
    updateQuietHistory(pos, us, bestMove, bestPc, ss, bonus);
    // History malus: penalize quiet moves tried before the cutoff!
    const int malus = -bonus;
    for (int i = 0; i < quietCount; ++i) {
        if (quietsTried[i] != bestMove) {
            updateQuietHistory(pos, us, quietsTried[i], quietPieces[i], ss, malus);
        }
    }
}

void Search::updateCaptureStats(Move bestMove, Piece bestPc, PieceType bestCap, int depth,
                                const Move* capsTried, const Piece* capPieces,
                                const PieceType* capVictims, int capCount) {
    const int bonus = std::min(16 * depth * depth + 120 * depth, 2000);
    updateCaptureHistory(bestPc, toSq(bestMove), bestCap, bonus);
    const int malus = -bonus;
    for (int i = 0; i < capCount; ++i) {
        if (capsTried[i] != bestMove) {
            updateCaptureHistory(capPieces[i], toSq(capsTried[i]), capVictims[i], malus);
        }
    }
}

void Search::prepareRoot(Position& pos, Move ttMove) {
    rootMoves.clear();
    MoveList ml;
    generateAll(pos, ml);
    for (int i = 0; i < ml.size; ++i) {
        const Move m = ml.moves[i];
        if (!pos.moveIsLegal(m)) continue;
        int score = 0;
        if (m == ttMove)
            score = 1 << 29;
        else if (isCapture(m))
            score = (1 << 20) + capturedValue(pos, m) * 16 - PIECE_VALUE[typeOf(pos.pieceOn(fromSq(m)))];
        else if (isPromotion(m))
            score = (1 << 20) + PIECE_VALUE[promotionType(m)];
        rootMoves.push_back({m, score, 0});
    }
    std::stable_sort(rootMoves.begin(), rootMoves.end(),
                     [](const RootMove& a, const RootMove& b) { return a.score > b.score; });
    if (threadId > 0 && rootMoves.size() > 1) {
        const size_t shift = size_t(threadId) % std::min<size_t>(4, rootMoves.size());
        std::rotate(rootMoves.begin(), rootMoves.begin() + shift, rootMoves.end());
    }
}

// ---------------------------------------------------------------------------
// Quiescence search
// ---------------------------------------------------------------------------
int Search::quiescence(Position& pos, int alpha, int beta, SearchStack* ss) {
    const int ply = ss->ply;
    ++nodes;
    if ((nodes & 2047) == 0) checkLimits();
    if (stop.load(std::memory_order_relaxed)) return 0;
    seldepth = std::max(seldepth, ply);
    pvLength[ply] = ply;

    const Color us = Color(pos.side);
    const bool inCheck = pos.inCheck(us);
    ss->inCheck = inCheck;

    if (pos.isDraw(ply)) {
        if (!inCheck) return drawScore(pos, us);
        MoveList evasions;
        generateAll(pos, evasions);
        for (int i = 0; i < evasions.size; ++i)
            if (pos.moveIsLegal(evasions.moves[i])) return drawScore(pos, us);
        return matedIn(ply);
    }

    if (ply >= MAX_PLY - 2) {
        if (inCheck) {
            MoveList evasions;
            generateAll(pos, evasions);
            bool hasLegal = false;
            for (int i = 0; i < evasions.size; ++i) {
                if (pos.moveIsLegal(evasions.moves[i])) {
                    hasLegal = true;
                    break;
                }
            }
            if (!hasLegal) return matedIn(ply);
        }
        return applyCorrection(pos, evalRaw(pos, ply), ss);
    }

    const bool pvNode = (beta - alpha > 1);
    const int alphaOrig = alpha;

    Move ttMove = MOVE_NONE;
    int ttScore = 0, ttEval = VALUE_NONE, ttDepth = 0, ttBound = 0;
    bool ttPV = pvNode;
    const bool ttHit = activeTT().probe(pos.key, ply, ttMove, ttScore, ttEval, ttDepth, ttBound, ttPV);
    if (ttHit && !pvNode) {
        if (ttBound == TranspositionTable::EXACT ||
            (ttBound == TranspositionTable::LOWER && ttScore >= beta) ||
            (ttBound == TranspositionTable::UPPER && ttScore <= alpha))
            return ttScore;
    }

    int rawEval = VALUE_NONE;
    int standPat = -INF;
    int bestScore = -INF;
    if (!inCheck) {
        rawEval = (ttHit && ttEval != VALUE_NONE) ? ttEval : evalRaw(pos, ply);
        standPat = applyCorrection(pos, rawEval, ss);
        ss->staticEval = standPat;

        // Use TT score to tighten standPat safely (without violating standPat lower bound!).
        bestScore = standPat;
        if (ttHit && !isMateScore(ttScore)) {
            if ((ttBound == TranspositionTable::LOWER && ttScore > bestScore) ||
                (ttBound == TranspositionTable::UPPER && ttScore < bestScore) ||
                ttBound == TranspositionTable::EXACT) {
                bestScore = ttScore;
            }
        }
        if (bestScore >= beta) return bestScore;
        if (bestScore > alpha) alpha = bestScore;
    } else {
        ss->staticEval = VALUE_NONE;
    }

    MovePicker picker(pos, ttMove, MOVE_NONE, MOVE_NONE, MOVE_NONE,
                      capHist, mainHist, nullptr, ss, true, inCheck);
    int moveScore = 0;
    int legal = 0;
    Move bestMove = MOVE_NONE;
    Move m;

    while ((m = picker.next(moveScore)) != MOVE_NONE) {
        const bool promo = isPromotion(m);
        const Piece movedPc = pos.pieceOn(fromSq(m));

        // Delta pruning (only when not in check and not a promotion; also never prune if
        // the capture gives check — we check after makeMove if borderline, or use safe margin).
        const int capVal = capturedValue(pos, m);
        const bool deltaPruneCand = (!inCheck && !promo && standPat + capVal + 200 < alpha);

        Undo u;
        pos.makeMove(m, u);
        if (pos.inCheck(us)) {
            pos.unmakeMove(m, u);
            continue;
        }
        ++legal;

        if (deltaPruneCand && !pos.inCheck(Color(us ^ 1))) {
            pos.unmakeMove(m, u);
            continue;
        }

        activeTT().prefetch(pos.key);
        recordDirtyMove(pos, m, u, movedPc, ply + 1);

        ss->currentMove = m;
        ss->movedPiece = movedPc;
        ss->contHist = contHistory[movedPc][toSq(m)];

        const int score = -quiescence(pos, -beta, -alpha, ss + 1);
        pos.unmakeMove(m, u);
        if (stop.load(std::memory_order_relaxed)) return 0;

        if (score > bestScore) {
            bestScore = score;
            bestMove = m;
            if (score > alpha) {
                alpha = score;
                if (alpha >= beta) break;
            }
        }
    }

    if (inCheck && legal == 0) return matedIn(ply);

    const int bound = bestScore >= beta
                          ? TranspositionTable::LOWER
                          : (bestScore > alphaOrig ? TranspositionTable::EXACT
                                                   : TranspositionTable::UPPER);
    activeTT().store(pos.key, 0, bestScore, inCheck ? VALUE_NONE : rawEval, bound, bestMove, ply,
                     ttPV);
    return bestScore;
}

// ---------------------------------------------------------------------------
// Main PVS Negamax Search
// ---------------------------------------------------------------------------
int Search::negamax(Position& pos, int depth, int alpha, int beta, SearchStack* ss, bool cutNode) {
    const int ply = ss->ply;
    const bool pvNode = (beta - alpha > 1);
    const bool rootNode = (ply == 0);

    if (depth <= 0) return quiescence(pos, alpha, beta, ss);

    ++nodes;
    if ((nodes & 2047) == 0) checkLimits();
    if (stop.load(std::memory_order_relaxed)) return 0;
    seldepth = std::max(seldepth, ply);
    pvLength[ply] = ply;

    const Color us = Color(pos.side);
    const Color them = Color(us ^ 1);
    const bool inCheck = pos.inCheck(us);
    ss->inCheck = inCheck;

    if (!rootNode) {
        if (pos.isDraw(ply)) {
            if (!inCheck) return drawScore(pos, us);
            MoveList evasions;
            generateAll(pos, evasions);
            for (int i = 0; i < evasions.size; ++i)
                if (pos.moveIsLegal(evasions.moves[i])) return drawScore(pos, us);
            return matedIn(ply);
        }

        if (ply >= MAX_PLY - 2) {
            if (inCheck) {
                MoveList evasions;
                generateAll(pos, evasions);
                bool hasLegal = false;
                for (int i = 0; i < evasions.size; ++i) {
                    if (pos.moveIsLegal(evasions.moves[i])) {
                        hasLegal = true;
                        break;
                    }
                }
                if (!hasLegal) return matedIn(ply);
            }
            return applyCorrection(pos, evalRaw(pos, ply), ss);
        }

        // Mate distance pruning.
        alpha = std::max(alpha, matedIn(ply));
        beta = std::min(beta, mateIn(ply + 1));
        if (alpha >= beta) return alpha;

        // Syzygy WDL tablebase probe.
        if (TB::ready()) {
            int wdl = 0;
            if (TB::probeWdl(pos, wdl)) {
                return wdl == 2 ? (28000 - ply)
                                : (wdl == -2 ? (-28000 + ply) : drawScore(pos, us));
            }
        }
    }

    const Move excludedMove = ss->excludedMove;
    Move ttMove = MOVE_NONE;
    int ttScore = 0, ttEval = VALUE_NONE, ttDepth = -1, ttBound = 0;
    bool ttPV = pvNode;
    bool ttHit = false;

    if (excludedMove == MOVE_NONE) {
        ttHit = activeTT().probe(pos.key, ply, ttMove, ttScore, ttEval, ttDepth, ttBound, ttPV);
        if (ttHit && !pvNode && ttDepth >= depth && pos.halfmove < 90) {
            if (ttBound == TranspositionTable::EXACT ||
                (ttBound == TranspositionTable::LOWER && ttScore >= beta) ||
                (ttBound == TranspositionTable::UPPER && ttScore <= alpha))
                return ttScore;
        }
    }
    ttPV = ttPV || pvNode;

    // Static evaluation & improving flag.
    int rawEval = VALUE_NONE;
    int staticEval = VALUE_NONE;
    int eval = 0;
    if (inCheck) {
        ss->staticEval = VALUE_NONE;
    } else if (excludedMove != MOVE_NONE) {
        eval = staticEval = ss->staticEval;
    } else {
        rawEval = (ttHit && ttEval != VALUE_NONE) ? ttEval : evalRaw(pos, ply);
        staticEval = ss->staticEval = applyCorrection(pos, rawEval, ss);
        eval = staticEval;
        if (ttHit && !isMateScore(ttScore)) {
            if ((ttBound == TranspositionTable::LOWER && ttScore > eval) ||
                (ttBound == TranspositionTable::UPPER && ttScore < eval) ||
                ttBound == TranspositionTable::EXACT) {
                eval = ttScore;
            }
        }
    }

    const int prevEval = (ply >= 2 && (ss - 2)->staticEval != VALUE_NONE)
                             ? (ss - 2)->staticEval
                             : ((ply >= 4 && (ss - 4)->staticEval != VALUE_NONE)
                                    ? (ss - 4)->staticEval
                                    : VALUE_NONE);
    const bool improving = !inCheck && prevEval != VALUE_NONE && ss->staticEval > prevEval;

    // Clear child killers.
    (ss + 1)->killers[0] = (ss + 1)->killers[1] = MOVE_NONE;
    (ss + 1)->doubleExtensions = ss->doubleExtensions;

    // Pre-move pruning (only on non-PV, non-check, non-excluded nodes).
    if (!pvNode && !inCheck && excludedMove == MOVE_NONE) {
        // 1. Reverse Futility Pruning (RFP) — NNUE-calibrated with ttPV cushion.
        if (depth <= 8 && eval < MATE_THRESHOLD) {
            const int rfpMargin = 68 * depth - 55 * improving + 25 * ttPV;
            if (eval - rfpMargin >= beta) return eval;
        }

        // 2. Razoring.
        if (depth <= 3 && eval + 220 + 180 * depth <= alpha) {
            const int q = quiescence(pos, alpha, beta, ss);
            if (q <= alpha) return q;
        }

        // 3. Null Move Pruning (with safe mate clamping & proper nmpMinPly verification).
        if (depth >= 3 && eval >= beta && ply >= nmpMinPly && (ss - 1)->currentMove != MOVE_NONE &&
            pos.hasNonPawnMaterial(us)) {
            int r = 3 + depth / 3 + std::min(3, (eval - beta) / 180);
            r = std::min(r, depth - 1);

            Undo u;
            pos.makeNullMove(u);
            activeTT().prefetch(pos.key);
            recordDirtyNull(ply + 1);
            ss->currentMove = MOVE_NONE;
            ss->movedPiece = NO_PIECE;
            ss->contHist = nullptr;

            int score = -negamax(pos, depth - 1 - r, -beta, -beta + 1, ss + 1, !cutNode);
            pos.unmakeNullMove(u);
            if (stop.load(std::memory_order_relaxed)) return 0;

            if (score >= beta) {
                // Never return unproven mate scores from a null-move subtree.
                if (score >= MATE_THRESHOLD) score = beta;
                if (depth < 12 || pos.nonPawnMaterial(us) >= 3) return score;

                // Verification search at high depth / sparse material to guard against zugzwang.
                nmpMinPly = ply + 3 * (depth - r) / 4;
                const int verif = negamax(pos, depth - r, beta - 1, beta, ss, false);
                nmpMinPly = 0;
                if (verif >= beta) return score;
            }
        }

        // 4. ProbCut: shallow capture verification when even a steep capture beats beta + margin.
        if (depth >= 5 && !isMateScore(beta) &&
            (!ttHit || ttDepth < depth - 3 || ttScore >= beta + 180)) {
            const int pcBeta = std::min(MATE_THRESHOLD - 1, beta + 190);
            const int pcDepth = depth - 4;
            MoveList pcCaps;
            generateCaptures(pos, pcCaps);
            for (int i = 0; i < pcCaps.size; ++i) {
                const Move m = pcCaps.moves[i];
                if (!pos.seeGE(m, pcBeta - staticEval)) continue;
                const Piece movedPc = pos.pieceOn(fromSq(m));
                Undo u;
                pos.makeMove(m, u);
                if (pos.inCheck(us)) {
                    pos.unmakeMove(m, u);
                    continue;
                }
                activeTT().prefetch(pos.key);
                recordDirtyMove(pos, m, u, movedPc, ply + 1);
                ss->currentMove = m;
                ss->movedPiece = movedPc;
                ss->contHist = contHistory[movedPc][toSq(m)];

                int score = -quiescence(pos, -pcBeta, -pcBeta + 1, ss + 1);
                if (score >= pcBeta)
                    score = -negamax(pos, pcDepth, -pcBeta, -pcBeta + 1, ss + 1, !cutNode);
                pos.unmakeMove(m, u);
                if (stop.load(std::memory_order_relaxed)) return 0;

                if (score >= pcBeta) {
                    activeTT().store(pos.key, pcDepth + 1, score, rawEval,
                                     TranspositionTable::LOWER, m, ply, ttPV);
                    return score;
                }
            }
        }
    }

    // Internal Iterative Reduction (IIR) when no TT move is available at high depth.
    if (depth >= 4 && ttMove == MOVE_NONE && excludedMove == MOVE_NONE && (pvNode || cutNode)) {
        --depth;
    }

    const Move cm = ((ss - 1)->currentMove != MOVE_NONE && (ss - 1)->movedPiece != NO_PIECE)
                        ? counterMoves[(ss - 1)->movedPiece][toSq((ss - 1)->currentMove)]
                        : MOVE_NONE;
    const bool ttCapture = (ttMove != MOVE_NONE && (isCapture(ttMove) || isPromotion(ttMove)));

    MovePicker picker(pos, ttMove, ss->killers[0], ss->killers[1], cm,
                      capHist, mainHist, pawnHistory[pos.pawnKey & 511], ss, false, inCheck);

    Move quietsTried[64];
    Piece quietPieces[64];
    int quietCount = 0;

    Move capsTried[32];
    Piece capPieces[32];
    PieceType capVictims[32];
    int capCount = 0;

    const int alphaOrig = alpha;
    int bestScore = -INF;
    Move bestMove = MOVE_NONE;
    int legalMoves = 0;
    int searched = 0;
    int moveOrderScore = 0;
    Move m;

    while ((m = picker.next(moveOrderScore)) != MOVE_NONE) {
        if (m == excludedMove) continue;

        const bool capture = isCapture(m);
        const bool promo = isPromotion(m);
        const bool quiet = !capture && !promo;
        const bool isTTMove = (m == ttMove);
        const bool isKiller = (m == ss->killers[0] || m == ss->killers[1]);
        const Piece movedPc = pos.pieceOn(fromSq(m));
        const PieceType capVictim = capture ? capturedTypeOf(pos, m) : PAWN;
        const bool kingAttack = (Eval::aggression > 110 && Eval::isKingAttackMove(pos, m));

        // Pre-makeMove pruning (non-root, non-check, non-mate-loss, after at least 1 searched move).
        if (!rootNode && bestScore > -MATE_THRESHOLD && searched > 0 && !isTTMove) {
            if (quiet) {
                const int lmrDepth = std::max(0, depth - LMR_TABLE[std::min(depth, 63)][std::min(searched, 63)]);
                // Late Move Pruning (LMP).
                const int lmpLimit = (3 + depth * depth) / (2 - improving) + (ttPV ? depth : 0);
                if (!pvNode && !inCheck && !kingAttack && depth <= 5 && searched >= lmpLimit)
                    continue;
                // Futility pruning (skip when move is a killer or attacks enemy king ring!).
                if (!pvNode && !inCheck && !isKiller && !kingAttack && lmrDepth <= 5 &&
                    staticEval + 110 + 95 * lmrDepth + 30 * ttPV <= alpha)
                    continue;
                // History pruning at very shallow depths.
                if (!pvNode && !inCheck && !isKiller && !kingAttack && depth <= 3 &&
                    moveOrderScore < -2000 * depth)
                    continue;
                // Quiet SEE pruning.
                if (!inCheck && depth <= 6 && !pos.seeGE(m, -25 * depth * depth))
                    continue;
            } else if (!promo) {
                // Capture SEE pruning.
                if (!inCheck && depth <= 5 && !pos.seeGE(m, -85 * depth))
                    continue;
            }
        }

        // Singular Extensions (+ Multi-Cut + Negative Extensions) on TT move!
        int extension = 0;
        if (!rootNode && depth >= 7 && isTTMove && excludedMove == MOVE_NONE && ttHit &&
            ttDepth >= depth - 3 && ttBound != TranspositionTable::UPPER &&
            !isMateScore(ttScore)) {
            const int sBeta = std::max(-MATE_THRESHOLD + 1, ttScore - depth * 2);
            const int sDepth = (depth - 1) / 2;

            ss->excludedMove = m;
            const int sScore = negamax(pos, sDepth, sBeta - 1, sBeta, ss, cutNode);
            ss->excludedMove = MOVE_NONE;
            if (stop.load(std::memory_order_relaxed)) return 0;

            if (sScore < sBeta) {
                extension = 1;
                if (!pvNode && sScore < sBeta - 22 && ss->doubleExtensions <= 6) {
                    extension = 2;
                    ++(ss + 1)->doubleExtensions;
                }
            } else if (sBeta >= beta) {
                // Multi-Cut: another move besides ttMove already beats beta!
                return sBeta;
            } else if (ttScore >= beta) {
                extension = -1;
            }
        }

        Undo u;
        pos.makeMove(m, u);
        if (pos.inCheck(us)) {
            pos.unmakeMove(m, u);
            continue;
        }
        ++legalMoves;

        const bool givesCheck = pos.inCheck(them);
        if (givesCheck && extension == 0 && (pvNode || depth <= 8) && ply < 40) {
            extension = 1;
        }

        activeTT().prefetch(pos.key);
        recordDirtyMove(pos, m, u, movedPc, ply + 1);

        ++searched;
        const int newDepth = depth - 1 + extension;

        ss->currentMove = m;
        ss->movedPiece = movedPc;
        ss->contHist = contHistory[movedPc][toSq(m)];
        pvLength[ply + 1] = ply + 1;

        int score;
        if (searched == 1) {
            score = -negamax(pos, newDepth, -beta, -alpha, ss + 1, false);
        } else {
            // Modern Late Move Reductions (LMR) with king-attack anti-reduction!
            int r = 0;
            if (depth >= 3 && searched > 1 + (pvNode ? 1 : 0)) {
                r = LMR_TABLE[std::min(depth, 63)][std::min(searched, 63)];
                if (quiet) {
                    if (pvNode) --r;
                    if (ttPV) --r;
                    if (!improving) ++r;
                    if (cutNode) ++r;
                    if (ttCapture) ++r;
                    if (givesCheck) --r;
                    if (isKiller) --r;
                    // "难知如阴，侵略如火": keep king-attacking follow-ups deeper!
                    if (kingAttack) --r;
                    const int hScore = getQuietScore(pos, us, m, movedPc, ss);
                    r -= clampInt(hScore / 6000, -2, 2);
                } else {
                    // Mild LMR on late losing captures.
                    r = (r / 2) - (pvNode ? 1 : 0) - (givesCheck ? 1 : 0);
                    if (picker.currentStage() != MovePicker::STAGE_BAD_CAPTURES) r = 0;
                }
                r = clampInt(r, 0, std::max(0, newDepth - 1));
            }

            if (r > 0) {
                score = -negamax(pos, newDepth - r, -alpha - 1, -alpha, ss + 1, true);
                if (score > alpha) {
                    // Deeper / shallower research adjustment.
                    const bool doDeeper = (score > bestScore + 55 + 2 * newDepth);
                    const bool doShallower = (score < bestScore + newDepth);
                    const int researchDepth =
                        std::max(1, newDepth + int(doDeeper) - int(doShallower));
                    score = -negamax(pos, researchDepth, -alpha - 1, -alpha, ss + 1, !cutNode);
                }
            } else {
                score = -negamax(pos, newDepth, -alpha - 1, -alpha, ss + 1, !cutNode);
            }

            if (score > alpha && score < beta) {
                score = -negamax(pos, newDepth, -beta, -alpha, ss + 1, false);
            }
        }

        pos.unmakeMove(m, u);
        if (stop.load(std::memory_order_relaxed)) return 0;

        if (score > bestScore) {
            bestScore = score;
            bestMove = m;
            if (pvNode && score > alpha) {
                pvTable[ply][ply] = m;
                const int n = std::max(ply + 1, pvLength[ply + 1]);
                for (int j = ply + 1; j < n; ++j) pvTable[ply][j] = pvTable[ply + 1][j];
                pvLength[ply] = std::max(ply + 1, n);
            }
        }

        if (score > alpha) {
            alpha = score;
            if (alpha >= beta) {
                const int hDepth =
                    depth + (!inCheck && staticEval != VALUE_NONE && staticEval <= alphaOrig ? 1 : 0);
                if (quiet)
                    updateQuietStats(pos, us, m, movedPc, hDepth, ss, quietsTried, quietPieces,
                                     quietCount);
                else if (capture)
                    updateCaptureStats(m, movedPc, capVictim, hDepth, capsTried, capPieces,
                                       capVictims, capCount);
                break;
            }
        }

        if (quiet && quietCount < 64) {
            quietsTried[quietCount] = m;
            quietPieces[quietCount] = movedPc;
            ++quietCount;
        } else if (capture && capCount < 32) {
            capsTried[capCount] = m;
            capPieces[capCount] = movedPc;
            capVictims[capCount] = capVictim;
            ++capCount;
        }
    }

    if (legalMoves == 0) {
        if (excludedMove != MOVE_NONE) return alpha;
        return inCheck ? matedIn(ply) : drawScore(pos, us);
    }

    if (excludedMove == MOVE_NONE) {
        const int bound = bestScore >= beta
                              ? TranspositionTable::LOWER
                              : (bestScore > alphaOrig ? TranspositionTable::EXACT
                                                       : TranspositionTable::UPPER);
        activeTT().store(pos.key, depth, bestScore, inCheck ? VALUE_NONE : rawEval, bound,
                         bestMove, ply, ttPV);

        // Update Correction History on quiet/non-tactical resolved evaluations!
        if (!inCheck && (bestMove == MOVE_NONE || (!isCapture(bestMove) && !isPromotion(bestMove))) &&
            !isMateScore(bestScore) && staticEval != VALUE_NONE) {
            const bool validUpdate =
                !(bound == TranspositionTable::LOWER && bestScore <= staticEval) &&
                !(bound == TranspositionTable::UPPER && bestScore >= staticEval);
            if (validUpdate) {
                updateCorrection(pos, ss, depth, bestScore - staticEval);
            }
        }
    }

    return bestScore;
}

// ---------------------------------------------------------------------------
// Root search & Iterative Deepening with Exponential Aspiration Windows
// ---------------------------------------------------------------------------
int Search::searchRoot(Position& pos, int depth, int alpha, int beta, SearchStack* ss) {
    int bestScore = -INF;
    Move bestMove = MOVE_NONE;
    const Color us = Color(pos.side);
    const int alphaOrig = alpha;
    pvLength[0] = 0;

    ss->inCheck = pos.inCheck(us);
    const int rootRaw = ss->inCheck ? VALUE_NONE : evalRaw(pos, 0);
    ss->staticEval = ss->inCheck ? VALUE_NONE : applyCorrection(pos, rootRaw, ss);
    (ss + 1)->killers[0] = (ss + 1)->killers[1] = MOVE_NONE;
    (ss + 1)->doubleExtensions = 0;

    for (size_t i = 0; i < rootMoves.size(); ++i) {
        const Move m = rootMoves[i].move;
        const Piece movedPc = pos.pieceOn(fromSq(m));
        const uint64_t nodesBefore = nodes;

        Undo u;
        pos.makeMove(m, u);
        if (pos.inCheck(us)) {
            pos.unmakeMove(m, u);
            continue;
        }

        activeTT().prefetch(pos.key);
        recordDirtyMove(pos, m, u, movedPc, 1);

        ss->currentMove = m;
        ss->movedPiece = movedPc;
        ss->contHist = contHistory[movedPc][toSq(m)];
        pvLength[1] = 1;

        int score;
        if (i == 0) {
            score = -negamax(pos, depth - 1, -beta, -alpha, ss + 1, false);
        } else {
            // Mild root LMR on very late quiet root moves.
            int r = 0;
            if (depth >= 4 && i >= 4 && !isCapture(m) && !isPromotion(m) && !ss->inCheck &&
                !pos.inCheck(Color(us ^ 1)) && !Eval::isKingAttackMove(pos, m)) {
                r = 1;
            }
            score = -negamax(pos, depth - 1 - r, -alpha - 1, -alpha, ss + 1, true);
            if (r > 0 && score > alpha)
                score = -negamax(pos, depth - 1, -alpha - 1, -alpha, ss + 1, true);
            if (score > alpha)
                score = -negamax(pos, depth - 1, -beta, -alpha, ss + 1, false);
        }
        pos.unmakeMove(m, u);
        if (stop.load(std::memory_order_relaxed)) return bestScore;

        rootMoves[i].nodes += (nodes - nodesBefore);
        rootMoves[i].score = score;

        if (score > bestScore) {
            bestScore = score;
            bestMove = m;
            pvTable[0][0] = m;
            const int n = std::max(1, pvLength[1]);
            for (int j = 1; j < n; ++j) pvTable[0][j] = pvTable[1][j];
            pvLength[0] = std::max(1, n);
        }
        if (score > alpha) alpha = score;
        if (alpha >= beta) break;
    }

    if (bestMove != MOVE_NONE && !stop.load(std::memory_order_relaxed)) {
        const int bound = bestScore >= beta
                              ? TranspositionTable::LOWER
                              : (bestScore > alphaOrig ? TranspositionTable::EXACT
                                                       : TranspositionTable::UPPER);
        activeTT().store(pos.key, depth, bestScore, rootRaw, bound, bestMove, 0, true);
    }

    return bestMove == MOVE_NONE ? -INF : bestScore;
}

SearchResult Search::think(Position pos, const SearchLimits& lim) {
    limits = lim;
    stop.store(false, std::memory_order_relaxed);
    nodes = 0;
    seldepth = 0;
    nmpMinPly = 0;
    rootColor = Color(pos.side);
    rootMatDiff = pos.simpleMaterial(rootColor) - pos.simpleMaterial(Color(rootColor ^ 1));
    initTime(lim, rootColor);

    if (threadId == 0) activeTT().newSearch();

    // Gentle history aging across moves so prior knowledge persists without saturating.
    for (int c = 0; c < 2; ++c)
        for (int a = 0; a < 64; ++a)
            for (int b = 0; b < 64; ++b)
                mainHist[c][a][b] = int16_t(mainHist[c][a][b] / 2);

    if (nnueWeight > 0 && NNUE::available()) {
        NNUE::refreshPerspectiveFinny(pos, WHITE, accStack[0], finny);
        NNUE::refreshPerspectiveFinny(pos, BLACK, accStack[0], finny);
        dirtyStack[0].move = MOVE_NONE;
        dirtyStack[0].computed[WHITE] = true;
        dirtyStack[0].computed[BLACK] = true;
    }

    Move ttMove = MOVE_NONE;
    int ttScore = 0, ttEval = VALUE_NONE, ttDepth = 0, ttBound = 0;
    bool ttPV = false;
    activeTT().probe(pos.key, 0, ttMove, ttScore, ttEval, ttDepth, ttBound, ttPV);
    prepareRoot(pos, ttMove);

    // Authoritative Syzygy root probe.
    if (TB::ready()) {
        Move tbMove = MOVE_NONE;
        int tbWdl = 0;
        if (TB::probeRoot(pos, tbMove, tbWdl)) {
            SearchResult tb;
            tb.bestMove = tbMove;
            tb.score = tbWdl == 2 ? 28000 : (tbWdl == -2 ? -28000 : 0);
            tb.depth = 1;
            tb.nodes = 0;
            if (verbose) {
                std::cout << "info string tablebase wdl " << tbWdl << " move "
                          << moveToString(tbMove) << std::endl;
            }
            return tb;
        }
    }

    SearchResult result;
    if (rootMoves.empty()) {
        result.nodes = nodes;
        return result;
    }

    // Immediate return if only 1 legal move in game clock mode (after quick depth 1 eval).
    const bool singleLegal = (rootMoves.size() == 1 && !lim.infinite && lim.depth == 0 &&
                              lim.nodes == 0 && lim.movetime == 0);

    SearchStack stack[MAX_PLY + 8];
    for (int i = 0; i < MAX_PLY + 8; ++i) {
        stack[i] = SearchStack{};
        stack[i].ply = i - 4;
    }
    SearchStack* rootSS = stack + 4;

    Move bestMove = rootMoves[0].move;
    Move prevBestMove = MOVE_NONE;
    int bestScore = 0;
    int prevScore = 0;
    int completedDepth = 0;
    int bestMoveStability = 0;

    for (int depth = 1; depth <= MAX_SEARCH_DEPTH; ++depth) {
        if (limits.depth && depth > limits.depth) break;

        // Lazy SMP helper threads occasionally skip depths for search tree diversity.
        if (threadId > 0 && depth > 2 && ((depth + threadId) % 4 == 0) &&
            (!limits.depth || depth < limits.depth)) {
            continue;
        }

        int alpha = -INF, beta = INF;
        int delta = 18;
        if (depth >= 4 && !isMateScore(prevScore)) {
            alpha = std::max(-INF, prevScore - delta);
            beta = std::min(INF, prevScore + delta);
        }

        int score = 0;
        while (true) {
            score = searchRoot(pos, depth, alpha, beta, rootSS);
            if (stop.load(std::memory_order_relaxed)) break;
            if (score <= alpha) {
                beta = (alpha + beta) / 2;
                alpha = std::max(-INF, alpha - delta);
                delta += delta / 2 + 12;
                if (delta > 1500) alpha = -INF;
                continue;
            }
            if (score >= beta) {
                beta = std::min(INF, beta + delta);
                delta += delta / 2 + 12;
                if (delta > 1500) beta = INF;
                continue;
            }
            break;
        }
        if (stop.load(std::memory_order_relaxed)) break;

        // Keep bestMove first and order remaining root moves by nodes/score.
        if (pvLength[0] > 0) {
            const Move pvBest = pvTable[0][0];
            for (size_t i = 0; i < rootMoves.size(); ++i) {
                if (rootMoves[i].move == pvBest) {
                    if (i > 0) {
                        RootMove tmp = rootMoves[i];
                        for (size_t j = i; j > 0; --j) rootMoves[j] = rootMoves[j - 1];
                        rootMoves[0] = tmp;
                    }
                    break;
                }
            }
        }
        if (rootMoves.size() > 2) {
            std::stable_sort(rootMoves.begin() + 1, rootMoves.end(),
                             [](const RootMove& a, const RootMove& b) {
                                 if (a.score != b.score) return a.score > b.score;
                                 return a.nodes > b.nodes;
                             });
        }

        bestMove = rootMoves[0].move;
        const int scoreDrop = prevScore - score;
        bestScore = prevScore = score;
        completedDepth = depth;
        printInfo(depth, bestScore);

        if (bestMove == prevBestMove)
            ++bestMoveStability;
        else {
            bestMoveStability = 0;
            prevBestMove = bestMove;
        }

        if (singleLegal && depth >= 4) break;
        if (limits.depth && depth >= limits.depth) break;
        if (limits.nodes && nodes >= limits.nodes) break;

        // Dynamic soft time scaling (only in game clock mode, not fixed movetime).
        if (softMs > 0) {
            int64_t effSoft = softMs;
            if (limits.movetime == 0 && depth >= 6) {
                double factor = 1.0;
                // Node-fraction TM: spend less when bestMove dominates search nodes, more when contested!
                const double nodeFrac =
                    double(rootMoves[0].nodes) / double(std::max<uint64_t>(1, nodes));
                factor *= (1.50 - 0.90 * nodeFrac);
                if (bestMoveStability >= 5) factor *= 0.78;
                else if (bestMoveStability >= 3) factor *= 0.88;
                if (scoreDrop > 35) factor *= 1.40;
                else if (scoreDrop > 15) factor *= 1.15;
                if (bestMoveStability == 0) factor *= 1.20;
                factor = std::clamp(factor, 0.45, 2.20);
                effSoft = std::min(hardMs, int64_t(double(softMs) * factor));
            }
            if (elapsedMs() >= effSoft) break;
        }

        if (isMateScore(bestScore)) {
            const int matePlies = MATE - std::abs(bestScore);
            if (matePlies <= depth * 2 + 2 && depth >= 6) break;
        }
    }

    if (completedDepth == 0) {
        bestMove = rootMoves.empty() ? MOVE_NONE : rootMoves[0].move;
        bestScore = 0;
    }

    result.bestMove = bestMove;
    result.score = bestScore;
    result.depth = completedDepth;
    result.nodes = nodes;
    return result;
}
