import { Chess } from "/vendor/chess.mjs";

const $ = (selector) => document.querySelector(selector);

const FILES = "abcdefgh";
const WHITE_GLYPHS = { p: "♙", n: "♘", b: "♗", r: "♖", q: "♕", k: "♔" };
const BLACK_GLYPHS = { p: "♟", n: "♞", b: "♝", r: "♜", q: "♛", k: "♚" };
const PIECE_NAMES = { p: "兵", n: "马", b: "象", r: "车", q: "后", k: "王" };
const COLOR_NAMES = { white: "白方", black: "黑方" };
const REASON_NAMES = {
  checkmate: "将死",
  stalemate: "逼和",
  repetition: "三次重复",
  material: "子力不足",
  "fifty-move": "五十回合",
  resign: "认输",
  "no-move": "无合法着法",
  "engine-error": "引擎异常",
};

const DEFAULTS = {
  humanColor: "white",
  movetime: 1000,
  aggression: 140,
  book: true,
};

function readStorage(key, fallback) {
  try {
    const raw = localStorage.getItem(key);
    if (!raw) return { ...fallback };
    return { ...fallback, ...JSON.parse(raw) };
  } catch {
    return { ...fallback };
  }
}

function writeStorage(key, value) {
  try {
    localStorage.setItem(key, JSON.stringify(value));
  } catch {
    // Storage can be unavailable in private mode.
  }
}

const settings = readStorage("lixian-ui-settings-v1", DEFAULTS);
let score = readStorage("lixian-ui-score-v1", { you: 0, engine: 0, draws: 0 });
const recordedGames = new Set();

// Board orientation is a view preference: it must survive server state syncs
// and never change the colour you are actually playing.
const view = readStorage("lixian-ui-view-v1", { flip: "auto" });

function preferredOrientation(humanColor) {
  if (view.flip === "white" || view.flip === "black") return view.flip;
  return humanColor === "black" ? "black" : "white";
}

const state = {
  sessionId: null,
  chess: new Chess(),
  humanColor: settings.humanColor === "black" ? "black" : "white",
  engineColor: settings.humanColor === "black" ? "white" : "black",
  orientation: "white",
  busy: false,
  selected: null,
  legal: [],
  lastMove: null,
  history: [],
  result: null,
  gameOver: false,
  evalInfo: null,
  canUndo: false,
  serverOnline: false,
  pendingPromotion: null,
};

const boardEl = $("#board");
const thinkingEl = $("#thinking");
const promotionEl = $("#promotion");
const statusEl = $("#status");
const toastEl = $("#toast");
const serverStatusEl = $("#serverStatus");
const engineWinEl = $("#engineWin");
const humanWinEl = $("#humanWin");
const whitePctLabel = $("#whitePctLabel");
const blackPctLabel = $("#blackPctLabel");
const whiteFillEl = $("#whiteFill");
const evalTextEl = $("#evalText");
const evalMetaEl = $("#evalMeta");
const depthEl = $("#depth");
const nodesEl = $("#nodes");
const pvEl = $("#pv");
const moveListEl = $("#moveList");
const scoreboardEl = $("#scoreboard");
const undoBtn = $("#undoBtn");
const resignBtn = $("#resignBtn");
const newGameBtn = $("#newGame");
const newGameTopBtn = $("#newGameTop");
const settingsHintEl = $("#settingsHint");
const timeRange = $("#timeRange");
const timeOut = $("#timeOut");
const aggrRange = $("#aggrRange");
const aggrOut = $("#aggrOut");
const bookToggle = $("#bookToggle");
const flipBtn = $("#flipBtn");

function colorName(color) {
  return COLOR_NAMES[color] || color;
}

function humanColorCode() {
  return state.humanColor === "white" ? "w" : "b";
}

function findKing(color) {
  const code = color === "white" ? "w" : "b";
  for (let rank = 1; rank <= 8; rank += 1) {
    for (const file of FILES) {
      const piece = state.chess.get(file + rank);
      if (piece && piece.type === "k" && piece.color === code) {
        return file + rank;
      }
    }
  }
  return null;
}

