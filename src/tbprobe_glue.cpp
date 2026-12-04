// Lixian (离弦) - fast bitboard bridge between Position and vendored Fathom prober.
#include "tbprobe_glue.h"

#include "third_party/fathom/tb_glue.h"
#include "third_party/fathom/tbprobe.h"

#include <mutex>

namespace TB {
namespace {

bool g_ready = false;
int g_largest = 0;
std::mutex rootProbeMutex;

inline bool eligible(const Position& pos) {
    if (pos.castling != 0) return false;
    const int count = popcount(pos.occupied);
    return count >= 3 && count <= g_largest;
}

}  // namespace

bool init(const std::string& path) {
    if (path.empty()) return false;
    TB_init(path.c_str());
    g_largest = int(TB_LARGEST);
    g_ready = g_largest > 0;
    return g_ready;
}

void shutdown() {
    if (g_ready) TB_free();
    g_ready = false;
    g_largest = 0;
}

bool ready() { return g_ready; }

bool probeWdl(const Position& pos, int& wdl) {
    if (!g_ready || pos.halfmove > 0 || !eligible(pos)) return false;
    return TB_probe_wdl_simple(pos.byColor[WHITE], pos.byColor[BLACK], pos.byType[KING],
                               pos.byType[QUEEN], pos.byType[ROOK], pos.byType[BISHOP],
                               pos.byType[KNIGHT], pos.byType[PAWN],
                               unsigned(pos.ep == NO_SQ ? 0 : pos.ep),
                               pos.side == WHITE, &wdl);
}

bool probeRoot(const Position& pos, Move& move, int& wdl) {
    if (!g_ready || !eligible(pos)) return false;

    std::lock_guard<std::mutex> lock(rootProbeMutex);
    unsigned result = 0;
    if (!TB_probe_root_simple(pos.byColor[WHITE], pos.byColor[BLACK], pos.byType[KING],
                              pos.byType[QUEEN], pos.byType[ROOK], pos.byType[BISHOP],
                              pos.byType[KNIGHT], pos.byType[PAWN], unsigned(pos.halfmove),
                              unsigned(pos.ep == NO_SQ ? 0 : pos.ep), pos.side == WHITE,
                              &result))
        return false;
    if (result == TB_RESULT_FAILED || result == TB_RESULT_CHECKMATE ||
        result == TB_RESULT_STALEMATE)
        return false;

    const unsigned from = TB_GET_FROM(result);
    const unsigned to = TB_GET_TO(result);
    const unsigned promo = TB_GET_PROMOTES(result);
    const unsigned tbWdl = TB_GET_WDL(result);

    wdl = int(tbWdl) - 2;

    const Move m = pos.uciToMove(squareToString(Square(from)) + squareToString(Square(to)) +
                                 (promo == TB_PROMOTES_QUEEN
                                      ? "q"
                                      : promo == TB_PROMOTES_ROOK
                                            ? "r"
                                            : promo == TB_PROMOTES_BISHOP
                                                  ? "b"
                                                  : promo == TB_PROMOTES_KNIGHT ? "n" : ""));
    if (m == MOVE_NONE) return false;
    move = m;
    return true;
}

}  // namespace TB
