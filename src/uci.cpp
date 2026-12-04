#include "bitboard.h"
#include "book.h"
#include "eval.h"
#include "movegen.h"
#include "nnue.h"
#include "position.h"
#include "search.h"
#include "tbprobe_glue.h"
#include "types.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

TranspositionTable sharedTT;
std::vector<std::unique_ptr<Search>> pool;
std::atomic<bool> g_stopAll{false};
Book book;
Position pos;
std::thread searchThread;
std::string bookPath;
std::string evalFilePath;
int threadCount = 1;
int hashMb = 64;
int contemptValue = 0;
int nnueWeightValue = 100;

std::string executableDir() {
#if defined(_WIN32)
    char buf[4096];
    const DWORD n = GetModuleFileNameA(nullptr, buf, sizeof(buf) - 1);
    if (n > 0 && n < sizeof(buf)) {
        std::string p(buf, size_t(n));
        const size_t slash = p.find_last_of("\\/");
        if (slash != std::string::npos) return p.substr(0, slash);
    }
#else
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        std::string p(buf, size_t(n));
        const size_t slash = p.find_last_of('/');
        if (slash != std::string::npos) return p.substr(0, slash);
    }
#endif
    return ".";
}

std::string defaultBookPath() { return executableDir() + "/data/gambits.txt"; }

void stopAndJoin() {
    g_stopAll.store(true, std::memory_order_relaxed);
    if (searchThread.joinable()) searchThread.join();
    g_stopAll.store(false, std::memory_order_relaxed);
}

void configurePool(int threads, int totalHash, int contempt) {
    stopAndJoin();
    threadCount = std::max(1, threads);
    hashMb = std::max(1, totalHash);
    contemptValue = contempt;
    g_stopAll.store(false, std::memory_order_relaxed);
    sharedTT.resize(hashMb);
    pool.clear();
    for (int i = 0; i < threadCount; ++i) {
        auto s = std::make_unique<Search>();
        s->setSharedTT(&sharedTT);
        s->setContempt(contemptValue);
        s->setNnueWeight(nnueWeightValue);
        s->setSharedStop(&g_stopAll);
        pool.push_back(std::move(s));
    }
}

uint64_t perft(Position& p, int depth) {
    if (depth == 0) return 1;
    MoveList ml;
    generateAll(p, ml);
    uint64_t nodes = 0;
    for (int i = 0; i < ml.size; ++i) {
        const Move m = ml.moves[i];
        const Color us = Color(p.side);
        Undo u;
        p.makeMove(m, u);
        if (!p.inCheck(us)) nodes += depth == 1 ? 1 : perft(p, depth - 1);
        p.unmakeMove(m, u);
    }
    return nodes;
}

void printUci() {
    std::cout << "id name Lixian 2.0 (离弦)\n";
    std::cout << "id author Lixian project\n";
    std::cout << "option name Hash type spin default 64 min 1 max 4096\n";
    std::cout << "option name Threads type spin default 1 min 1 max 64\n";
    std::cout << "option name Aggression type spin default 140 min 50 max 250\n";
    std::cout << "option name Contempt type spin default 0 min -100 max 100\n";
    std::cout << "option name Book type check default true\n";
    std::cout << "option name BookFile type string default " << bookPath << "\n";
    std::cout << "option name EvalFile type string default " << evalFilePath << "\n";
    std::cout << "option name NNUEWeight type spin default " << nnueWeightValue << " min 0 max 100\n";
    std::cout << "option name SyzygyPath type string default <empty>\n";
    std::cout << "option name Clear Hash type button\n";
    std::cout << "uciok" << std::endl;
}

void handlePosition(std::istringstream& is) {
    stopAndJoin();
    std::string token;
    is >> token;
    if (token == "startpos") {
        pos.startpos();
        is >> token;
        if (token != "moves") return;
    } else if (token == "fen") {
        std::string fen;
        int fields = 0;
        while (is >> token && token != "moves" && fields < 6) {
            fen += token;
            fen += ' ';
            ++fields;
        }
        pos.setFen(fen);
        if (token != "moves") return;
    } else {
        return;
    }

    while (is >> token) {
        const Move m = pos.uciToMove(token);
        if (m == MOVE_NONE) {
            std::cout << "info string illegal move " << token << std::endl;
            break;
        }
        Undo u;
        pos.makeMove(m, u);
    }
}

