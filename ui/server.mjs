import http from "node:http";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { fileURLToPath } from "node:url";
import { Chess } from "./public/vendor/chess.mjs";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(__dirname, "..");
const PUBLIC = path.join(__dirname, "public");
const HOST = process.env.HOST || "127.0.0.1";
const PORT = Number(process.env.PORT || 8787);
const MAX_SESSIONS = Number(process.env.MAX_SESSIONS || 8);

const CPU_COUNT = Math.max(1, os.cpus().length);
const RECOMMENDED_THREADS =
  CPU_COUNT >= 6 ? 4 : CPU_COUNT >= 3 ? 2 : 1;

const PIECE_VALUES = { p: 1, n: 3, b: 3, r: 5, q: 9, k: 0 };
const PIECE_ORDER = { q: 0, r: 1, b: 2, n: 3, p: 4 };

const sessions = new Map();

const MIME = {
  ".html": "text/html; charset=utf-8",
  ".js": "text/javascript; charset=utf-8",
  ".mjs": "text/javascript; charset=utf-8",
  ".css": "text/css; charset=utf-8",
  ".svg": "image/svg+xml",
  ".png": "image/png",
  ".ico": "image/x-icon",
  ".json": "application/json; charset=utf-8",
};

function resolveEnginePath() {
  if (process.env.LIXIAN_ENGINE) return process.env.LIXIAN_ENGINE;
  if (process.platform === "win32") {
    const winExe = path.join(ROOT, "lixian.exe");
    if (fs.existsSync(winExe)) return winExe;
    return winExe;
  }
  return path.join(ROOT, "lixian");
}

function findNnueWeightsPath() {
  const candidates = [
    process.env.LIXIAN_NNUE,
    path.join(ROOT, "nnue-v3.bin"),
    path.join(ROOT, "tools", "nnue", "weights", "nnue-v3.bin"),
  ].filter(Boolean);
  for (const candidate of candidates) {
    try {
      if (fs.existsSync(candidate) && fs.statSync(candidate).isFile()) {
        return candidate;
      }
    } catch {
      // Ignore inaccessible path.
    }
  }
  return null;
}

function safeMtime(filePath) {
  if (!filePath) return 0;
  try {
    return fs.statSync(filePath).mtimeMs;
  } catch {
    return 0;
  }
}

function withTimeout(promise, ms, message) {
  let timer;
  const timeout = new Promise((_, reject) => {
    timer = setTimeout(() => reject(new Error(message)), ms);
  });
  return Promise.race([promise, timeout]).finally(() => clearTimeout(timer));
}

function parseInfo(line) {
  const grab = (re) => {
    const match = re.exec(line);
    return match ? Number(match[1]) : null;
  };
  const cp = grab(/ score cp (-?\d+)/);
  const mate = grab(/ score mate (-?\d+)/);
  const pvIndex = line.indexOf(" pv ");
  return {
    depth: grab(/(?:^| )depth (\d+)/),
    seldepth: grab(/(?:^| )seldepth (\d+)/),
    cp,
    mate,
    nodes: grab(/(?:^| )nodes (\d+)/),
    nps: grab(/(?:^| )nps (\d+)/),
    time: grab(/(?:^| )time (\d+)/),
    pv: pvIndex >= 0 ? line.slice(pvIndex + 4).trim() : null,
  };
}

function parseConfigInfo(line) {
  const grab = (re) => {
    const match = re.exec(line);
    return match ? Number(match[1]) : null;
  };
  return {
    threads: grab(/ threads (\d+)/),
    hash: grab(/ hash (\d+)/),
    aggression: grab(/ aggression (\d+)/),
    nnueLoaded: grab(/ nnue_loaded (\d+)/) === 1,
    nnueWeight: grab(/ nnue_weight (\d+)/),
    syzygy: grab(/ syzygy (\d+)/) === 1,
  };
}

function uciToMove(uci) {
  if (typeof uci !== "string" || uci.length < 4) return null;
  const move = { from: uci.slice(0, 2), to: uci.slice(2, 4) };
  if (uci.length >= 5) move.promotion = uci[4].toLowerCase();
  return move;
}

function moveToUci(move) {
  return `${move.from}${move.to}${move.promotion || ""}`;
}