function renderBoard() {
  const flipped = state.orientation === "black";
  const board = state.chess.board();
  const rows = flipped ? [...board].reverse().map((row) => [...row].reverse()) : board;
  const legalSet = new Set(state.legal);
  const checkedKing = state.chess.in_check() ? findKing(state.chess.turn() === "w" ? "white" : "black") : null;

  boardEl.textContent = "";
  boardEl.setAttribute("aria-busy", state.busy ? "true" : "false");

  rows.forEach((row, displayRank) => {
    row.forEach((piece, displayFile) => {
      const file = flipped ? FILES[7 - displayFile] : FILES[displayFile];
      const rank = flipped ? displayRank + 1 : 8 - displayRank;
      const square = `${file}${rank}`;
      const fileIndex = FILES.indexOf(file);
      const isDark = (fileIndex + (rank - 1)) % 2 === 0;

      const button = document.createElement("button");
      button.type = "button";
      button.className = `sq ${isDark ? "dark" : "light"}`;
      button.dataset.square = square;
      button.setAttribute("role", "gridcell");
      button.setAttribute("aria-label", `${square}${piece ? ` ${colorName(piece.color === "w" ? "white" : "black")}${PIECE_NAMES[piece.type]}` : " 空"}`);

      if (state.lastMove && (square === state.lastMove.from || square === state.lastMove.to)) {
        button.classList.add("last");
      }
      if (state.selected === square) {
        button.classList.add("selected");
        button.setAttribute("aria-selected", "true");
      }
      if (legalSet.has(square)) {
        button.classList.add("legal");
        if (state.chess.get(square)) button.classList.add("capture");
      }
      if (checkedKing === square) button.classList.add("check");

      if (displayRank === 7) {
        const fileCoord = document.createElement("span");
        fileCoord.className = "coord coord-file";
        fileCoord.textContent = file;
        button.append(fileCoord);
      }
      if (displayFile === 0) {
        const rankCoord = document.createElement("span");
        rankCoord.className = "coord coord-rank";
        rankCoord.textContent = String(rank);
        button.append(rankCoord);
      }

      if (piece) {
        const glyph = document.createElement("span");
        glyph.className = `piece ${piece.color === "w" ? "w" : "b"}`;
        glyph.textContent = (piece.color === "w" ? WHITE_GLYPHS : BLACK_GLYPHS)[piece.type];
        button.append(glyph);
      }
      boardEl.append(button);
    });
  });
}

function renderPlayers() {
  const you = state.humanColor;
  const engine = you === "white" ? "black" : "white";
  // Strips follow the visible board: whatever colour sits at the top of the
  // board belongs to the top strip.
  const humanOnTop = state.orientation !== you;
  const top = humanOnTop
    ? { name: "你", sub: `${colorName(you)} · 人类`, dot: you, tag: "你", you: true }
    : { name: "离弦", sub: `${colorName(engine)} · 引擎`, dot: engine, tag: state.busy ? "计算中" : "LIXIAN", you: false };
  const bottom = humanOnTop
    ? { name: "离弦", sub: `${colorName(engine)} · 引擎`, dot: engine, tag: state.busy ? "计算中" : "LIXIAN", you: false }
    : { name: "你", sub: `${colorName(you)} · 人类`, dot: you, tag: "你", you: true };

  $("#topName").textContent = top.name;
  $("#topSub").textContent = top.sub;
  $("#topDot").className = `color-dot ${top.dot}`;
  $("#topTag").textContent = top.tag;
  $("#topTag").className = top.you ? "tag tag-you" : "tag";
  $("#bottomName").textContent = bottom.name;
  $("#bottomSub").textContent = bottom.sub;
  $("#bottomDot").className = `color-dot ${bottom.dot}`;
  $("#bottomTag").textContent = bottom.tag;
  $("#bottomTag").className = bottom.you ? "tag tag-you" : "tag";
}

function flipBoard(announce = true) {
  const next = state.orientation === "white" ? "black" : "white";
  state.orientation = next;
  view.flip = next;
  writeStorage("lixian-ui-view-v1", view);
  state.selected = null;
  state.legal = [];
  renderBoard();
  renderPlayers();
  boardEl.classList.remove("flipping");
  void boardEl.offsetWidth;
  boardEl.classList.add("flipping");
  if (announce) toast(next === "white" ? "棋盘已翻转 · 白方在下" : "棋盘已翻转 · 黑方在下");
}