void handleGo(std::istringstream& is) {
    stopAndJoin();
    SearchLimits limits;
    std::string token;
    while (is >> token) {
        try {
            if (token == "wtime")
                is >> limits.wtime;
            else if (token == "btime")
                is >> limits.btime;
            else if (token == "winc")
                is >> limits.winc;
            else if (token == "binc")
                is >> limits.binc;
            else if (token == "movestogo")
                is >> limits.movestogo;
            else if (token == "depth")
                is >> limits.depth;
            else if (token == "nodes")
                is >> limits.nodes;
            else if (token == "movetime")
                is >> limits.movetime;
            else if (token == "infinite" || token == "ponder")
                limits.infinite = true;
            else if (token == "searchmoves") {
                std::string rest;
                std::getline(is, rest);
                break;
            }
        } catch (...) {
            break;
        }
    }
    if (limits.depth < 0) limits.depth = 0;
    if (limits.depth > MAX_PLY - 4) limits.depth = MAX_PLY - 4;

    const bool gameClock = !limits.infinite && limits.depth == 0 && limits.nodes == 0;
    if (book.enabled && gameClock) {
        const Move m = book.probe(pos);
        if (m != MOVE_NONE) {
            std::cout << "info depth 1 score cp 0 nodes 1 time 1 pv " << moveToString(m)
                      << std::endl;
            std::cout << "bestmove " << moveToString(m) << std::endl;
            return;
        }
    }

    const Position snapshot = pos;
    searchThread = std::thread([snapshot, limits]() mutable {
        const size_t n = pool.size();
        std::vector<SearchResult> results(n);
        if (n <= 1) {
            pool[0]->setVerbose(true);
            pool[0]->setThreadId(0);
            pool[0]->setSharedStop(&g_stopAll);
            results[0] = pool[0]->think(snapshot, limits);
        } else {
            // True Lazy SMP: main thread controls time/UCI output, helpers share TT & run infinite.
            SearchLimits helperLim = limits;
            helperLim.infinite = true;
            helperLim.movetime = 0;
            helperLim.wtime = helperLim.btime = -1;
            helperLim.nodes = 0;

            std::vector<std::thread> helpers;
            helpers.reserve(n - 1);
            for (size_t i = 1; i < n; ++i) {
                pool[i]->setVerbose(false);
                pool[i]->setThreadId(int(i));
                pool[i]->setSharedStop(&g_stopAll);
                helpers.emplace_back([&, i, helperLim]() {
                    results[i] = pool[i]->think(snapshot, helperLim);
                });
            }

            pool[0]->setVerbose(true);
            pool[0]->setThreadId(0);
            pool[0]->setSharedStop(&g_stopAll);
            results[0] = pool[0]->think(snapshot, limits);
            g_stopAll.store(true, std::memory_order_relaxed);

            for (auto& t : helpers) t.join();
            g_stopAll.store(false, std::memory_order_relaxed);
        }

        // Prefer main thread unless a helper reached strictly greater depth with higher score.
        SearchResult best = results[0];
        bool fromHelper = false;
        for (size_t i = 1; i < n; ++i) {
            if (results[i].bestMove == MOVE_NONE) continue;
            if (results[i].depth > best.depth && results[i].score > best.score) {
                best = results[i];
                fromHelper = true;
            }
        }
        if (fromHelper && best.bestMove != MOVE_NONE && best.bestMove != results[0].bestMove) {
            uint64_t totalNodes = 0;
            for (const auto& r : results) totalNodes += r.nodes;
            std::cout << "info depth " << best.depth;
            if (isMateScore(best.score)) {
                const int mate = best.score > 0 ? (MATE - best.score + 1) / 2
                                                : -(MATE + best.score + 1) / 2;
                std::cout << " score mate " << mate;
            } else {
                std::cout << " score cp " << best.score;
            }
            std::cout << " nodes " << totalNodes << " pv " << moveToString(best.bestMove)
                      << std::endl;
        }
        std::cout << "bestmove "
                  << (best.bestMove == MOVE_NONE ? "0000" : moveToString(best.bestMove))
                  << std::endl;
    });
}