class UciEngine {
  constructor(enginePath = resolveEnginePath()) {
    this.enginePath = enginePath;
    this.proc = spawn(this.enginePath, [], {
      cwd: ROOT,
      stdio: ["pipe", "pipe", "pipe"],
    });
    this.stdoutBuffer = "";
    this.info = null;
    this.engineName = "Lixian 2.0 (离弦)";
    this.evalFile = null;
    this.config = {
      threads: 1,
      hash: 64,
      aggression: 140,
      nnueLoaded: false,
      nnueWeight: 0,
      syzygy: false,
    };
    this.pendingBest = null;
    this.pendingUci = null;
    this.pendingReady = null;
    this.alive = true;
    this.proc.stdout.setEncoding("utf8");
    this.proc.stdout.on("data", (chunk) => this.onData(chunk));
    this.proc.stderr.on("data", () => {});
    this.proc.on("exit", (code) => {
      this.alive = false;
      this.failPending(`engine exited (${code})`);
    });
    this.proc.on("error", (error) => {
      this.alive = false;
      this.failPending(error.message);
    });
  }

  onData(chunk) {
    this.stdoutBuffer += chunk;
    let index;
    while ((index = this.stdoutBuffer.indexOf("\n")) >= 0) {
      let line = this.stdoutBuffer.slice(0, index);
      this.stdoutBuffer = this.stdoutBuffer.slice(index + 1);
      line = line.replace(/\r$/, "");
      if (line) this.handleLine(line);
    }
  }

  handleLine(line) {
    if (line.startsWith("id name ")) {
      this.engineName = line.slice("id name ".length).trim();
      return;
    }
    if (line.startsWith("option name EvalFile ")) {
      const match = / default (.*)$/.exec(line);
      if (match && match[1] && match[1].trim() && match[1].trim() !== "<empty>") {
        this.evalFile = match[1].trim();
      }
      return;
    }
    if (line.startsWith("info string config ")) {
      this.config = { ...this.config, ...parseConfigInfo(line) };
      return;
    }
    if (line.startsWith("info ")) {
      if (line.includes(" score ")) this.info = parseInfo(line);
      return;
    }
    if (line === "uciok") {
      const pending = this.pendingUci;
      this.pendingUci = null;
      if (pending) pending.resolve();
      return;
    }
    if (line === "readyok") {
      const pending = this.pendingReady;
      this.pendingReady = null;
      if (pending) pending.resolve();
      return;
    }
    if (line.startsWith("bestmove")) {
      const move = line.split(/\s+/)[1] || "0000";
      const pending = this.pendingBest;
      this.pendingBest = null;
      if (pending) pending.resolve({ move, info: this.info || {} });
    }
  }

  failPending(message) {
    if (this.pendingBest?.reject) this.pendingBest.reject(new Error(message));
    if (this.pendingUci?.reject) this.pendingUci.reject(new Error(message));
    if (this.pendingReady?.reject) this.pendingReady.reject(new Error(message));
    this.pendingBest = null;
    this.pendingUci = null;
    this.pendingReady = null;
  }

  send(command) {
    if (!this.alive) throw new Error("engine is not running");
    this.proc.stdin.write(command + "\n");
  }

  async waitReady(timeoutMs = 5000) {
    const ready = new Promise((resolve, reject) => {
      this.pendingReady = { resolve, reject };
    });
    this.send("isready");
    await withTimeout(ready, timeoutMs, "engine did not become ready");
  }

  async init(options) {
    const uci = new Promise((resolve, reject) => {
      this.pendingUci = { resolve, reject };
    });
    this.send("uci");
    await withTimeout(uci, 5000, "engine did not answer uci");

    this.send(`setoption name Threads value ${options.threads}`);
    this.send(`setoption name Hash value ${options.hash}`);
    this.send(`setoption name Aggression value ${options.aggression}`);
    this.send(`setoption name Contempt value ${options.contempt}`);
    this.send(`setoption name Book value ${options.book ? "true" : "false"}`);
    this.send("ucinewgame");

    await this.waitReady(6000);
  }

  async applyOptions(options) {
    if (!this.alive) return;
    if (options.threads != null) this.send(`setoption name Threads value ${options.threads}`);
    if (options.hash != null) this.send(`setoption name Hash value ${options.hash}`);
    if (options.aggression != null) this.send(`setoption name Aggression value ${options.aggression}`);
    if (options.contempt != null) this.send(`setoption name Contempt value ${options.contempt}`);
    if (options.book != null) this.send(`setoption name Book value ${options.book ? "true" : "false"}`);
    await this.waitReady(5000);
  }

  async search(fen, movetime, moves = []) {
    if (!this.alive) throw new Error("engine is not running");
    this.info = null;
    const best = new Promise((resolve, reject) => {
      this.pendingBest = { resolve, reject };
    });
    this.send(moves.length ? `position startpos moves ${moves.join(" ")}` : `position fen ${fen}`);
    this.send(`go movetime ${Math.max(50, Math.floor(movetime))}`);
    try {
      return await withTimeout(
        best,
        Math.max(15000, movetime * 8 + 5000),
        "engine search timed out",
      );
    } catch (error) {
      this.pendingBest = null;
      this.alive = false;
      try {
        this.proc.kill("SIGKILL");
      } catch {
        // Already gone.
      }
      throw error;
    }
  }