function renderThinking() {
  thinkingEl.classList.toggle("hidden", !state.busy);
  newGameBtn.disabled = state.busy;
  newGameTopBtn.disabled = state.busy;
}

function renderStatus() {
  statusEl.className = "status";
  if (!state.sessionId) {
    statusEl.textContent = state.serverOnline
      ? "选择颜色，开始新对局"
      : "引擎服务未连接：先运行 node ui/server.mjs";
    return;
  }
  if (state.gameOver && state.result) {
    if (state.result.humanWin === true) statusEl.classList.add("win");
    else if (state.result.humanWin === false) statusEl.classList.add("lose");
    else statusEl.classList.add("draw");
    const reason = REASON_NAMES[state.result.reason] || state.result.reason || "";
    statusEl.innerHTML = "";
    const strong = document.createElement("strong");
    strong.textContent = state.result.text || "对局结束";
    statusEl.append(strong);
    if (reason) statusEl.append(` · ${reason}`);
    return;
  }
  if (state.busy) {
    statusEl.classList.add("engine-turn");
    statusEl.textContent = "离弦正在计算…";
    return;
  }
  if (state.chess.turn() === humanColorCode()) {
    statusEl.classList.add("your-turn");
    statusEl.textContent = state.chess.in_check() ? "轮到你走 · 将军" : "轮到你走";
  } else {
    statusEl.classList.add("engine-turn");
    statusEl.textContent = "离弦回合";
  }
}

function formatNodes(nodes) {
  if (nodes == null) return "—";
  if (nodes >= 1_000_000) return `${(nodes / 1_000_000).toFixed(2)}M`;
  if (nodes >= 1_000) return `${(nodes / 1_000).toFixed(1)}k`;
  return String(nodes);
}

function evalLabel(evalInfo) {
  if (!evalInfo) return "—";
  if (evalInfo.mateWhite != null) {
    return evalInfo.mateWhite > 0 ? `M${evalInfo.mateWhite}` : `-M${Math.abs(evalInfo.mateWhite)}`;
  }
  if (evalInfo.cpWhite != null) {
    const value = evalInfo.cpWhite / 100;
    return `${value >= 0 ? "+" : ""}${value.toFixed(2)}`;
  }
  return "—";
}

function renderEval() {
  const info = state.evalInfo;
  let enginePct = 50;
  let humanPct = 50;
  let whitePct = 50;

  if (state.gameOver && state.result) {
    whitePct = state.result.winner === "white" ? 100 : state.result.winner === "black" ? 0 : 50;
    enginePct = state.engineColor === "white" ? whitePct : 100 - whitePct;
    humanPct = 100 - enginePct;
  } else if (info) {
    enginePct = Math.max(0, Math.min(100, Math.round(info.engineWinPct ?? 50)));
    humanPct = 100 - enginePct;
    whitePct = Math.max(0, Math.min(100, info.whiteWinPct ?? 50));
  }

  engineWinEl.innerHTML = `${enginePct}<span>%</span>`;
  humanWinEl.innerHTML = `${humanPct}<span>%</span>`;
  whiteFillEl.style.width = `${whitePct}%`;
  whitePctLabel.textContent = `白方 ${Math.round(whitePct)}%`;
  blackPctLabel.textContent = `黑方 ${100 - Math.round(whitePct)}%`;
  document.querySelector(".eval-bar").setAttribute(
    "aria-label",
    `白方胜率 ${Math.round(whitePct)}%，黑方胜率 ${100 - Math.round(whitePct)}%`,
  );

  if (state.gameOver) {
    evalTextEl.textContent = "终局";
    evalMetaEl.textContent = state.result?.text || "对局结束";
    depthEl.textContent = "—";
    nodesEl.textContent = "—";
    pvEl.textContent = "—";
    return;
  }

  evalTextEl.textContent = evalLabel(info);
  evalMetaEl.textContent = info ? `白方视角 · 估算得分率 ${Math.round(whitePct)}%` : "等待引擎评估";
  if (info?.book) {
    evalMetaEl.textContent = "开局库选着 · 尚未进入搜索评估";
    depthEl.textContent = "—";
    nodesEl.textContent = "—";
    pvEl.textContent = info.pvSan?.length ? `开局库：${info.pvSan.join(" ")}` : "开局库选着";
  } else {
    depthEl.textContent = info?.depth ?? "—";
    nodesEl.textContent = formatNodes(info?.nodes);
    pvEl.textContent = info?.pvSan?.length ? info.pvSan.join(" ") : "—";
  }
}