void handleSetOption(std::istringstream& is) {
    std::string token, name, value;
    is >> token;
    if (token != "name") return;
    while (is >> token) {
        if (token == "value") break;
        if (!name.empty()) name += ' ';
        name += token;
    }
    while (is >> token) {
        if (!value.empty()) value += ' ';
        value += token;
    }

    auto toInt = [](const std::string& s, int fallback) {
        try {
            return std::stoi(s);
        } catch (...) {
            return fallback;
        }
    };

    stopAndJoin();
    if (name == "Hash") {
        configurePool(threadCount, clampInt(toInt(value, 64), 1, 4096), contemptValue);
    } else if (name == "Threads") {
        configurePool(clampInt(toInt(value, 1), 1, 64), hashMb, contemptValue);
    } else if (name == "NNUEWeight") {
        nnueWeightValue = clampInt(toInt(value, 100), 0, 100);
        sharedTT.clear();
        for (auto& s : pool) {
            s->setNnueWeight(nnueWeightValue);
            s->newGame();
        }
    } else if (name == "EvalFile") {
        if (!value.empty() && value != "<empty>" && NNUE::load(value)) {
            evalFilePath = value;
            if (nnueWeightValue == 0) nnueWeightValue = 100;
            sharedTT.clear();
            for (auto& s : pool) {
                s->setNnueWeight(nnueWeightValue);
                s->newGame();
            }
        }
    } else if (name == "Aggression") {
        Eval::aggression = clampInt(toInt(value, 140), 50, 250);
        sharedTT.clear();
        for (auto& s : pool) s->newGame();
    } else if (name == "Contempt") {
        contemptValue = clampInt(toInt(value, 0), -100, 100);
        sharedTT.clear();
        for (auto& s : pool) {
            s->setContempt(contemptValue);
            s->newGame();
        }
    } else if (name == "Book") {
        book.enabled = (value == "true" || value == "1");
    } else if (name == "BookFile") {
        bookPath = value;
        book.load(bookPath);
    } else if (name == "SyzygyPath") {
        if (!value.empty() && value != "<empty>") TB::init(value);
    } else if (name == "Clear Hash") {
        sharedTT.clear();
        for (auto& s : pool) s->newGame();
    }
}

std::string trimCopy(const std::string& in) {
    size_t a = 0, b = in.size();
    while (a < b && std::isspace((unsigned char)in[a])) ++a;
    while (b > a && std::isspace((unsigned char)in[b - 1])) --b;
    return in.substr(a, b - a);
}