  meta() {
    return {
      name: this.engineName,
      nnueLoaded: Boolean(this.config.nnueLoaded && (this.config.nnueWeight ?? 0) > 0),
      nnueWeight: this.config.nnueWeight ?? 0,
      evalFile: this.evalFile ? path.basename(this.evalFile) : null,
      syzygy: Boolean(this.config.syzygy),
      threads: this.config.threads,
      hash: this.config.hash,
      aggression: this.config.aggression,
    };
  }

  quit() {
    if (!this.alive) return;
    try {
      this.send("quit");
    } catch {
      // Already gone.
    }
    setTimeout(() => {
      if (this.alive) {
        try {
          this.proc.kill("SIGKILL");
        } catch {
          // Already gone.
        }
      }
    }, 600).unref();
  }
}

let cachedProbe = null;
let probingPromise = null;

async function probeEngine() {
  const enginePath = resolveEnginePath();
  const nnuePath = findNnueWeightsPath();
  const engineMtime = safeMtime(enginePath);
  const nnueMtime = safeMtime(nnuePath);

  if (
    cachedProbe &&
    cachedProbe.enginePath === enginePath &&
    cachedProbe.engineMtime === engineMtime &&
    cachedProbe.nnueMtime === nnueMtime
  ) {
    return cachedProbe;
  }

  if (!engineMtime) {
    cachedProbe = {
      enginePath,
      engineExists: false,
      engineMtime: 0,
      nnueMtime,
      engineName: "Lixian 2.0 (离弦)",
      nnueLoaded: false,
      nnueWeight: 0,
      evalFile: nnuePath ? path.basename(nnuePath) : null,
      syzygy: false,
    };
    return cachedProbe;
  }

  if (probingPromise) return probingPromise;

  probingPromise = (async () => {
    let eng = null;
    try {
      eng = new UciEngine(enginePath);
      const uci = new Promise((resolve, reject) => {
        eng.pendingUci = { resolve, reject };
      });
      eng.send("uci");
      await withTimeout(uci, 3500, "probe uci timeout");
      await eng.waitReady(3500);
      const meta = eng.meta();
      cachedProbe = {
        enginePath,
        engineExists: true,
        engineMtime,
        nnueMtime,
        engineName: meta.name,
        nnueLoaded: meta.nnueLoaded,
        nnueWeight: meta.nnueWeight,
        evalFile: meta.evalFile || (nnuePath ? path.basename(nnuePath) : null),
        syzygy: meta.syzygy,
      };
      return cachedProbe;
    } catch (error) {
      return {
        enginePath,
        engineExists: Boolean(engineMtime),
        engineMtime,
        nnueMtime,
        engineName: "Lixian 2.0 (离弦)",
        nnueLoaded: false,
        nnueWeight: 0,
        evalFile: nnuePath ? path.basename(nnuePath) : null,
        syzygy: false,
        probeError: error.message,
      };
    } finally {
      if (eng) eng.quit();
      probingPromise = null;
    }
  })();

  return probingPromise;
}

function judgeGame(chess, humanColor) {
  if (chess.in_checkmate()) {
    const winner = chess.turn() === "w" ? "black" : "white";
    return {
      winner,
      reason: "checkmate",
      humanWin: winner === humanColor,
      text: winner === humanColor ? "你绝杀了离弦" : "离弦绝杀了你",
    };
  }
  if (chess.in_stalemate())
    return { winner: null, reason: "stalemate", humanWin: null, text: "逼和" };
  if (chess.in_threefold_repetition())
    return { winner: null, reason: "repetition", humanWin: null, text: "三次重复局面" };
  if (chess.insufficient_material())
    return { winner: null, reason: "material", humanWin: null, text: "子力不足" };
  if (chess.in_draw())
    return { winner: null, reason: "fifty-move", humanWin: null, text: "五十回合规则" };
  return null;
}

function computeMaterial(chess, engineColor) {
  let white = 0;
  let black = 0;
  for (const row of chess.board()) {
    for (const sq of row) {
      if (!sq) continue;
      const val = PIECE_VALUES[sq.type] || 0;
      if (sq.color === "w") white += val;
      else black += val;
    }
  }
  const capturedByWhite = [];
  const capturedByBlack = [];
  for (const move of chess.history({ verbose: true })) {
    if (!move.captured) continue;
    if (move.color === "w") capturedByWhite.push(move.captured);
    else capturedByBlack.push(move.captured);
  }
  const sortCaptured = (a, b) => (PIECE_ORDER[a] ?? 9) - (PIECE_ORDER[b] ?? 9);
  capturedByWhite.sort(sortCaptured);
  capturedByBlack.sort(sortCaptured);

  const diffWhite = white - black;
  const diffForEngine = engineColor === "white" ? diffWhite : -diffWhite;
  return {
    white,
    black,
    diffWhite,
    diffForEngine,
    capturedByWhite,
    capturedByBlack,
  };
}

