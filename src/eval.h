// Lixian 2.0 (离弦) - evaluation & dynamic attacking style ("难知如阴，侵略如火").
#pragma once

#include "position.h"

namespace Eval {
// 100 = neutral (pure strength), higher values amplify king-zone pressure,
// sound sacrificial initiative, and ruthless middlegame optimism. Default 140.
extern int aggression;

// Full hand-crafted fallback evaluator (used when NNUE is disabled/unloaded).
int evaluate(const Position& pos);

// Ultra-fast bitboard style & dynamic optimism layer applied on top of NNUE.
// Preserves full tactical soundness while rewarding deep king attacks, open-line
// initiative, and sound sacrifices when aggression > 100.
int applyStyle(const Position& pos, int rawNnue, Color rootColor, int rootMatDiff, int aggr);

// Fast check whether a quiet/forcing move puts pressure on or targets the enemy king ring.
bool isKingAttackMove(const Position& pos, Move m);

}  // namespace Eval