function renderMoves() {
  moveListEl.textContent = "";
  if (!state.history.length) {
    const empty = document.createElement("div");
    empty.className = "move empty";
    empty.textContent = "还没有走子";
    moveListEl.append(empty);
    return;
  }

  for (let index = 0; index < state.history.length; index += 2) {
    const row = document.createElement("div");
    row.className = "move-row";

    const number = document.createElement("span");
    number.className = "move-num";
    number.textContent = `${Math.floor(index / 2) + 1}.`;
    row.append(number);

    for (const offset of [0, 1]) {
      const moveIndex = index + offset;
      const move = state.history[moveIndex];
      const cell = document.createElement("span");
      cell.className = "move";
      if (move) {
        cell.textContent = move.san;
        if (moveIndex === state.history.length - 1) cell.classList.add("last");
      } else {
        cell.classList.add("empty");
        cell.textContent = "—";
      }
      row.append(cell);
    }
    moveListEl.append(row);
  }
  moveListEl.scrollTop = moveListEl.scrollHeight;
}

function renderScoreboard() {
  const draws = score.draws ? ` · 和 ${score.draws}` : "";
  scoreboardEl.textContent = `你 ${score.you} : ${score.engine} 离弦${draws}`;
}

function renderControls() {
  const hasSession = Boolean(state.sessionId);
  undoBtn.disabled = !hasSession || state.busy || state.gameOver || !state.canUndo;
  resignBtn.disabled = !hasSession || state.busy || state.gameOver;
  newGameBtn.disabled = state.busy;
  newGameTopBtn.disabled = state.busy;
  if (!state.sessionId) {
    settingsHintEl.textContent = "点“开始新对局”生效";
  } else if (settings.humanColor === "random") {
    settingsHintEl.textContent = `本局你执${colorName(state.humanColor)}`;
  } else {
    settingsHintEl.textContent = "设置应用于下一局";
  }
}

function renderAll() {
  renderBoard();
  renderPlayers();
  renderThinking();
  renderStatus();
  renderEval();
  renderMoves();
  renderScoreboard();
  renderControls();
}

function recordResult(data) {
  if (!data.gameOver || !data.id || recordedGames.has(data.id)) return;
  recordedGames.add(data.id);
  if (data.result?.humanWin === true) score.you += 1;
  else if (data.result?.humanWin === false) score.engine += 1;
  else score.draws += 1;
  writeStorage("lixian-ui-score-v1", score);
  renderScoreboard();
}

function applyState(data) {
  state.sessionId = data.id;
  state.chess = new Chess(data.fen);
  state.humanColor = data.humanColor;
  state.engineColor = data.engineColor || (data.humanColor === "white" ? "black" : "white");
  state.orientation = preferredOrientation(data.humanColor);
  state.busy = Boolean(data.busy);
  state.lastMove = data.lastMove || null;
  state.history = Array.isArray(data.history) ? data.history : [];
  state.result = data.result || null;
  state.gameOver = Boolean(data.gameOver);
  state.evalInfo = data.eval || null;
  state.canUndo = Boolean(data.canUndo);
  state.selected = null;
  state.legal = [];
  state.pendingPromotion = null;
  promotionEl.classList.add("hidden");
  renderAll();
  recordResult(data);
}

function selectSquare(square) {
  state.selected = square;
  const moves = state.chess.moves({ square, verbose: true });
  state.legal = [...new Set(moves.map((move) => move.to))];
  renderBoard();
}

function clearSelection(render = true) {
  state.selected = null;
  state.legal = [];
  if (render) renderBoard();
}