function evaluateForDisplay(info, engineColor, fen, result, bestMoveUci = null) {
  if (result) {
    const whiteWin =
      result.winner === "white" ? 100 : result.winner === "black" ? 0 : 50;
    const engineWinPct = engineColor === "white" ? whiteWin : 100 - whiteWin;
    const cpWhite =
      result.winner === "white" ? 10000 : result.winner === "black" ? -10000 : 0;
    const cpEngine = engineColor === "white" ? cpWhite : -cpWhite;
    return {
      cpWhite: null,
      mateWhite: null,
      cpEngine,
      mateEngine: null,
      whiteWinPct: whiteWin,
      engineWinPct,
      depth: info?.depth ?? null,
      seldepth: info?.seldepth ?? null,
      nodes: info?.nodes ?? null,
      nps: info?.nps ?? null,
      time: info?.time ?? null,
      pvSan: [],
      pvUci: [],
      bestMove: bestMoveUci,
      book: false,
      final: true,
    };
  }
  if (!info || (info.cp == null && info.mate == null)) {
    return {
      cpWhite: null,
      mateWhite: null,
      cpEngine: null,
      mateEngine: null,
      whiteWinPct: 50,
      engineWinPct: 50,
      depth: info?.depth ?? null,
      seldepth: info?.seldepth ?? null,
      nodes: info?.nodes ?? null,
      nps: info?.nps ?? null,
      time: info?.time ?? null,
      pvSan: [],
      pvUci: [],
      bestMove: bestMoveUci,
      book: false,
      final: false,
    };
  }

  let cpWhite = null;
  let mateWhite = null;
  let cpEngine = null;
  let mateEngine = null;
  let whiteWinPct = 50;

  if (info.mate != null) {
    mateEngine = info.mate;
    mateWhite = engineColor === "white" ? info.mate : -info.mate;
    whiteWinPct = mateWhite > 0 ? 100 : 0;
  } else if (info.cp != null) {
    cpEngine = info.cp;
    cpWhite = engineColor === "white" ? info.cp : -info.cp;
    whiteWinPct = 100 / (1 + Math.pow(10, -cpWhite / 400));
  }

  const pvUci = [];
  const pvSan = [];
  if (info.pv) {
    const board = new Chess(fen);
    for (const uci of info.pv.split(/\s+/).slice(0, 12)) {
      const move = uciToMove(uci);
      if (!move) break;
      const applied = board.move(move);
      if (!applied) break;
      pvUci.push(uci);
      pvSan.push(applied.san);
    }
  }

  return {
    cpWhite,
    mateWhite,
    cpEngine,
    mateEngine,
    whiteWinPct,
    engineWinPct: engineColor === "white" ? whiteWinPct : 100 - whiteWinPct,
    depth: info.depth ?? null,
    seldepth: info.seldepth ?? null,
    nodes: info.nodes ?? null,
    nps: info.nps ?? null,
    time: info.time ?? null,
    pvSan,
    pvUci,
    bestMove: bestMoveUci || pvUci[0] || null,
    book: info.depth != null && info.depth <= 1 && info.nodes != null && info.nodes <= 1,
    final: false,
  };
}

function detectEngineTactics(chessAfter, applied, evalInfo, material) {
  const isCheck = chessAfter.in_check();
  const isCheckmate = chessAfter.in_checkmate();
  const isCapture = Boolean(applied.captured);
  const isHeavyCapture = Boolean(
    applied.captured && ["n", "b", "r", "q"].includes(applied.captured),
  );
  const isQueenCapture = applied.captured === "q";
  const isCastle =
    typeof applied.flags === "string" &&
    (applied.flags.includes("k") || applied.flags.includes("q"));

  const cpEng = evalInfo?.cpEngine;
  const mateEng = evalInfo?.mateEngine;
  const evalPositive =
    (mateEng != null && mateEng > 0) || (cpEng != null && cpEng >= 20);
  const evalStrong =
    (mateEng != null && mateEng > 0) || (cpEng != null && cpEng >= 50);

  let isSacrifice = false;
  if (!isCheckmate) {
    const movedVal = PIECE_VALUES[applied.piece] || 0;
    const capturedVal = applied.captured ? PIECE_VALUES[applied.captured] || 0 : 0;
    const replies = chessAfter.moves({ verbose: true });
    const recaptures = replies.filter(
      (m) => m.to === applied.to && Boolean(m.captured),
    );
    if (recaptures.length > 0) {
      const cheapestAttacker = Math.min(
        ...recaptures.map((m) => PIECE_VALUES[m.piece] || 9),
      );
      if (
        movedVal >= 3 &&
        movedVal > capturedVal &&
        (cheapestAttacker < movedVal || capturedVal === 0) &&
        evalPositive
      ) {
        isSacrifice = true;
      } else if (
        applied.piece === "p" &&
        !applied.captured &&
        evalInfo?.book &&
        material.diffForEngine <= 0
      ) {
        // Sharp opening gambit pawn offer from book
        isSacrifice = true;
      }
    }
  }

  const sacrificeActive =
    isSacrifice || (material.diffForEngine <= -1 && evalStrong);

  return {
    isCheck,
    isCheckmate,
    isCapture,
    isHeavyCapture,
    isQueenCapture,
    isCastle,
    isSacrifice,
    sacrificeActive,
  };
}

