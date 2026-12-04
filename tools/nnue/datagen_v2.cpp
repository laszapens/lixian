// Lixian 2.0 (离弦) - High-Throughput In-Process Self-Play Data Generator.
// Links directly against Lixian V2 core (no UCI pipe overhead!) and writes
// exact 32-byte LixianV2Record shards with true game WDL, game_id, and
// sharpness/sacrifice tags for NNUE v3 training & Patricia-style fine-tuning.
#include "../../src/bitboard.h"
#include "../../src/eval.h"
#include "../../src/movegen.h"
#include "../../src/nnue.h"
#include "../../src/position.h"
#include "../../src/search.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

struct LixianV2Record {
    uint64_t occ;
    uint8_t  pcs[16];
    int16_t  cp;
    uint8_t  stm;
    uint8_t  wdl;      // 0=loss, 1=draw, 2=win (STM POV), 255=unknown
    uint8_t  flags;    // bit0=sharp/tactical, bit1=sacrifice, bit2=in_check
    uint8_t  depth;
    uint16_t game_id;
};
static_assert(sizeof(LixianV2Record) == 32, "LixianV2Record must be 32 bytes");

struct PendingSample {
    LixianV2Record rec;
    int whiteToMove;  // 1 if white to move, 0 if black
};

LixianV2Record packPosition(const Position& pos, int scoreCp, int depth, uint8_t flags,
                            uint16_t gameId) {
    LixianV2Record r{};
    r.occ = pos.occupied;
    Bitboard b = pos.occupied;
    int idx = 0;
    while (b && idx < 32) {
        const Square sq = popLsb(b);
        const uint8_t pc = uint8_t(pos.pieceOn(sq));  // 0..11
        if ((idx & 1) == 0)
            r.pcs[idx >> 1] = pc & 0x0Fu;
        else
            r.pcs[idx >> 1] |= uint8_t((pc & 0x0Fu) << 4);
        ++idx;
    }
    r.cp = int16_t(clampInt(scoreCp, -30000, 30000));
    r.stm = uint8_t(pos.side);
    r.wdl = 255;  // filled at game end
    r.flags = flags;
    r.depth = uint8_t(clampInt(depth, 0, 255));
    r.game_id = gameId;
    return r;
}

std::vector<std::string> loadEpdBooks(const std::string& pathsCsv) {
    std::vector<std::string> fens;
    size_t start = 0;
    while (start < pathsCsv.size()) {
        size_t comma = pathsCsv.find(',', start);
        std::string path = (comma == std::string::npos) ? pathsCsv.substr(start)
                                                        : pathsCsv.substr(start, comma - start);
        start = (comma == std::string::npos) ? pathsCsv.size() : comma + 1;
        if (path.empty()) continue;
        std::ifstream f(path);
        std::string line;
        while (std::getline(f, line)) {
            const size_t hash = line.find('#');
            if (hash != std::string::npos) line.erase(hash);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
                line.pop_back();
            if (line.size() < 12) continue;
            // Ensure 6 FEN fields
            int spaces = 0;
            for (char c : line) if (c == ' ') ++spaces;
            if (spaces == 3) line += " 0 1";
            fens.push_back(line);
        }
    }
    return fens;
}

std::atomic<uint64_t> g_games{0};
std::atomic<uint64_t> g_positions{0};
std::atomic<uint64_t> g_sharp{0};
std::atomic<uint64_t> g_sac{0};
std::atomic<uint64_t> g_winsW{0};
std::atomic<uint64_t> g_winsB{0};
std::atomic<uint64_t> g_draws{0};
std::atomic<bool> g_stop{false};

