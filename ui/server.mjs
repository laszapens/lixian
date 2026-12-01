import http from "node:http";
import fs from "node:fs";
import path from "node:path";
import { spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { fileURLToPath } from "node:url";
import { Chess } from "./public/vendor/chess.mjs";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(__dirname, "..");
const PUBLIC = path.join(__dirname, "public");
const ENGINE = process.env.LIXIAN_ENGINE || path.join(ROOT, "lixian");
const HOST = process.env.HOST || "127.0.0.1";
const PORT = Number(process.env.PORT || 18987);
const MAX_SESSIONS = Number(process.env.MAX_SESSIONS || 8);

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
  constructor() {
    this.proc = spawn(ENGINE, [], {
      cwd: ROOT,
      stdio: ["pipe", "pipe", "pipe"],
    });
    this.stdoutBuffer = "";
    this.info = null;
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

    const ready = new Promise((resolve, reject) => {
      this.pendingReady = { resolve, reject };
    });
    this.send("isready");
    await withTimeout(ready, 4000, "engine did not become ready");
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
        Math.max(12000, movetime * 8 + 4000),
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

  quit() {
    if (!this.alive) return;
    try {
      this.send("quit");
    } catch {
      // Already gone.
    }
    setTimeout(() => {
      if (this.alive) this.proc.kill("SIGKILL");
    }, 600).unref();
  }
}

function judgeGame(chess, humanColor) {
  if (chess.in_checkmate()) {
    const winner = chess.turn() === "w" ? "black" : "white";
    return {
      winner,
      reason: "checkmate",
      humanWin: winner === humanColor,
      text: winner === humanColor ? "你将死了离弦" : "离弦将死了你",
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

function evaluateForDisplay(info, engineColor, fen, result) {
  if (result) {
    const whiteWin =
      result.winner === "white" ? 100 : result.winner === "black" ? 0 : 50;
    return {
      cpWhite: null,
      mateWhite: null,
      whiteWinPct: whiteWin,
      engineWinPct: engineColor === "white" ? whiteWin : 100 - whiteWin,
      depth: null,
      nodes: null,
      nps: null,
      pvSan: [],
      final: true,
    };
  }
  if (!info || (info.cp == null && info.mate == null)) {
    return {
      cpWhite: null,
      mateWhite: null,
      whiteWinPct: 50,
      engineWinPct: 50,
      depth: info?.depth ?? null,
      nodes: info?.nodes ?? null,
      nps: info?.nps ?? null,
      pvSan: [],
      book: false,
      final: false,
    };
  }

  let cpWhite = null;
  let mateWhite = null;
  let whiteWinPct = 50;
  if (info.mate != null) {
    mateWhite = engineColor === "white" ? info.mate : -info.mate;
    whiteWinPct = mateWhite > 0 ? 100 : 0;
  } else if (info.cp != null) {
    cpWhite = engineColor === "white" ? info.cp : -info.cp;
    whiteWinPct = 100 / (1 + Math.pow(10, -cpWhite / 400));
  }

  let pvSan = [];
  if (info.pv) {
    const board = new Chess(fen);
    for (const uci of info.pv.split(/\s+/).slice(0, 12)) {
      const move = uciToMove(uci);
      if (!move) break;
      const applied = board.move(move);
      if (!applied) break;
      pvSan.push(applied.san);
    }
  }

  return {
    cpWhite,
    mateWhite,
    whiteWinPct,
    engineWinPct: engineColor === "white" ? whiteWinPct : 100 - whiteWinPct,
    depth: info.depth ?? null,
    seldepth: info.seldepth ?? null,
    nodes: info.nodes ?? null,
    nps: info.nps ?? null,
    pvSan,
    book: info.depth != null && info.depth <= 1 && info.nodes != null && info.nodes <= 1,
    final: false,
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
    this.engine = new UciEngine();
    this.engineInfo = null;
    this.lastSearchFen = null;
    this.lastMove = null;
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
      threads: 2,
      hash: 256,
      aggression: this.options.aggression,
      contempt: this.options.contempt,
      book: this.options.book,
    });
    if (this.chess.turn() !== this.humanColor[0]) {
      await this.engineTurn();
    }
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
      this.lastMove = {
        from: applied.from,
        to: applied.to,
        promotion: applied.promotion || null,
        uci: moveToUci(applied),
        color: this.engineColor,
      };
      this.result = judgeGame(this.chess, this.humanColor);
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
    this.lastMove = {
      from: applied.from,
      to: applied.to,
      promotion: applied.promotion || null,
      uci: moveToUci(applied),
      color: this.humanColor,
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
    const history = this.chess.history({ verbose: true });
    const last = history[history.length - 1] || null;
    this.lastMove = last
      ? {
          from: last.from,
          to: last.to,
          promotion: last.promotion || null,
          uci: moveToUci(last),
          color: last.color === "w" ? "white" : "black",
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
        id: this.id, createdAt: this.createdAt, updatedAt: Date.now(),
        fen: this.chess.fen(), humanColor: this.humanColor,
        options: this.options, result: this.result,
        moves: this.chess.history({ verbose: true }).map(moveToUci),
        engine: ENGINE,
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
    }));
    const evalInfo = evaluateForDisplay(
      this.engineInfo,
      this.engineColor,
      this.lastSearchFen || this.chess.fen(),
      this.result,
    );
    return {
      id: this.id,
      fen: this.chess.fen(),
      humanColor: this.humanColor,
      engineColor: this.engineColor,
      turn: this.chess.turn() === "w" ? "white" : "black",
      history,
      lastMove: this.lastMove,
      result: this.result,
      gameOver: Boolean(this.result),
      eval: evalInfo,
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
    contempt: Math.round(clamp(input.contempt, -50, 100, 0)),
    book: input.book !== false,
  };
}

async function handleApi(req, res) {
  const url = new URL(req.url, `http://${req.headers.host || "127.0.0.1"}`);
  const route = url.pathname;

  if (req.method === "GET" && route === "/api/health") {
    return sendJson(res, 200, {
      ok: true,
      engine: ENGINE,
      sessions: sessions.size,
      uptime: Math.round(process.uptime()),
    });
  }

  if (req.method !== "POST") {
    return sendJson(res, 405, { error: "method not allowed" });
  }

  const body = await readBody(req);

  if (route === "/api/new") {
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

server.requestTimeout = 120_000;
server.listen(PORT, HOST, () => {
  console.log(`Lixian UI: http://${HOST}:${PORT}`);
  console.log(`Engine: ${ENGINE}`);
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