class GameSession {
  constructor(options) {
    this.id = randomUUID();
    this.options = options;
    this.chess = new Chess();
    this.humanColor =
      options.humanColor === "random"
        ? Math.random() < 0.5
          ? "white"
          : "black"
        : options.humanColor;
    this.engineColor = this.humanColor === "white" ? "black" : "white";

    const today = new Date().toISOString().slice(0, 10).replace(/-/g, ".");
    this.chess.header(
      "Event",
      "离弦 Lixian 2.0 对弈",
      "Site",
      "Local Web Board",
      "Date",
      today,
      "White",
      this.humanColor === "white" ? "Player" : "Lixian 2.0",
      "Black",
      this.humanColor === "black" ? "Player" : "Lixian 2.0",
    );

    this.engine = new UciEngine();
    this.engineInfo = null;
    this.lastSearchFen = null;
    this.lastBestMove = null;
    this.lastMove = null;
    this.humanLastMove = null;
    this.lastTactics = null;
    this.result = null;
    this.busy = false;
    this.createdAt = Date.now();
    this.lastActive = Date.now();
  }

  touch() {
    this.lastActive = Date.now();
  }

  async init() {
    await this.engine.init({
      threads: this.options.threads,
      hash: this.options.hash,
      aggression: this.options.aggression,
      contempt: this.options.contempt,
      book: this.options.book,
    });
    if (this.chess.turn() !== this.humanColor[0]) {
      await this.engineTurn();
    }
    return this.state();
  }

  async updateOptions(partial) {
    this.touch();
    if (this.busy) throw new Error("engine is still thinking");
    if (partial.movetime != null) {
      this.options.movetime = Math.round(clamp(partial.movetime, 100, 5000, this.options.movetime));
    }
    if (partial.aggression != null) {
      this.options.aggression = Math.round(clamp(partial.aggression, 80, 220, this.options.aggression));
    }
    if (partial.threads != null) {
      this.options.threads = Math.round(clamp(partial.threads, 1, 6, this.options.threads));
    }
    if (partial.book != null) {
      this.options.book = Boolean(partial.book);
    }
    await this.engine.applyOptions(this.options);
    return this.state();
  }

  async engineTurn() {
    if (this.result) return;
    this.busy = true;
    this.touch();
    try {
      const fen = this.chess.fen();
      this.lastSearchFen = fen;
      const moves = this.chess.history({ verbose: true }).map(moveToUci);
      const { move, info } = await this.engine.search(fen, this.options.movetime, moves);
      this.engineInfo = info;
      this.lastBestMove = move;
      if (!move || move === "0000") {
        this.result = {
          winner: this.humanColor,
          reason: "no-move",
          humanWin: true,
          text: "离弦没有合法着法",
        };
        return;
      }
      const applied = this.chess.move(uciToMove(move));
      if (!applied) throw new Error(`engine returned an illegal move: ${move}`);
      this.result = judgeGame(this.chess, this.humanColor);
      const material = computeMaterial(this.chess, this.engineColor);
      const evalInfo = evaluateForDisplay(
        this.engineInfo,
        this.engineColor,
        this.lastSearchFen,
        this.result,
        move,
      );
      const tactics = detectEngineTactics(this.chess, applied, evalInfo, material);
      this.lastTactics = tactics;
      this.lastMove = {
        from: applied.from,
        to: applied.to,
        san: applied.san,
        piece: applied.piece,
        captured: applied.captured || null,
        promotion: applied.promotion || null,
        flags: applied.flags || "",
        uci: moveToUci(applied),
        color: this.engineColor,
        ...tactics,
      };
    } catch (error) {
      this.result = {
        winner: this.humanColor,
        reason: "engine-error",
        humanWin: true,
        text: "引擎异常，本局终止",
      };
      throw error;
    } finally {
      this.busy = false;
      this.touch();
    }
  }