function onSquare(square) {
  if (state.busy || state.gameOver || !state.sessionId) return;
  if (state.chess.turn() !== humanColorCode()) return;

  const piece = state.chess.get(square);
  const selected = state.selected;

  if (selected) {
    if (selected === square) {
      clearSelection();
      return;
    }
    const moves = state.chess
      .moves({ square: selected, verbose: true })
      .filter((move) => move.to === square);
    if (moves.length) {
      if (moves.some((move) => move.promotion)) {
        state.pendingPromotion = { from: selected, to: square };
        clearSelection(false);
        promotionEl.classList.remove("hidden");
        promotionEl.querySelector('[data-piece="q"]')?.focus();
        renderBoard();
        return;
      }
      sendMove(`${selected}${square}`);
      return;
    }
  }

  if (piece && piece.color === humanColorCode()) {
    selectSquare(square);
  } else {
    clearSelection();
  }
}

async function api(path, body) {
  const response = await fetch(path, {
    method: "POST",
    headers: { "content-type": "application/json" },
    body: JSON.stringify(body),
  });
  const data = await response.json().catch(() => ({ error: `服务返回异常 (${response.status})` }));
  if (!response.ok) throw new Error(data.error || `请求失败 (${response.status})`);
  return data;
}

function toast(message) {
  toastEl.textContent = message;
  toastEl.classList.remove("hidden");
  requestAnimationFrame(() => toastEl.classList.add("show"));
  clearTimeout(toast.timer);
  toast.timer = setTimeout(() => {
    toastEl.classList.remove("show");
    setTimeout(() => toastEl.classList.add("hidden"), 180);
  }, 3600);
}

async function resync() {
  if (!state.sessionId) {
    state.busy = false;
    renderAll();
    return;
  }
  try {
    const data = await api("/api/state", { id: state.sessionId });
    applyState(data);
  } catch {
    state.busy = false;
    renderAll();
  }
}

async function sendMove(uci) {
  if (!state.sessionId || state.busy) return;
  state.pendingPromotion = null;
  promotionEl.classList.add("hidden");
  clearSelection(false);
  state.busy = true;
  renderAll();
  try {
    const data = await api("/api/move", { id: state.sessionId, move: uci });
    applyState(data);
  } catch (error) {
    toast(error.message);
    await resync();
  }
}

async function newGame() {
  if (state.busy) return;
  settings.movetime = Number(timeRange.value);
  settings.aggression = Number(aggrRange.value);
  settings.book = bookToggle.checked;
  writeStorage("lixian-ui-settings-v1", settings);

  const oldSession = state.sessionId;
  state.sessionId = null;
  state.busy = true;
  state.selected = null;
  state.legal = [];
  state.result = null;
  state.gameOver = false;
  state.evalInfo = null;
  state.history = [];
  state.lastMove = null;
  state.canUndo = false;
  renderAll();

  if (oldSession) {
    fetch("/api/close", {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify({ id: oldSession }),
    }).catch(() => {});
  }

  try {
    const data = await api("/api/new", {
      humanColor: settings.humanColor,
      movetime: settings.movetime,
      aggression: settings.aggression,
      book: settings.book,
    });
    applyState(data);
    if (settings.humanColor === "random") {
      toast(`本局你执${colorName(data.humanColor)}`);
    }
  } catch (error) {
    state.busy = false;
    renderAll();
    toast(error.message);
  }
}

async function undo() {
  if (!state.sessionId || state.busy) return;
  try {
    const data = await api("/api/undo", { id: state.sessionId });
    applyState(data);
  } catch (error) {
    toast(error.message);
  }
}

async function resign() {
  if (!state.sessionId || state.busy || state.gameOver) return;
  if (!window.confirm("确定认输？")) return;
  try {
    const data = await api("/api/resign", { id: state.sessionId });
    applyState(data);
  } catch (error) {
    toast(error.message);
  }
}

function applySettingsToUI() {
  document.querySelectorAll("#colorChoice button").forEach((button) => {
    button.classList.toggle("active", button.dataset.color === settings.humanColor);
  });
  timeRange.value = String(settings.movetime);
  timeOut.textContent = `${settings.movetime} ms`;
  aggrRange.value = String(settings.aggression);
  aggrOut.textContent = String(settings.aggression);
  bookToggle.checked = Boolean(settings.book);
}