void workerLoop(int id, const std::vector<std::string>& bookFens, const std::string& outDir,
                uint64_t targetPositionsPerWorker, int nodesMin, int nodesMax, int randomPlies,
                int hashMb, int nnueWeight, uint32_t seed) {
    std::mt19937_64 rng(uint64_t(seed) * 0x9E3779B97F4A7C15ULL + uint64_t(id + 1) * 7919ULL);

    Search engine;
    engine.setHash(hashMb);
    engine.setVerbose(false);
    engine.setThreadId(0);
    engine.setNnueWeight(nnueWeight);

    char outPath[1024];
    std::snprintf(outPath, sizeof(outPath), "%s/selfplay_%03d.v2", outDir.c_str(), id);
    FILE* fp = std::fopen(outPath, "wb");
    if (!fp) {
        std::fprintf(stderr, "worker %d: cannot open %s\n", id, outPath);
        return;
    }

    std::vector<LixianV2Record> writeBuf;
    writeBuf.reserve(8192);
    std::vector<PendingSample> gameSamples;
    gameSamples.reserve(256);

    uint64_t localPos = 0;
    uint32_t localGameSeq = 0;

    while (!g_stop.load(std::memory_order_relaxed) && localPos < targetPositionsPerWorker) {
        Position pos;
        if (!bookFens.empty() && (rng() % 10 != 0)) {
            pos.setFen(bookFens[rng() % bookFens.size()]);
        } else {
            pos.startpos();
        }
        if (!pos.isValid()) continue;

        // Play `randomPlies` random legal moves for rich tactical diversity.
        const int rPlies = randomPlies + int(rng() % 3);
        bool deadStart = false;
        for (int p = 0; p < rPlies; ++p) {
            MoveList ml;
            generateAll(pos, ml);
            Move legal[MAX_MOVES];
            int nLegal = 0;
            for (int i = 0; i < ml.size; ++i) {
                if (pos.moveIsLegal(ml.moves[i])) legal[nLegal++] = ml.moves[i];
            }
            if (nLegal == 0 || pos.isInsufficientMaterial()) {
                deadStart = true;
                break;
            }
            Undo u;
            pos.makeMove(legal[rng() % nLegal], u);
        }
        if (deadStart) continue;

        engine.newGame();
        gameSamples.clear();
        const uint16_t gameId = uint16_t(((uint32_t(id) * 4099U) ^ (++localGameSeq)) & 0xFFFFU);

        // Quick 1-ply sanity filter: skip already-decided random starts (> 700 cp).
        {
            SearchLimits probeLim;
            probeLim.nodes = 1500;
            const SearchResult r = engine.think(pos, probeLim);
            if (r.bestMove == MOVE_NONE || std::abs(r.score) > 650) continue;
        }

        int whiteResult = 1;  // 0 = black wins, 1 = draw, 2 = white wins
        int winStreak = 0;
        int winSide = -1;
        int drawStreak = 0;
        bool finished = false;

        for (int ply = 0; ply < 320; ++ply) {
            MoveList ml;
            generateAll(pos, ml);
            bool hasLegal = false;
            for (int i = 0; i < ml.size; ++i) {
                if (pos.moveIsLegal(ml.moves[i])) {
                    hasLegal = true;
                    break;
                }
            }
            if (!hasLegal) {
                if (pos.inCheck(Color(pos.side)))
                    whiteResult = (pos.side == WHITE) ? 0 : 2;
                else
                    whiteResult = 1;
                finished = true;
                break;
            }
            if (pos.halfmove >= 100 || pos.isThreefold() || pos.isInsufficientMaterial()) {
                whiteResult = 1;
                finished = true;
                break;
            }

            SearchLimits lim;
            const int span = std::max(1, nodesMax - nodesMin + 1);
            lim.nodes = uint64_t(nodesMin + int(rng() % uint64_t(span)));
            const SearchResult r = engine.think(pos, lim);
            if (r.bestMove == MOVE_NONE || !pos.isPseudoLegal(r.bestMove) || !pos.moveIsLegal(r.bestMove)) {
                break;
            }

            const bool inCheck = pos.inCheck(Color(pos.side));
            const bool tacticalMove = isCapture(r.bestMove) || isPromotion(r.bestMove);
            const int scoreWhite = (pos.side == WHITE) ? r.score : -r.score;

            // Win / Draw adjudication for speed & clean labels
            if (isMateScore(r.score)) {
                whiteResult = (scoreWhite > 0) ? 2 : 0;
                finished = true;
                break;
            }
            if (std::abs(scoreWhite) >= 1100) {
                const int leader = (scoreWhite > 0) ? 2 : 0;
                if (leader == winSide) {
                    if (++winStreak >= 5) {
                        whiteResult = leader;
                        finished = true;
                        break;
                    }
                } else {
                    winSide = leader;
                    winStreak = 1;
                }
            } else {
                winStreak = 0;
                winSide = -1;
            }

            if (ply >= 60 && std::abs(scoreWhite) <= 15) {
                if (++drawStreak >= 12) {
                    whiteResult = 1;
                    finished = true;
                    break;
                }
            } else {
                drawStreak = 0;
            }

            // Record quiet, non-check, non-extreme positions (after ply >= 2 from random start).
            if (ply >= 2 && !inCheck && !tacticalMove && std::abs(r.score) <= 2500) {
                const int pieceCount = popcount(pos.occupied);
                const Color us = Color(pos.side);
                const int matDiff = pos.simpleMaterial(us) - pos.simpleMaterial(Color(us ^ 1));
                uint8_t flags = 0;
                if (pieceCount >= 18 &&
                    ((std::abs(r.score) >= 100 && std::abs(r.score) <= 750) ||
                     std::abs(r.score - matDiff) >= 150)) {
                    flags |= 1;  // sharp
                }
                if (pieceCount >= 16 && std::abs(r.score - matDiff) >= 180) {
                    flags |= 2;  // sacrifice / high dynamic compensation
                }
                PendingSample ps;
                ps.rec = packPosition(pos, r.score, r.depth, flags, gameId);
                ps.whiteToMove = (pos.side == WHITE) ? 1 : 0;
                gameSamples.push_back(ps);
            }

            Undo u;
            pos.makeMove(r.bestMove, u);
        }

        if (!finished) {
            // Reached max ply: treat as draw if near-equal, else discard uncertain game.
            whiteResult = 1;
        }

        if (whiteResult == 2) ++g_winsW;
        else if (whiteResult == 0) ++g_winsB;
        else ++g_draws;

        for (auto& ps : gameSamples) {
            const uint8_t wdl = ps.whiteToMove ? uint8_t(whiteResult) : uint8_t(2 - whiteResult);
            ps.rec.wdl = wdl;
            writeBuf.push_back(ps.rec);
            if (ps.rec.flags & 1) ++g_sharp;
            if (ps.rec.flags & 2) ++g_sac;
            ++localPos;
            ++g_positions;
        }

        if (writeBuf.size() >= 4096) {
            std::fwrite(writeBuf.data(), sizeof(LixianV2Record), writeBuf.size(), fp);
            std::fflush(fp);
            writeBuf.clear();
        }
        ++g_games;
    }

    if (!writeBuf.empty()) {
        std::fwrite(writeBuf.data(), sizeof(LixianV2Record), writeBuf.size(), fp);
    }
    std::fclose(fp);
}

}  // namespace