  async humanMove(uci) {
    this.touch();
    if (this.result) throw new Error("game is already over");
    if (this.busy) throw new Error("engine is still thinking");
    if (this.chess.turn() !== this.humanColor[0]) throw new Error("not your turn");
    const move = uciToMove(uci);
    if (!move) throw new Error("invalid move");
    let applied;
    try {
      applied = this.chess.move(move);
    } catch {
      applied = null;
    }
    if (!applied) throw new Error("illegal move");
    const humanRecord = {
      from: applied.from,
      to: applied.to,
      san: applied.san,
      piece: applied.piece,
      captured: applied.captured || null,
      promotion: applied.promotion || null,
      flags: applied.flags || "",
      uci: moveToUci(applied),
      color: this.humanColor,
      isCheck: this.chess.in_check(),
      isCheckmate: this.chess.in_checkmate(),
      isCapture: Boolean(applied.captured),
      isHeavyCapture: Boolean(applied.captured && ["n", "b", "r", "q"].includes(applied.captured)),
      isQueenCapture: applied.captured === "q",
      isCastle:
        typeof applied.flags === "string" &&
        (applied.flags.includes("k") || applied.flags.includes("q")),
      isSacrifice: false,
      sacrificeActive: false,
    };
    this.humanLastMove = humanRecord;
    this.lastMove = humanRecord;
    this.lastTactics = {
      isCheck: humanRecord.isCheck,
      isCheckmate: humanRecord.isCheckmate,
      isCapture: humanRecord.isCapture,
      isHeavyCapture: humanRecord.isHeavyCapture,
      isQueenCapture: humanRecord.isQueenCapture,
      isCastle: humanRecord.isCastle,
      isSacrifice: false,
      sacrificeActive: false,
    };
    this.result = judgeGame(this.chess, this.humanColor);
    if (!this.result) await this.engineTurn();
    return this.state();
  }

  undo() {
    this.touch();
    if (this.busy) throw new Error("engine is still thinking");
    if (this.chess.history().length < 2) throw new Error("nothing to undo yet");
    this.chess.undo();
    this.chess.undo();
    this.result = null;
    this.engineInfo = null;
    this.lastTactics = null;
    this.humanLastMove = null;
    const history = this.chess.history({ verbose: true });
    const last = history[history.length - 1] || null;
    this.lastMove = last
      ? {
          from: last.from,
          to: last.to,
          san: last.san,
          piece: last.piece,
          captured: last.captured || null,
          promotion: last.promotion || null,
          flags: last.flags || "",
          uci: moveToUci(last),
          color: last.color === "w" ? "white" : "black",
          isCheck: this.chess.in_check(),
          isCheckmate: false,
          isCapture: Boolean(last.captured),
          isHeavyCapture: Boolean(last.captured && ["n", "b", "r", "q"].includes(last.captured)),
          isCastle:
            typeof last.flags === "string" &&
            (last.flags.includes("k") || last.flags.includes("q")),
          isSacrifice: false,
          sacrificeActive: false,
        }
      : null;
    return this.state();
  }

  resign() {
    this.touch();
    if (this.result) return this.state();
    this.result = {
      winner: this.engineColor,
      reason: "resign",
      humanWin: false,
      text: "你认输了",
    };
    return this.state();
  }

  archive() {
    try {
      const directory = path.join(__dirname, "games");
      fs.mkdirSync(directory, { recursive: true });
      const target = path.join(directory, `${this.id}.json`);
      const snapshot = {
        id: this.id,
        createdAt: this.createdAt,
        updatedAt: Date.now(),
        fen: this.chess.fen(),
        humanColor: this.humanColor,
        options: this.options,
        result: this.result,
        moves: this.chess.history({ verbose: true }).map(moveToUci),
        engine: this.engine.enginePath,
        engineMeta: this.engine.meta(),
      };
      fs.writeFileSync(`${target}.tmp`, JSON.stringify(snapshot, null, 2));
      fs.renameSync(`${target}.tmp`, target);
      fs.writeFileSync(path.join(directory, `${this.id}.pgn`), this.chess.pgn());
    } catch (error) {
      console.error("Cannot archive game:", error.message);
    }
  }