function bindEvents() {
  boardEl.addEventListener("click", (event) => {
    const square = event.target.closest(".sq")?.dataset.square;
    if (square) onSquare(square);
  });

  document.querySelectorAll("#colorChoice button").forEach((button) => {
    button.addEventListener("click", () => {
      settings.humanColor = button.dataset.color;
      writeStorage("lixian-ui-settings-v1", settings);
      document.querySelectorAll("#colorChoice button").forEach((item) => {
        item.classList.toggle("active", item === button);
      });
      settingsHintEl.textContent = "点“开始新对局”生效";
    });
  });

  timeRange.addEventListener("input", () => {
    settings.movetime = Number(timeRange.value);
    timeOut.textContent = `${settings.movetime} ms`;
    writeStorage("lixian-ui-settings-v1", settings);
  });
  aggrRange.addEventListener("input", () => {
    settings.aggression = Number(aggrRange.value);
    aggrOut.textContent = String(settings.aggression);
    writeStorage("lixian-ui-settings-v1", settings);
  });
  bookToggle.addEventListener("change", () => {
    settings.book = bookToggle.checked;
    writeStorage("lixian-ui-settings-v1", settings);
  });

  newGameBtn.addEventListener("click", newGame);
  newGameTopBtn.addEventListener("click", newGame);
  undoBtn.addEventListener("click", undo);
  resignBtn.addEventListener("click", resign);
  flipBtn.addEventListener("click", () => flipBoard());

  promotionEl.querySelectorAll("[data-piece]").forEach((button) => {
    button.addEventListener("click", () => {
      const pending = state.pendingPromotion;
      if (!pending) return;
      const piece = button.dataset.piece;
      state.pendingPromotion = null;
      promotionEl.classList.add("hidden");
      sendMove(`${pending.from}${pending.to}${piece}`);
    });
  });
  $("#promoCancel").addEventListener("click", () => {
    state.pendingPromotion = null;
    promotionEl.classList.add("hidden");
    clearSelection();
  });

  document.addEventListener("keydown", (event) => {
    if (event.key === "Escape" && !promotionEl.classList.contains("hidden")) {
      state.pendingPromotion = null;
      promotionEl.classList.add("hidden");
      clearSelection();
      return;
    }
    const typing = /^(INPUT|TEXTAREA|SELECT)$/.test(event.target?.tagName || "");
    if (!typing && !event.ctrlKey && !event.metaKey && !event.altKey && event.key.toLowerCase() === "f") {
      event.preventDefault();
      flipBoard();
    }
  });

  window.addEventListener("beforeunload", () => {
    if (!state.sessionId) return;
    fetch("/api/close", {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify({ id: state.sessionId }),
      keepalive: true,
    }).catch(() => {});
  });
}

async function checkServer() {
  try {
    const response = await fetch("/api/health", { cache: "no-store" });
    if (!response.ok) throw new Error("offline");
    state.serverOnline = true;
    serverStatusEl.textContent = "本机引擎在线";
    serverStatusEl.classList.add("online");
    serverStatusEl.classList.remove("offline");
    return true;
  } catch {
    state.serverOnline = false;
    serverStatusEl.textContent = "引擎服务未连接";
    serverStatusEl.classList.add("offline");
    serverStatusEl.classList.remove("online");
    return false;
  }
}

function normalizeSettings() {
  if (!["white", "black", "random"].includes(settings.humanColor)) settings.humanColor = "white";
  settings.movetime = Math.min(5000, Math.max(100, Number(settings.movetime) || 1000));
  settings.aggression = Math.min(220, Math.max(80, Number(settings.aggression) || 140));
  settings.book = settings.book !== false;
  if (!["auto", "white", "black"].includes(view.flip)) view.flip = "auto";
  score.you = Number(score.you) || 0;
  score.engine = Number(score.engine) || 0;
  score.draws = Number(score.draws) || 0;
}

async function init() {
  normalizeSettings();
  applySettingsToUI();
  bindEvents();
  state.orientation = preferredOrientation(state.humanColor);
  state.chess = new Chess();
  renderAll();

  const online = await checkServer();
  if (online) {
    await newGame();
  } else {
    toast("无法连接引擎。请运行：node ui/server.mjs");
  }
}

init();