std::string scoreText(int score) {
    if (isMateScore(score)) {
        const int mate = score > 0 ? (MATE - score + 1) / 2 : -(MATE + score + 1) / 2;
        return "mate " + std::to_string(mate);
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%+.2f", double(score) / 100.0);
    return buf;
}

bool reportGameEnd(const Position& p) {
    MoveList ml;
    generateAll(p, ml);
    bool hasLegal = false;
    for (int i = 0; i < ml.size; ++i)
        if (p.moveIsLegal(ml.moves[i])) {
            hasLegal = true;
            break;
        }
    if (!hasLegal) {
        if (p.inCheck(Color(p.side))) {
            std::cout << "\nCheckmate. "
                      << (p.side == WHITE ? "Black" : "White") << " wins.\n";
        } else {
            std::cout << "\nStalemate. Draw.\n";
        }
        return true;
    }
    if (p.halfmove >= 100 || p.isThreefold() || p.isInsufficientMaterial()) {
        std::cout << "\nDraw (50-move rule, threefold repetition or insufficient material).\n";
        return true;
    }
    return false;
}

void printPlayHelp() {
    std::cout << "Commands: <uci move>  e.g. e2e4, e7e8q\n"
                 "          moves   list legal moves\n"
                 "          eval    static evaluation (side to move)\n"
                 "          hint    ask Lixian for a suggestion\n"
                 "          undo    take back one move from each side\n"
                 "          d       print board\n"
                 "          quit    leave\n";
}

int runPlay(int argc, char** argv) {
    const std::string humanArg = (argc >= 3 ? argv[2] : "white");
    const bool humanIsWhite = !(humanArg == "black" || humanArg == "b");
    const int engineMs = (argc >= 4 ? std::max(50, std::atoi(argv[3])) : 1000);

    Search engine;
    engine.setHash(128);
    engine.setNnueWeight(nnueWeightValue);
    engine.setVerbose(false);
    engine.setThreadId(0);

    pos.startpos();
    std::vector<Move> played;
    std::vector<Undo> undos;

    std::cout << "Lixian 2.0 (离弦) - terminal game\n";
    std::cout << "You play " << (humanIsWhite ? "White" : "Black")
              << "; engine time " << engineMs << " ms/move.\n";
    std::cout << "NNUE: " << (NNUE::available() ? evalFilePath : "disabled (HCE)") << "\n";
    std::cout << "Enter moves in UCI notation. Type 'help' for commands.\n";

    while (true) {
        if (reportGameEnd(pos)) break;
        pos.print(std::cout);

        if (pos.side == (humanIsWhite ? WHITE : BLACK)) {
            std::cout << "Your move: " << std::flush;
            std::string line;
            if (!std::getline(std::cin, line)) break;
            line = trimCopy(line);
            if (line.empty()) continue;
            if (line == "quit" || line == "q") break;
            if (line == "help" || line == "h") {
                printPlayHelp();
                continue;
            }
            if (line == "d") continue;
            if (line == "eval") {
                int score = Eval::evaluate(pos);
                if (nnueWeightValue > 0 && NNUE::available()) {
                    NNUE::Accumulator acc;
                    NNUE::refresh(pos, acc);
                    score = NNUE::evaluateBlended(pos, acc, nnueWeightValue);
                }
                std::cout << "Static eval: " << scoreText(score) << "\n";
                continue;
            }
            if (line == "moves") {
                MoveList ml;
                generateAll(pos, ml);
                for (int i = 0; i < ml.size; ++i)
                    if (pos.moveIsLegal(ml.moves[i]))
                        std::cout << moveToString(ml.moves[i]) << ' ';
                std::cout << "\n";
                continue;
            }
            if (line == "hint") {
                SearchLimits lim;
                lim.movetime = std::max(500, engineMs);
                const SearchResult r = engine.think(pos, lim);
                if (r.bestMove != MOVE_NONE)
                    std::cout << "Suggestion: " << moveToString(r.bestMove) << " ("
                              << scoreText(r.score) << ")\n";
                continue;
            }
            if (line == "undo") {
                for (int k = 0; k < 2 && !played.empty(); ++k) {
                    pos.unmakeMove(played.back(), undos.back());
                    played.pop_back();
                    undos.pop_back();
                }
                continue;
            }
            const Move m = pos.uciToMove(line);
            if (m == MOVE_NONE) {
                std::cout << "Illegal or unknown move. Type 'moves' to list legal moves.\n";
                continue;
            }
            Undo u;
            pos.makeMove(m, u);
            played.push_back(m);
            undos.push_back(u);
            continue;
        }

        Move best = MOVE_NONE;
        int score = 0;
        if (book.enabled) best = book.probe(pos);
        if (best != MOVE_NONE) {
            std::cout << "Lixian: " << moveToString(best) << "  [book]\n";
        } else {
            SearchLimits lim;
            lim.movetime = engineMs;
            const SearchResult r = engine.think(pos, lim);
            best = r.bestMove;
            score = r.score;
            if (best != MOVE_NONE)
                std::cout << "Lixian: " << moveToString(best) << "  [" << scoreText(score)
                          << "]\n";
        }
        if (best == MOVE_NONE) {
            std::cout << "Engine has no legal move.\n";
            break;
        }
        Undo u;
        pos.makeMove(best, u);
        played.push_back(best);
        undos.push_back(u);
    }
    std::cout << "Game over.\n";
    return 0;
}

void runBench(int depth = 14) {
    static const char* fens[] = {
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
        "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
        "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
        "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1",
        "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8",
        "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10",
    };
    Search bench;
    bench.setHash(64);
    bench.setNnueWeight(nnueWeightValue);
    bench.setVerbose(false);
    const auto t0 = std::chrono::steady_clock::now();
    uint64_t totalNodes = 0;
    for (const char* fen : fens) {
        Position p;
        p.setFen(fen);
        bench.newGame();
        SearchLimits lim;
        lim.depth = depth;
        const SearchResult r = bench.think(p, lim);
        totalNodes += r.nodes;
        std::cout << "info string bench " << moveToString(r.bestMove) << " d" << r.depth
                  << " score " << r.score << " nodes " << r.nodes << std::endl;
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double sec = std::chrono::duration<double>(t1 - t0).count();
    std::cout << "info string bench total " << totalNodes << " nodes in " << sec << "s ("
              << uint64_t(totalNodes / std::max(0.001, sec)) << " nps) nnue="
              << (NNUE::available() && nnueWeightValue > 0) << std::endl;
}

}  // namespace

int main(int argc, char** argv) {
    initBitboards();
    Zobrist::init();
    pos.startpos();

    bookPath = defaultBookPath();
    if (!book.load(bookPath)) book.load("data/gambits.txt");

    {
        const char* env = std::getenv("LIXIAN_SYZYGY");
        const char* candidates[] = {env, "syzygy", "../syzygy"};
        for (const char* c : candidates) {
            if (c && TB::init(c)) break;
        }
    }

    // NNUE v3 (LXNN3) auto-discovery: explicit LIXIAN_NNUE first, then standard paths.
    {
        const std::string exeDir = executableDir();
        const std::string p1 = exeDir + "/nnue-v3.bin";
        const std::string p2 = exeDir + "/tools/nnue/weights/nnue-v3.bin";
        const char* env = std::getenv("LIXIAN_NNUE");
        const char* candidates[] = {env, p1.c_str(), p2.c_str(), "nnue-v3.bin",
                                    "tools/nnue/weights/nnue-v3.bin"};
        for (const char* c : candidates) {
            if (c && NNUE::load(c)) {
                evalFilePath = c;
                break;
            }
        }
    }

    if (const char* env = std::getenv("LIXIAN_NNUE_WEIGHT")) {
        nnueWeightValue = clampInt(std::atoi(env), 0, 100);
    } else {
        nnueWeightValue = NNUE::available() ? 100 : 0;
    }

    if (argc >= 2 && std::string(argv[1]) == "play") return runPlay(argc, argv);
    if (argc >= 2 && std::string(argv[1]) == "bench") {
        const int d = (argc >= 3 ? clampInt(std::atoi(argv[2]), 1, 24) : 14);
        runBench(d);
        TB::shutdown();
        return 0;
    }
    if (argc >= 2 && std::string(argv[1]) == "help") {
        std::cout << "Usage:\n  lixian            UCI mode (stdin/stdout)\n"
                     "  lixian play [white|black] [ms]   terminal game\n"
                     "  lixian bench [depth]             benchmark\n";
        return 0;
    }

    configurePool(1, 64, 0);

    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream is(line);
        std::string cmd;
        if (!(is >> cmd)) continue;

        if (cmd == "uci") {
            printUci();
        } else if (cmd == "isready") {
            std::cout << "info string config threads " << threadCount << " hash " << hashMb
                      << " aggression " << Eval::aggression << " nnue_loaded " << NNUE::available()
                      << " nnue_weight " << nnueWeightValue << " syzygy " << TB::ready() << std::endl;
            std::cout << "readyok" << std::endl;
        } else if (cmd == "ucinewgame") {
            stopAndJoin();
            sharedTT.clear();
            for (auto& s : pool) s->newGame();
            pos.startpos();
        } else if (cmd == "position") {
            handlePosition(is);
        } else if (cmd == "go") {
            handleGo(is);
        } else if (cmd == "stop") {
            stopAndJoin();
        } else if (cmd == "quit") {
            stopAndJoin();
            break;
        } else if (cmd == "setoption") {
            handleSetOption(is);
        } else if (cmd == "d") {
            stopAndJoin();
            pos.print(std::cout);
        } else if (cmd == "eval") {
            stopAndJoin();
            int score = Eval::evaluate(pos);
            if (NNUE::available() && nnueWeightValue > 0) {
                NNUE::Accumulator acc;
                NNUE::refresh(pos, acc);
                score = NNUE::evaluateBlended(pos, acc, nnueWeightValue);
            }
            std::cout << "info string eval " << score << " nnue_loaded " << NNUE::available()
                      << " nnue_weight " << nnueWeightValue << std::endl;
        } else if (cmd == "perft") {
            stopAndJoin();
            int depth = 1;
            is >> depth;
            const auto t0 = std::chrono::steady_clock::now();
            const uint64_t n = perft(pos, std::max(0, depth));
            const auto t1 = std::chrono::steady_clock::now();
            const double sec = std::chrono::duration<double>(t1 - t0).count();
            std::cout << "info string perft " << depth << " nodes " << n << " time "
                      << int(sec * 1000) << " nps " << (sec > 0 ? uint64_t(n / sec) : 0)
                      << std::endl;
        } else if (cmd == "bench") {
            stopAndJoin();
            int d = 14;
            is >> d;
            runBench(clampInt(d, 1, 24));
        } else if (cmd == "ponderhit" || cmd == "register" || cmd == "debug") {
            // Accepted for UCI compatibility.
        }
    }
    stopAndJoin();
    TB::shutdown();
    return 0;
}