  state() {
    this.archive();
    const history = this.chess.history({ verbose: true }).map((move) => ({
      san: move.san,
      uci: moveToUci(move),
      color: move.color === "w" ? "white" : "black",
      captured: move.captured || null,
      piece: move.piece,
    }));
    const evalInfo = evaluateForDisplay(
      this.engineInfo,
      this.engineColor,
      this.lastSearchFen || this.chess.fen(),
      this.result,
      this.lastBestMove,
    );
    const material = computeMaterial(this.chess, this.engineColor);
    const inCheck = this.chess.in_check();
    const checkedColor = inCheck
      ? this.chess.turn() === "w"
        ? "white"
        : "black"
      : null;

    return {
      id: this.id,
      fen: this.chess.fen(),
      pgn: this.chess.pgn(),
      humanColor: this.humanColor,
      engineColor: this.engineColor,
      turn: this.chess.turn() === "w" ? "white" : "black",
      inCheck,
      checkedColor,
      history,
      lastMove: this.lastMove,
      humanLastMove: this.humanLastMove,
      tactical: this.lastTactics || {
        isCheck: inCheck,
        isCheckmate: this.chess.in_checkmate(),
        isCapture: false,
        isHeavyCapture: false,
        isQueenCapture: false,
        isCastle: false,
        isSacrifice: false,
        sacrificeActive:
          material.diffForEngine <= -1 &&
          ((evalInfo.mateEngine != null && evalInfo.mateEngine > 0) ||
            (evalInfo.cpEngine != null && evalInfo.cpEngine >= 50)),
      },
      material,
      result: this.result,
      gameOver: Boolean(this.result),
      eval: evalInfo,
      engine: this.engine.meta(),
      busy: this.busy,
      canUndo: history.length >= 2 && !this.busy && !this.result,
      options: this.options,
    };
  }

  destroy() {
    this.archive();
    this.engine.quit();
  }
}

function readBody(req) {
  return new Promise((resolve, reject) => {
    let body = "";
    req.setEncoding("utf8");
    req.on("data", (chunk) => {
      body += chunk;
      if (body.length > 1_000_000) {
        reject(new Error("request body too large"));
        req.destroy();
      }
    });
    req.on("end", () => {
      if (!body) return resolve({});
      try {
        resolve(JSON.parse(body));
      } catch {
        reject(new Error("invalid json body"));
      }
    });
    req.on("error", reject);
  });
}

function sendJson(res, status, payload) {
  const body = JSON.stringify(payload);
  res.writeHead(status, {
    "content-type": "application/json; charset=utf-8",
    "cache-control": "no-store",
    "content-length": Buffer.byteLength(body),
  });
  res.end(body);
}

function clamp(value, min, max, fallback) {
  const number = Number(value);
  if (!Number.isFinite(number)) return fallback;
  return Math.min(max, Math.max(min, number));
}

function normalizeOptions(input = {}) {
  const color = ["white", "black", "random"].includes(input.humanColor)
    ? input.humanColor
    : "white";
  return {
    humanColor: color,
    movetime: Math.round(clamp(input.movetime, 100, 5000, 1000)),
    aggression: Math.round(clamp(input.aggression, 80, 220, 140)),
    threads: Math.round(clamp(input.threads, 1, 6, RECOMMENDED_THREADS)),
    hash: Math.round(clamp(input.hash, 16, 1024, 128)),
    contempt: Math.round(clamp(input.contempt, -50, 100, 0)),
    book: input.book !== false,
  };
}

async function handleApi(req, res) {
  const url = new URL(req.url, `http://${req.headers.host || "127.0.0.1"}`);
  const route = url.pathname;

  if (req.method === "GET" && route === "/api/health") {
    const probe = await probeEngine();
    return sendJson(res, 200, {
      ok: true,
      engine: probe.enginePath,
      engineExists: probe.engineExists,
      engineName: probe.engineName,
      nnueLoaded: probe.nnueLoaded,
      nnueWeight: probe.nnueWeight,
      evalFile: probe.evalFile,
      syzygy: probe.syzygy,
      cpuCount: CPU_COUNT,
      recommendedThreads: RECOMMENDED_THREADS,
      sessions: sessions.size,
      uptime: Math.round(process.uptime()),
    });
  }

  if (req.method !== "POST") {
    return sendJson(res, 405, { error: "method not allowed" });
  }

  const body = await readBody(req);

  if (route === "/api/new") {
    const enginePath = resolveEnginePath();
    if (!fs.existsSync(enginePath)) {
      return sendJson(res, 503, {
        error: `未找到引擎可执行文件 (${path.basename(enginePath)})，请先编译构建。`,
      });
    }
    if (sessions.size >= MAX_SESSIONS) {
      let oldest = null;
      for (const session of sessions.values()) {
        if (!session.busy && (!oldest || session.lastActive < oldest.lastActive)) {
          oldest = session;
        }
      }
      if (!oldest) return sendJson(res, 429, { error: "too many active games" });
      oldest.destroy();
      sessions.delete(oldest.id);
    }
    const options = normalizeOptions(body);
    const session = new GameSession(options);
    sessions.set(session.id, session);
    try {
      const state = await session.init();
      session.touch();
      return sendJson(res, 200, state);
    } catch (error) {
      sessions.delete(session.id);
      session.destroy();
      throw error;
    }
  }

  const session = sessions.get(body.id);
  if (!session) return sendJson(res, 404, { error: "game session not found" });

  if (route === "/api/move") {
    const state = await session.humanMove(String(body.move || ""));
    return sendJson(res, 200, state);
  }
  if (route === "/api/options") {
    const state = await session.updateOptions(body);
    return sendJson(res, 200, state);
  }
  if (route === "/api/undo") {
    return sendJson(res, 200, session.undo());
  }
  if (route === "/api/resign") {
    return sendJson(res, 200, session.resign());
  }
  if (route === "/api/state") {
    return sendJson(res, 200, session.state());
  }
  if (route === "/api/close") {
    sessions.delete(session.id);
    session.destroy();
    return sendJson(res, 200, { ok: true });
  }

  return sendJson(res, 404, { error: "unknown api route" });
}