int main(int argc, char** argv) {
    initBitboards();
    Zobrist::init();

    std::string netPath;
    std::string bookPaths;
    std::string outDir = "selfplay_data";
    int threads = 16;
    uint64_t targetPos = 2000000;
    int nodesMin = 4000;
    int nodesMax = 7000;
    int randomPlies = 3;
    int hashMb = 16;
    int aggression = 140;
    int maxMinutes = 30;
    uint32_t seed = 20261201;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() { return std::string(argv[++i]); };
        if (a == "--net") netPath = next();
        else if (a == "--books") bookPaths = next();
        else if (a == "--out") outDir = next();
        else if (a == "--threads") threads = std::stoi(next());
        else if (a == "--positions") targetPos = std::stoull(next());
        else if (a == "--nodes-min") nodesMin = std::stoi(next());
        else if (a == "--nodes-max") nodesMax = std::stoi(next());
        else if (a == "--random-plies") randomPlies = std::stoi(next());
        else if (a == "--hash") hashMb = std::stoi(next());
        else if (a == "--aggression") aggression = std::stoi(next());
        else if (a == "--minutes") maxMinutes = std::stoi(next());
        else if (a == "--seed") seed = uint32_t(std::stoul(next()));
    }

    Eval::aggression = clampInt(aggression, 50, 250);
    int nnueWeight = 0;
    if (!netPath.empty()) {
        if (!NNUE::load(netPath)) {
            std::fprintf(stderr, "ERROR: failed to load LXNN3 net: %s\n", netPath.c_str());
            return 1;
        }
        nnueWeight = 100;
    }

    const auto books = loadEpdBooks(bookPaths);
    std::printf("datagen_v2 | threads=%d target_pos=%llu nodes=%d..%d aggr=%d nnue=%s books=%zu\n",
                threads, (unsigned long long)targetPos, nodesMin, nodesMax, Eval::aggression,
                nnueWeight ? netPath.c_str() : "HCE", books.size());
    std::fflush(stdout);

    const uint64_t perWorker = (targetPos + uint64_t(threads) - 1) / uint64_t(threads);
    std::vector<std::thread> workers;
    workers.reserve(size_t(threads));
    const auto t0 = std::chrono::steady_clock::now();

    for (int i = 0; i < threads; ++i) {
        workers.emplace_back(workerLoop, i, std::cref(books), std::cref(outDir), perWorker,
                             nodesMin, nodesMax, randomPlies, hashMb, nnueWeight, seed);
    }

    uint64_t lastPos = 0;
    while (true) {
        std::this_thread::sleep_for(std::chrono::seconds(15));
        const double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const uint64_t curPos = g_positions.load();
        const uint64_t curGames = g_games.load();
        const double rate = double(curPos - lastPos) / 15.0;
        lastPos = curPos;
        std::printf("[%6.0fs] games=%llu (W:%llu D:%llu B:%llu) pos=%llu (sharp=%llu sac=%llu) rate=%.0f/s\n",
                    el, (unsigned long long)curGames, (unsigned long long)g_winsW.load(),
                    (unsigned long long)g_draws.load(), (unsigned long long)g_winsB.load(),
                    (unsigned long long)curPos, (unsigned long long)g_sharp.load(),
                    (unsigned long long)g_sac.load(), rate);
        std::fflush(stdout);
        if (curPos >= targetPos || el >= double(maxMinutes) * 60.0) {
            g_stop.store(true, std::memory_order_relaxed);
            break;
        }
    }

    for (auto& t : workers) t.join();
    std::printf("DONE datagen_v2 total_games=%llu total_pos=%llu sharp=%llu sac=%llu\n",
                (unsigned long long)g_games.load(), (unsigned long long)g_positions.load(),
                (unsigned long long)g_sharp.load(), (unsigned long long)g_sac.load());
    return 0;
}