function serveStatic(req, res) {
  const url = new URL(req.url, `http://${req.headers.host || "127.0.0.1"}`);
  let pathname = decodeURIComponent(url.pathname);
  if (pathname === "/") pathname = "/index.html";
  const filePath = path.resolve(PUBLIC, "." + pathname);
  if (!filePath.startsWith(PUBLIC + path.sep) && filePath !== PUBLIC) {
    res.writeHead(403);
    res.end("Forbidden");
    return;
  }
  fs.stat(filePath, (error, stat) => {
    if (error || !stat.isFile()) {
      res.writeHead(404, { "content-type": "text/plain; charset=utf-8" });
      res.end("Not found");
      return;
    }
    const ext = path.extname(filePath).toLowerCase();
    res.writeHead(200, {
      "content-type": MIME[ext] || "application/octet-stream",
      "cache-control": "no-cache",
      "content-length": stat.size,
    });
    fs.createReadStream(filePath).pipe(res);
  });
}

const server = http.createServer(async (req, res) => {
  try {
    if (req.url?.startsWith("/api/")) {
      await handleApi(req, res);
    } else {
      serveStatic(req, res);
    }
  } catch (error) {
    if (!res.headersSent) sendJson(res, 500, { error: error.message });
    else res.end();
  }
});

function openBrowserUrl(url) {
  try {
    if (process.platform === "win32") {
      const child = spawn("cmd.exe", ["/c", "start", "", url], {
        detached: true,
        stdio: "ignore",
        windowsHide: true,
      });
      child.unref();
    } else if (process.platform === "darwin") {
      spawn("open", [url], { detached: true, stdio: "ignore" }).unref();
    } else {
      spawn("xdg-open", [url], { detached: true, stdio: "ignore" }).unref();
    }
  } catch {
    // Ignore browser launch errors; user can open URL manually.
  }
}

server.requestTimeout = 120_000;
server.on("error", (err) => {
  const url = `http://${HOST}:${PORT}`;
  if (err && err.code === "EADDRINUSE") {
    console.log(`Lixian 2.0 Web UI is already running at ${url}`);
    if (process.env.LIXIAN_OPEN_BROWSER === "1") {
      openBrowserUrl(url);
    }
    process.exit(0);
  }
  console.error(`Server error: ${err?.message || err}`);
  process.exit(1);
});

server.listen(PORT, HOST, () => {
  const url = `http://${HOST}:${PORT}`;
  console.log(`Lixian 2.0 Web UI: ${url}`);
  console.log(`Engine: ${resolveEnginePath()} (CPU cores: ${CPU_COUNT}, default threads: ${RECOMMENDED_THREADS})`);
  if (process.env.LIXIAN_OPEN_BROWSER === "1") {
    openBrowserUrl(url);
  }
  probeEngine()
    .then((probe) => {
      if (probe.engineExists) {
        console.log(
          `Probe: ${probe.engineName} | NNUE: ${probe.nnueLoaded ? `ACTIVE (${probe.evalFile || "loaded"}, w=${probe.nnueWeight})` : "OFF (HCE)"}`,
        );
      } else {
        console.warn(`Warning: engine binary not found at ${probe.enginePath}`);
      }
    })
    .catch(() => {});
});

setInterval(() => {
  const cutoff = Date.now() - 15 * 60 * 1000;
  for (const [id, session] of sessions) {
    if (session.lastActive < cutoff && !session.busy) {
      session.destroy();
      sessions.delete(id);
    }
  }
}, 60_000).unref();

for (const signal of ["SIGINT", "SIGTERM"]) {
  process.on(signal, () => {
    for (const session of sessions.values()) session.destroy();
    server.close(() => process.exit(0));
    setTimeout(() => process.exit(0), 800).unref();
  });
}
