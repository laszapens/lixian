import { Chess } from "/vendor/chess.mjs";
import { getPieceSvg } from "/pieces.js";
import { soundEngine } from "/audio.js";
import { AtmosphereCanvas, computeMood } from "/atmosphere.js";

const $ = (selector) => document.querySelector(selector);

const FILES = "abcdefgh";
const PIECE_NAMES = { p: "兵", n: "马", b: "象", r: "车", q: "后", k: "王" };
const COLOR_NAMES = { white: "白方", black: "黑方" };
const REASON_NAMES = {
  checkmate: "绝杀",
  stalemate: "逼和",
  repetition: "三次重复",
  material: "子力不足",
  "fifty-move": "五十回合",
  resign: "认输",
  "no-move": "无合法着法",
  "engine-error": "引擎异常",
};

const AGGR_PRESETS = {
  100: "纯粹最强",
  120: "均衡锋利",
  140: "侵略如火",
  160: "疯魔弃子",
};

const DEFAULT_SETTINGS = {
  humanColor: "white",
  movetime: 1000,
  aggression: 140,
  threads: null, // auto-populated from server recommendedThreads on first boot
  book: true,
};

const DEFAULT_PREFS = {
  atmosphere: true,
  sound: true,
  showPvArrow: false,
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

const settings = readStorage("lixian-ui-settings-v2", DEFAULT_SETTINGS);
const hadSavedThreads = settings.threads != null;
const prefs = readStorage("lixian-ui-prefs-v2", DEFAULT_PREFS);
const score = readStorage("lixian-ui-score-v1", { you: 0, engine: 0, draws: 0 });
const recordedGames = new Set();

const reducedMotion = window.matchMedia("(prefers-reduced-motion: reduce)").matches;

const state = {
  sessionId: null,
  chess: new Chess(),
  pgn: "",
  humanColor: settings.humanColor === "black" ? "black" : "white",
  engineColor: settings.humanColor === "black" ? "white" : "black",
  orientation: "white",
  busy: false,
  selected: null,
  legal: [],
  legalCaptures: new Set(),
  lastMove: null,
  history: [],
  material: {
    white: 39,
    black: 39,
    diffWhite: 0,
    diffForEngine: 0,
    capturedByWhite: [],
    capturedByBlack: [],
  },
  tactical: null,
  inCheck: false,
  checkedColor: null,
  result: null,
  gameOver: false,
  evalInfo: null,
  engineMeta: null,
  healthMeta: null,
  canUndo: false,
  serverOnline: false,
  pendingPromotion: null,
  currentMood: "shadow",
};

// Pointer drag state
const drag = {
  active: false,
  started: false,
  from: null,
  piece: null,
  startX: 0,
  startY: 0,
  hoverSq: null,
  wasSelectedBefore: false,
};

// DOM References
const atmoCanvasEl = $("#atmoCanvas");
const atmoToggleBtn = $("#atmosphereToggle");
const atmoStateText = $("#atmoStateText");
const soundToggleBtn = $("#soundToggle");
const soundStateText = $("#soundStateText");
const serverStatusEl = $("#serverStatus");
const moodTitleEl = $("#moodTitle");
const moodSubEl = $("#moodSub");
const moodMeterFillEl = $("#moodMeterFill");

const boardFrameEl = $("#boardFrame");
const boardEl = $("#board");
const boardArrowsEl = $("#boardArrows");
const fxLayerEl = $("#fxLayer");
const calloutEl = $("#callout");
const calloutTextEl = $("#calloutText");
const thinkingEl = $("#thinking");
const promotionEl = $("#promotion");
const dragGhostEl = $("#dragGhost");
const statusEl = $("#status");
const toastEl = $("#toast");

const engineBadgeEl = $("#engineBadge");
const engineWinEl = $("#engineWin");
const humanWinEl = $("#humanWin");
const whitePctLabel = $("#whitePctLabel");
const blackPctLabel = $("#blackPctLabel");
const whiteFillEl = $("#whiteFill");
const evalTextEl = $("#evalText");
const evalMetaEl = $("#evalMeta");
const depthEl = $("#depth");
const nodesEl = $("#nodes");
const npsEl = $("#nps");
const pvEl = $("#pv");
const pvArrowToggle = $("#pvArrowToggle");
const moveListEl = $("#moveList");
const scoreboardEl = $("#scoreboard");

const flipBtn = $("#flipBtn");
const undoBtn = $("#undoBtn");
const resignBtn = $("#resignBtn");
const copyPgnBtn = $("#copyPgnBtn");
const copyFenBtn = $("#copyFenBtn");
const newGameBtn = $("#newGame");
const newGameTopBtn = $("#newGameTop");
const settingsHintEl = $("#settingsHint");
const timeRange = $("#timeRange");
const timeOut = $("#timeOut");
const aggrRange = $("#aggrRange");
const aggrOut = $("#aggrOut");
const threadsOut = $("#threadsOut");
const bookToggle = $("#bookToggle");

const atmoCanvas = new AtmosphereCanvas(atmoCanvasEl);

function colorName(color) {
  return COLOR_NAMES[color] || color;
}

function humanColorCode() {
  return state.humanColor === "white" ? "w" : "b";
}

function aggrLabel(val) {
  if (AGGR_PRESETS[val]) return AGGR_PRESETS[val];
  if (val < 100) return "沉稳厚实";
  if (val < 120) return "稳中求胜";
  if (val < 140) return "锐意进取";
  if (val < 160) return "烈焰压迫";
  return "极致狂攻";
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

function squareToGrid(square, orientation = state.orientation) {
  const fileIndex = FILES.indexOf(square[0]);
  const rank = Number(square[1]);
  const flipped = orientation === "black";
  return {
    col: flipped ? 7 - fileIndex : fileIndex,
    row: flipped ? rank - 1 : 8 - rank,
  };
}

function squareCenterPercent(square) {
  const { col, row } = squareToGrid(square);
  return {
    xPct: (col + 0.5) * 12.5,
    yPct: (row + 0.5) * 12.5,
  };
}

function formatNodes(nodes) {
  if (nodes == null) return "—";
  if (nodes >= 1_000_000) return `${(nodes / 1_000_000).toFixed(2)}M`;
  if (nodes >= 1_000) return `${(nodes / 1_000).toFixed(1)}k`;
  return String(nodes);
}

function formatNps(nps) {
  if (nps == null || nps <= 0) return "—";
  if (nps >= 1_000_000) return `${(nps / 1_000_000).toFixed(2)}M/s`;
  if (nps >= 1_000) return `${Math.round(nps / 1_000)}k/s`;
  return `${nps}/s`;
}

function evalLabel(evalInfo) {
  if (!evalInfo) return "—";
  if (evalInfo.mateWhite != null) {
    return evalInfo.mateWhite > 0
      ? `M${evalInfo.mateWhite}`
      : `-M${Math.abs(evalInfo.mateWhite)}`;
  }
  if (evalInfo.cpWhite != null) {
    const value = evalInfo.cpWhite / 100;
    return `${value >= 0 ? "+" : ""}${value.toFixed(2)}`;
  }
  return "—";
}

/* ==========================================================================
   Atmosphere Mode & Visual FX
   ========================================================================== */

function applyPrefsToUI() {
  document.documentElement.dataset.atmosphere = prefs.atmosphere ? "on" : "off";
  atmoToggleBtn.classList.toggle("active", Boolean(prefs.atmosphere));
  atmoToggleBtn.setAttribute("aria-pressed", String(Boolean(prefs.atmosphere)));
  atmoStateText.textContent = prefs.atmosphere ? "开" : "关";

  soundToggleBtn.classList.toggle("active", Boolean(prefs.sound));
  soundToggleBtn.setAttribute("aria-pressed", String(Boolean(prefs.sound)));
  soundStateText.textContent = prefs.sound ? "开" : "关";
  soundEngine.setEnabled(prefs.sound);

  pvArrowToggle.checked = Boolean(prefs.showPvArrow);
  atmoCanvas.setEnabled(prefs.atmosphere);
}

function renderAtmosphere() {
  const mood = computeMood({
    evalInfo: state.evalInfo,
    tactical: state.tactical,
    gameOver: state.gameOver,
    result: state.result,
    inCheck: state.inCheck,
    checkedColor: state.checkedColor,
    humanColor: state.humanColor,
    historyLen: state.history.length,
  });

  state.currentMood = mood.key;
  document.documentElement.dataset.mood = mood.key;
  moodTitleEl.textContent = mood.title;
  moodSubEl.textContent = mood.sub;
  moodMeterFillEl.style.width = `${mood.intensity}%`;
  atmoCanvas.setMood(mood.key);
}

function triggerBoardTremor() {
  if (!prefs.atmosphere || reducedMotion) return;
  boardFrameEl.classList.remove("tremor");
  void boardFrameEl.offsetWidth;
  boardFrameEl.classList.add("tremor");
  clearTimeout(triggerBoardTremor.timer);
  triggerBoardTremor.timer = setTimeout(() => {
    boardFrameEl.classList.remove("tremor");
  }, 260);
}

function triggerShockwave(square, variant = "crimson") {
  if (!prefs.atmosphere || reducedMotion || !square) return;
  const { xPct, yPct } = squareCenterPercent(square);
  const ring = document.createElement("div");
  ring.className = `shockwave${variant === "gold" ? " gold" : variant === "jade" ? " jade" : ""}`;
  ring.style.left = `${xPct}%`;
  ring.style.top = `${yPct}%`;
  ring.style.width = "12.5%";
  ring.style.height = "12.5%";
  fxLayerEl.append(ring);
  setTimeout(() => ring.remove(), 660);
}

function triggerCallout(text, variant = "crimson") {
  if (!prefs.atmosphere || reducedMotion || !text) return;
  calloutTextEl.textContent = text;
  calloutEl.className = "callout";
  if (variant === "gold") calloutEl.classList.add("gold");
  if (variant === "jade") calloutEl.classList.add("jade");
  void calloutEl.offsetWidth;
  calloutEl.classList.add("animate");
  clearTimeout(triggerCallout.timer);
  triggerCallout.timer = setTimeout(() => {
    calloutEl.classList.add("hidden");
    calloutEl.classList.remove("animate");
  }, 1220);
}

function triggerMoveEffects(moveInfo, { isEngineMove = false, result = null } = {}) {
  if (!moveInfo) return;

  // 1. Procedural Web Audio
  if (moveInfo.isCheckmate || result?.reason === "checkmate") {
    const humanWin = result ? result.humanWin === true : !isEngineMove;
    soundEngine.playCheckmate(humanWin);
  } else if (moveInfo.isSacrifice) {
    soundEngine.playCheckOrSacrifice(true);
  } else if (moveInfo.isCheck) {
    soundEngine.playCheckOrSacrifice(false);
  } else if (moveInfo.isCapture) {
    soundEngine.playCapture(Boolean(moveInfo.isHeavyCapture));
  } else if (moveInfo.isCastle) {
    soundEngine.playCastle();
  } else {
    soundEngine.playMove();
  }

  // 2. Atmosphere Visual Micro-Effects
  if (!prefs.atmosphere || reducedMotion) return;

  const targetKingSq = findKing(state.chess.turn() === "w" ? "white" : "black");

  if (moveInfo.isCheckmate || result?.reason === "checkmate") {
    const humanWin = result ? result.humanWin === true : !isEngineMove;
    triggerBoardTremor();
    triggerShockwave(targetKingSq || moveInfo.to, humanWin ? "jade" : "crimson");
    atmoCanvas.triggerBurst(humanWin ? "breakthrough" : "mate");
    triggerCallout(humanWin ? "破阵制胜!" : "绝杀!", humanWin ? "jade" : "crimson");
    return;
  }

  if (isEngineMove && moveInfo.isSacrifice) {
    triggerBoardTremor();
    triggerShockwave(moveInfo.to, "gold");
    atmoCanvas.triggerBurst("fire");
    triggerCallout("弃子争先!", "gold");
    return;
  }

  if (moveInfo.isCheck) {
    triggerBoardTremor();
    triggerShockwave(targetKingSq || moveInfo.to, isEngineMove ? "crimson" : "jade");
    atmoCanvas.triggerBurst(isEngineMove ? "fire" : "breakthrough");
    triggerCallout("将军!", isEngineMove ? "crimson" : "jade");
    return;
  }

  if (moveInfo.isHeavyCapture) {
    triggerBoardTremor();
    triggerShockwave(moveInfo.to, isEngineMove ? "crimson" : "gold");
    if (moveInfo.isQueenCapture || moveInfo.captured === "q") {
      atmoCanvas.triggerBurst(isEngineMove ? "fire" : "breakthrough");
      triggerCallout(isEngineMove ? "重创!" : "斩后!", isEngineMove ? "crimson" : "jade");
    }
  }
}

/* ==========================================================================
   Board Rendering, Smooth Piece Sliding & PV Arrow Overlay
   ========================================================================== */

function animatePieceSlide(fromSq, toSq, isCastle = false) {
  if (reducedMotion || !fromSq || !toSq) return;

  const slideOne = (src, dst) => {
    const srcEl = boardEl.querySelector(`.sq[data-square="${src}"]`);
    const dstEl = boardEl.querySelector(`.sq[data-square="${dst}"]`);
    const pieceWrap = dstEl?.querySelector(".piece-wrap");
    if (!srcEl || !dstEl || !pieceWrap) return;

    const srcRect = srcEl.getBoundingClientRect();
    const dstRect = dstEl.getBoundingClientRect();
    const dx = srcRect.left - dstRect.left;
    const dy = srcRect.top - dstRect.top;
    if (Math.abs(dx) < 1 && Math.abs(dy) < 1) return;

    pieceWrap.style.transform = `translate(${dx}px, ${dy}px)`;
    void pieceWrap.offsetWidth;
    pieceWrap.classList.add("sliding");
    pieceWrap.style.transform = "translate(0px, 0px)";
    setTimeout(() => {
      pieceWrap.classList.remove("sliding");
      pieceWrap.style.transform = "";
    }, 210);
  };

  slideOne(fromSq, toSq);

  if (isCastle) {
    const rank = toSq[1];
    if (toSq[0] === "g") slideOne(`h${rank}`, `f${rank}`);
    else if (toSq[0] === "c") slideOne(`a${rank}`, `d${rank}`);
  }
}

function renderArrows() {
  boardArrowsEl.innerHTML = "";
  if (!prefs.showPvArrow || state.gameOver || state.busy) return;
  const pvUci = state.evalInfo?.pvUci;
  if (!Array.isArray(pvUci) || pvUci.length < 2) return;

  // pvUci[0] was engine's move, pvUci[1] is predicted reply for human
  const candidate = pvUci[1];
  if (typeof candidate !== "string" || candidate.length < 4) return;
  const from = candidate.slice(0, 2);
  const to = candidate.slice(2, 4);

  // Confirm candidate is legal on current board
  const legalMoves = state.chess.moves({ square: from, verbose: true });
  if (!legalMoves.some((m) => m.to === to)) return;

  const a = squareToGrid(from);
  const b = squareToGrid(to);
  const x1 = a.col * 100 + 50;
  const y1 = a.row * 100 + 50;
  const x2 = b.col * 100 + 50;
  const y2 = b.row * 100 + 50;

  const dx = x2 - x1;
  const dy = y2 - y1;
  const len = Math.hypot(dx, dy);
  if (len < 10) return;

  const ux = dx / len;
  const uy = dy / len;
  const headLen = 28;
  const headHalf = 17;
  const shaftEndX = x2 - ux * (headLen - 4);
  const shaftEndY = y2 - uy * (headLen - 4);

  const p1x = x2;
  const p1y = y2;
  const p2x = x2 - ux * headLen - uy * headHalf;
  const p2y = y2 - uy * headLen + ux * headHalf;
  const p3x = x2 - ux * headLen + uy * headHalf;
  const p3y = y2 - uy * headLen - ux * headHalf;

  boardArrowsEl.innerHTML = `
    <line x1="${x1}" y1="${y1}" x2="${shaftEndX}" y2="${shaftEndY}"
      stroke="rgba(232, 186, 84, 0.72)" stroke-width="14" stroke-linecap="round" />
    <polygon points="${p1x},${p1y} ${p2x},${p2y} ${p3x},${p3y}"
      fill="rgba(232, 186, 84, 0.88)" />
  `;
}

function renderBoard() {
  const flipped = state.orientation === "black";
  const board = state.chess.board();
  const rows = flipped ? [...board].reverse().map((row) => [...row].reverse()) : board;
  const legalSet = new Set(state.legal);
  const inCheck = state.chess.in_check();
  const checkedKing = inCheck
    ? findKing(state.chess.turn() === "w" ? "white" : "black")
    : null;
  const humanKing = findKing(state.humanColor);
  const kingInDanger =
    prefs.atmosphere &&
    !state.gameOver &&
    (state.currentMood === "mate" ||
      (state.currentMood === "fire" && checkedKing === humanKing));

  const humanCanMove =
    !state.busy &&
    !state.gameOver &&
    Boolean(state.sessionId) &&
    state.chess.turn() === humanColorCode();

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
      button.setAttribute(
        "aria-label",
        `${square}${
          piece
            ? ` ${colorName(piece.color === "w" ? "white" : "black")}${PIECE_NAMES[piece.type]}`
            : " 空"
        }`,
      );

      if (piece && humanCanMove && piece.color === humanColorCode()) {
        button.classList.add("has-human-piece");
      }

      if (state.lastMove && (square === state.lastMove.from || square === state.lastMove.to)) {
        button.classList.add("last");
      }
      if (state.selected === square) {
        button.classList.add("selected");
        button.setAttribute("aria-selected", "true");
      }
      if (legalSet.has(square)) {
        button.classList.add("legal");
        if (state.chess.get(square) || state.legalCaptures.has(square)) {
          button.classList.add("capture");
        }
      }
      if (checkedKing === square) {
        button.classList.add("check");
      }
      if (kingInDanger && humanKing === square) {
        button.classList.add("king-danger");
      }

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
        const wrap = document.createElement("span");
        wrap.className = `piece-wrap ${piece.color}`;
        wrap.innerHTML = getPieceSvg(piece.color, piece.type);
        button.append(wrap);
      }
      boardEl.append(button);
    });
  });

  renderArrows();
}

function renderCaptures(container, pieceTypes, capturedColorCode) {
  container.innerHTML = "";
  if (!Array.isArray(pieceTypes) || !pieceTypes.length) return;
  for (const type of pieceTypes) {
    const icon = document.createElement("span");
    icon.className = "capture-icon";
    icon.innerHTML = getPieceSvg(capturedColorCode, type);
    container.append(icon);
  }
}

function renderPlayers() {
  const you = state.humanColor;
  const engine = state.engineColor;
  const humanOnTop = state.orientation !== you;
  const turnColor = state.chess.turn() === "w" ? "white" : "black";

  const nnueActive = state.engineMeta?.nnueLoaded ?? state.healthMeta?.nnueLoaded ?? false;
  const engineSub = `${colorName(engine)} · ${nnueActive ? "NNUE v3" : "引擎"}`;
  const humanSub = `${colorName(you)} · 人类`;

  const mat = state.material || {};
  const whiteLead = (mat.diffWhite || 0) > 0 ? `+${mat.diffWhite}` : "";
  const blackLead = (mat.diffWhite || 0) < 0 ? `+${Math.abs(mat.diffWhite)}` : "";

  const makeSide = (isHuman) => {
    const color = isHuman ? you : engine;
    const isTurn = !state.gameOver && turnColor === color;
    const captured = color === "white" ? mat.capturedByWhite || [] : mat.capturedByBlack || [];
    const capturedVictimCode = color === "white" ? "b" : "w";
    const lead = color === "white" ? whiteLead : blackLead;
    return {
      name: isHuman ? "你" : "离弦",
      sub: isHuman ? humanSub : engineSub,
      dot: color,
      tag: isHuman ? (isTurn ? "轮到你" : "你") : state.busy ? "演算中…" : "LIXIAN",
      tagClass: isHuman
        ? isTurn
          ? "tag tag-you active-turn"
          : "tag tag-you"
        : state.busy || isTurn
          ? "tag active-turn"
          : "tag",
      captured,
      capturedVictimCode,
      lead,
    };
  };

  const top = makeSide(humanOnTop);
  const bottom = makeSide(!humanOnTop);

  $("#topName").textContent = top.name;
  $("#topSub").textContent = top.sub;
  $("#topDot").className = `color-dot ${top.dot}`;
  $("#topTag").textContent = top.tag;
  $("#topTag").className = top.tagClass;
  renderCaptures($("#topCaptures"), top.captured, top.capturedVictimCode);
  const topDiff = $("#topMatDiff");
  topDiff.textContent = top.lead;
  topDiff.classList.toggle("hidden", !top.lead);

  $("#bottomName").textContent = bottom.name;
  $("#bottomSub").textContent = bottom.sub;
  $("#bottomDot").className = `color-dot ${bottom.dot}`;
  $("#bottomTag").textContent = bottom.tag;
  $("#bottomTag").className = bottom.tagClass;
  renderCaptures($("#bottomCaptures"), bottom.captured, bottom.capturedVictimCode);
  const bottomDiff = $("#bottomMatDiff");
  bottomDiff.textContent = bottom.lead;
  bottomDiff.classList.toggle("hidden", !bottom.lead);
}

function flipBoard(announce = true) {
  state.orientation = state.orientation === "white" ? "black" : "white";
  state.selected = null;
  state.legal = [];
  soundEngine.playFlip();
  renderBoard();
  renderPlayers();
  boardEl.classList.remove("flipping");
  void boardEl.offsetWidth;
  boardEl.classList.add("flipping");
  if (announce) {
    toast(state.orientation === "white" ? "棋盘已翻转 · 白方在下" : "棋盘已翻转 · 黑方在下");
  }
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
      ? "选择执子与风格，开始新对局"
      : "引擎服务未连接：请双击 play.bat 或运行 node ui/server.mjs";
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
    statusEl.textContent = "离弦正在深度演算…";
    return;
  }
  if (state.chess.turn() === humanColorCode()) {
    statusEl.classList.add("your-turn");
    statusEl.textContent = state.chess.in_check() ? "轮到你走 · 将军！" : "轮到你走 · 点击或拖拽落子";
  } else {
    statusEl.classList.add("engine-turn");
    statusEl.textContent = "离弦回合";
  }
}

function renderEval() {
  const info = state.evalInfo;
  const eng = state.engineMeta || state.healthMeta;

  if (eng) {
    const t = eng.threads || settings.threads || 2;
    engineBadgeEl.textContent = eng.nnueLoaded ? `NNUE v3 · ${t}T` : `HCE · ${t}T`;
  } else {
    engineBadgeEl.textContent = "等待引擎";
  }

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
  $("#evalBar").setAttribute(
    "aria-label",
    `白方胜率 ${Math.round(whitePct)}%，黑方胜率 ${100 - Math.round(whitePct)}%`,
  );

  if (state.gameOver) {
    evalTextEl.textContent = "终局";
    evalMetaEl.textContent = state.result?.text || "对局结束";
    depthEl.textContent = info?.depth ?? "—";
    nodesEl.textContent = formatNodes(info?.nodes);
    npsEl.textContent = formatNps(info?.nps);
    pvEl.textContent = "—";
    return;
  }

  evalTextEl.textContent = evalLabel(info);
  if (info?.book) {
    evalMetaEl.textContent = "弃子开局库 · 瞬时出招";
    depthEl.textContent = "Book";
    nodesEl.textContent = "—";
    npsEl.textContent = "—";
    pvEl.textContent = info.pvSan?.length ? `开局库：${info.pvSan.join(" ")}` : "开局库选着";
  } else {
    evalMetaEl.textContent = info
      ? `白方视角 · 估算得分率 ${Math.round(whitePct)}%`
      : "等待引擎评估";
    depthEl.textContent =
      info?.depth != null
        ? info?.seldepth != null
          ? `${info.depth}/${info.seldepth}`
          : String(info.depth)
        : "—";
    nodesEl.textContent = formatNodes(info?.nodes);
    npsEl.textContent = formatNps(info?.nps);
    pvEl.textContent = info?.pvSan?.length ? info.pvSan.join(" ") : "—";
  }
}

function renderMoves() {
  moveListEl.textContent = "";
  if (!state.history.length) {
    const empty = document.createElement("div");
    empty.className = "move empty";
    empty.textContent = "尚未落子";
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
    settingsHintEl.textContent = "点击“开始新对局”生效";
  } else if (settings.humanColor === "random") {
    settingsHintEl.textContent = `本局你执${colorName(state.humanColor)} · 参数实时生效`;
  } else {
    settingsHintEl.textContent = "时间/进攻/线程实时生效";
  }
}

function renderAll() {
  renderAtmosphere();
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

function applyState(data, { resetOrientation = false, animateEngineMove = false } = {}) {
  state.sessionId = data.id;
  state.chess = new Chess(data.fen);
  state.pgn = data.pgn || "";
  state.humanColor = data.humanColor;
  state.engineColor = data.engineColor || (data.humanColor === "white" ? "black" : "white");
  if (resetOrientation) {
    state.orientation = data.humanColor;
  }
  state.busy = Boolean(data.busy);
  state.lastMove = data.lastMove || null;
  state.history = Array.isArray(data.history) ? data.history : [];
  state.material = data.material || state.material;
  state.tactical = data.tactical || null;
  state.inCheck = Boolean(data.inCheck);
  state.checkedColor = data.checkedColor || null;
  state.result = data.result || null;
  state.gameOver = Boolean(data.gameOver);
  state.evalInfo = data.eval || null;
  if (data.engine) state.engineMeta = data.engine;
  state.canUndo = Boolean(data.canUndo);
  state.selected = null;
  state.legal = [];
  state.pendingPromotion = null;
  promotionEl.classList.add("hidden");

  renderAll();
  recordResult(data);

  if (animateEngineMove && data.lastMove && data.lastMove.color === state.engineColor) {
    animatePieceSlide(data.lastMove.from, data.lastMove.to, Boolean(data.lastMove.isCastle));
    triggerMoveEffects(data.lastMove, { isEngineMove: true, result: data.result });
  } else if (animateEngineMove && data.gameOver && data.result && data.lastMove?.color === state.humanColor) {
    // Human ended the game (checkmate / stalemate)
    if (data.result.reason === "checkmate") {
      triggerMoveEffects(data.lastMove, { isEngineMove: false, result: data.result });
    }
  }
}

/* ==========================================================================
   Selection, Drag-and-Drop & Move Execution
   ========================================================================== */

function selectSquare(square) {
  state.selected = square;
  const moves = state.chess.moves({ square, verbose: true });
  state.legal = [...new Set(moves.map((move) => move.to))];
  state.legalCaptures = new Set(moves.filter((m) => m.captured).map((m) => m.to));
  renderBoard();
}

function clearSelection(render = true) {
  state.selected = null;
  state.legal = [];
  state.legalCaptures = new Set();
  if (render) renderBoard();
}

function openPromotionModal(from, to) {
  state.pendingPromotion = { from, to };
  clearSelection(false);
  const code = humanColorCode();
  promotionEl.querySelectorAll("[data-piece]").forEach((btn) => {
    const icon = btn.querySelector(".promo-icon");
    if (icon) icon.innerHTML = getPieceSvg(code, btn.dataset.piece);
  });
  promotionEl.classList.remove("hidden");
  promotionEl.querySelector('[data-piece="q"]')?.focus();
  renderBoard();
}

function attemptHumanMove(from, to, { viaDrag = false } = {}) {
  const moves = state.chess
    .moves({ square: from, verbose: true })
    .filter((move) => move.to === to);
  if (!moves.length) {
    clearSelection();
    return;
  }
  if (moves.some((move) => move.promotion)) {
    openPromotionModal(from, to);
    return;
  }
  sendMove(`${from}${to}`, { viaDrag });
}

function onSquareKeyActivate(square) {
  if (state.busy || state.gameOver || !state.sessionId) return;
  if (state.chess.turn() !== humanColorCode()) return;

  const piece = state.chess.get(square);
  if (state.selected) {
    if (state.selected === square) {
      clearSelection();
      return;
    }
    if (state.legal.includes(square)) {
      attemptHumanMove(state.selected, square, { viaDrag: false });
      return;
    }
  }
  if (piece && piece.color === humanColorCode()) {
    selectSquare(square);
  } else {
    clearSelection();
  }
}

function clearDragVisuals() {
  dragGhostEl.classList.add("hidden");
  dragGhostEl.innerHTML = "";
  boardEl.querySelectorAll(".sq.drop-target").forEach((el) => el.classList.remove("drop-target"));
  boardEl.querySelectorAll(".piece-wrap.dragging-origin").forEach((el) => {
    el.classList.remove("dragging-origin");
  });
}

function onBoardPointerDown(event) {
  soundEngine.unlock();
  if (event.pointerType === "mouse" && event.button !== 0) return;
  if (state.busy || state.gameOver || !state.sessionId) return;
  if (state.chess.turn() !== humanColorCode()) return;

  const sqEl = event.target.closest(".sq");
  if (!sqEl) return;
  const square = sqEl.dataset.square;
  if (!square) return;

  const piece = state.chess.get(square);

  // Clicking a legal destination for an already selected piece
  if (state.selected && state.legal.includes(square)) {
    attemptHumanMove(state.selected, square, { viaDrag: false });
    return;
  }

  // Starting selection or drag on own piece
  if (piece && piece.color === humanColorCode()) {
    event.preventDefault();
    drag.active = true;
    drag.started = false;
    drag.from = square;
    drag.piece = piece;
    drag.startX = event.clientX;
    drag.startY = event.clientY;
    drag.hoverSq = null;
    drag.wasSelectedBefore = state.selected === square;
    selectSquare(square);
    return;
  }

  clearSelection();
}

function onWindowPointerMove(event) {
  if (!drag.active) return;

  const dist = Math.hypot(event.clientX - drag.startX, event.clientY - drag.startY);
  if (!drag.started && dist > 6) {
    drag.started = true;
    const sqEl = boardEl.querySelector(`.sq[data-square="${drag.from}"]`);
    const sqRect = sqEl?.getBoundingClientRect();
    const size = sqRect ? Math.round(sqRect.width * 0.9) : 68;
    dragGhostEl.style.width = `${size}px`;
    dragGhostEl.style.height = `${size}px`;
    dragGhostEl.innerHTML = getPieceSvg(drag.piece.color, drag.piece.type);
    dragGhostEl.classList.remove("hidden");
    sqEl?.querySelector(".piece-wrap")?.classList.add("dragging-origin");
  }

  if (!drag.started) return;

  dragGhostEl.style.left = `${event.clientX}px`;
  dragGhostEl.style.top = `${event.clientY}px`;

  const el = document.elementFromPoint(event.clientX, event.clientY);
  const sq = el?.closest(".sq")?.dataset.square || null;

  if (sq !== drag.hoverSq) {
    if (drag.hoverSq) {
      boardEl.querySelector(`.sq[data-square="${drag.hoverSq}"]`)?.classList.remove("drop-target");
    }
    drag.hoverSq = sq;
    if (sq && state.legal.includes(sq)) {
      boardEl.querySelector(`.sq[data-square="${sq}"]`)?.classList.add("drop-target");
    }
  }
}

function onWindowPointerUp(event) {
  if (!drag.active) return;

  const wasDragging = drag.started;
  const fromSq = drag.from;
  const wasSelectedBefore = drag.wasSelectedBefore;
  drag.active = false;
  drag.started = false;
  drag.from = null;
  drag.piece = null;
  drag.hoverSq = null;

  clearDragVisuals();

  if (wasDragging) {
    const el = document.elementFromPoint(event.clientX, event.clientY);
    const dropSq = el?.closest(".sq")?.dataset.square || null;
    if (dropSq && state.legal.includes(dropSq)) {
      attemptHumanMove(fromSq, dropSq, { viaDrag: true });
    } else if (dropSq !== fromSq) {
      clearSelection();
    }
  } else if (wasSelectedBefore) {
    clearSelection();
  }
}

/* ==========================================================================
   API Calls
   ========================================================================== */

async function api(route, body) {
  const response = await fetch(route, {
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
  }, 3200);
}

async function copyText(text, successMsg) {
  if (!text) {
    toast("暂无可复制内容");
    return;
  }
  try {
    if (navigator.clipboard && window.isSecureContext) {
      await navigator.clipboard.writeText(text);
    } else {
      const area = document.createElement("textarea");
      area.value = text;
      area.style.position = "fixed";
      area.style.opacity = "0";
      document.body.append(area);
      area.select();
      document.execCommand("copy");
      area.remove();
    }
    toast(successMsg);
  } catch {
    toast("复制失败，请手动复制");
  }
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

async function sendMove(uci, { viaDrag = false } = {}) {
  if (!state.sessionId || state.busy) return;
  state.pendingPromotion = null;
  promotionEl.classList.add("hidden");
  clearSelection(false);

  // Optimistic local move application so the board feels instantaneous!
  const moveObj = { from: uci.slice(0, 2), to: uci.slice(2, 4) };
  if (uci.length >= 5) moveObj.promotion = uci[4];
  const localApplied = state.chess.move(moveObj);
  if (localApplied) {
    const isCastle =
      typeof localApplied.flags === "string" &&
      (localApplied.flags.includes("k") || localApplied.flags.includes("q"));
    const localMoveInfo = {
      from: localApplied.from,
      to: localApplied.to,
      san: localApplied.san,
      piece: localApplied.piece,
      captured: localApplied.captured || null,
      uci,
      color: state.humanColor,
      isCheck: state.chess.in_check(),
      isCheckmate: state.chess.in_checkmate(),
      isCapture: Boolean(localApplied.captured),
      isHeavyCapture: Boolean(
        localApplied.captured && ["n", "b", "r", "q"].includes(localApplied.captured),
      ),
      isQueenCapture: localApplied.captured === "q",
      isCastle,
      isSacrifice: false,
    };
    state.lastMove = localMoveInfo;
    state.inCheck = localMoveInfo.isCheck;
    state.checkedColor = localMoveInfo.isCheck ? state.engineColor : null;
    state.busy = !localMoveInfo.isCheckmate && !state.chess.in_draw();
    renderAll();
    if (!viaDrag) {
      animatePieceSlide(localApplied.from, localApplied.to, isCastle);
    }
    if (!localMoveInfo.isCheckmate) {
      triggerMoveEffects(localMoveInfo, { isEngineMove: false });
    }
  } else {
    state.busy = true;
    renderAll();
  }

  try {
    const data = await api("/api/move", { id: state.sessionId, move: uci });
    applyState(data, { animateEngineMove: true });
  } catch (error) {
    toast(error.message);
    await resync();
  }
}

let liveOptionsTimer = null;
function syncLiveOptionsDebounced() {
  if (!state.sessionId || state.busy || state.gameOver) return;
  clearTimeout(liveOptionsTimer);
  liveOptionsTimer = setTimeout(async () => {
    if (!state.sessionId || state.busy || state.gameOver) return;
    try {
      const data = await api("/api/options", {
        id: state.sessionId,
        movetime: settings.movetime,
        aggression: settings.aggression,
        threads: settings.threads,
        book: settings.book,
      });
      if (data.engine) state.engineMeta = data.engine;
      renderEval();
    } catch {
      // Ignore if session closed or busy
    }
  }, 260);
}

async function newGame() {
  if (state.busy) return;
  settings.movetime = Number(timeRange.value);
  settings.aggression = Number(aggrRange.value);
  settings.book = bookToggle.checked;
  writeStorage("lixian-ui-settings-v2", settings);

  const oldSession = state.sessionId;
  state.sessionId = null;
  state.busy = true;
  state.selected = null;
  state.legal = [];
  state.result = null;
  state.gameOver = false;
  state.evalInfo = null;
  state.tactical = null;
  state.inCheck = false;
  state.checkedColor = null;
  state.history = [];
  state.pgn = "";
  state.lastMove = null;
  state.canUndo = false;
  state.material = {
    white: 39,
    black: 39,
    diffWhite: 0,
    diffForEngine: 0,
    capturedByWhite: [],
    capturedByBlack: [],
  };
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
      threads: settings.threads,
      hash: 128,
      book: settings.book,
    });
    applyState(data, {
      resetOrientation: true,
      animateEngineMove: data.humanColor === "black",
    });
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
    soundEngine.playFlip();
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
    soundEngine.playCheckmate(false);
    applyState(data);
  } catch (error) {
    toast(error.message);
  }
}

/* ==========================================================================
   Settings UI Sync & Event Binding
   ========================================================================== */

function updateAggressionUI(val) {
  aggrRange.value = String(val);
  aggrOut.textContent = `${val} · ${aggrLabel(val)}`;
  document.querySelectorAll("#aggrPresets button").forEach((btn) => {
    btn.classList.toggle("active", Number(btn.dataset.aggr) === val);
  });
}

function updateThreadsUI(threads) {
  threadsOut.textContent = `${threads} 线程`;
  document.querySelectorAll("#threadsChoice button").forEach((btn) => {
    btn.classList.toggle("active", Number(btn.dataset.threads) === threads);
  });
}

function applySettingsToUI() {
  document.querySelectorAll("#colorChoice button").forEach((button) => {
    button.classList.toggle("active", button.dataset.color === settings.humanColor);
  });
  timeRange.value = String(settings.movetime);
  timeOut.textContent = `${settings.movetime} ms`;
  updateAggressionUI(settings.aggression);
  updateThreadsUI(settings.threads);
  bookToggle.checked = Boolean(settings.book);
}

function bindEvents() {
  boardEl.addEventListener("pointerdown", onBoardPointerDown);
  window.addEventListener("pointermove", onWindowPointerMove);
  window.addEventListener("pointerup", onWindowPointerUp);
  window.addEventListener("pointercancel", onWindowPointerUp);

  // Keyboard accessibility for board squares
  boardEl.addEventListener("keydown", (event) => {
    if (event.key === "Enter" || event.key === " ") {
      const sq = event.target.closest(".sq")?.dataset.square;
      if (sq) {
        event.preventDefault();
        onSquareKeyActivate(sq);
      }
    }
  });

  // Top-bar Atmosphere & Sound toggles
  atmoToggleBtn.addEventListener("click", () => {
    soundEngine.unlock();
    prefs.atmosphere = !prefs.atmosphere;
    writeStorage("lixian-ui-prefs-v2", prefs);
    applyPrefsToUI();
    renderAtmosphere();
    renderBoard();
    toast(prefs.atmosphere ? "氛围模式已开启 · 感受离弦压迫感" : "氛围模式已关闭 · 极简墨韵模式");
  });

  soundToggleBtn.addEventListener("click", () => {
    prefs.sound = !prefs.sound;
    writeStorage("lixian-ui-prefs-v2", prefs);
    applyPrefsToUI();
    if (prefs.sound) soundEngine.playFlip();
    toast(prefs.sound ? "音效已开启" : "音效已静音");
  });

  pvArrowToggle.addEventListener("change", () => {
    prefs.showPvArrow = pvArrowToggle.checked;
    writeStorage("lixian-ui-prefs-v2", prefs);
    renderArrows();
  });

  // Color selector
  document.querySelectorAll("#colorChoice button").forEach((button) => {
    button.addEventListener("click", () => {
      settings.humanColor = button.dataset.color;
      writeStorage("lixian-ui-settings-v2", settings);
      document.querySelectorAll("#colorChoice button").forEach((item) => {
        item.classList.toggle("active", item === button);
      });
      settingsHintEl.textContent = "点击“开始新对局”生效";
    });
  });

  // Think time
  timeRange.addEventListener("input", () => {
    settings.movetime = Number(timeRange.value);
    timeOut.textContent = `${settings.movetime} ms`;
    writeStorage("lixian-ui-settings-v2", settings);
    syncLiveOptionsDebounced();
  });

  // Aggression presets & slider
  document.querySelectorAll("#aggrPresets button").forEach((button) => {
    button.addEventListener("click", () => {
      settings.aggression = Number(button.dataset.aggr);
      updateAggressionUI(settings.aggression);
      writeStorage("lixian-ui-settings-v2", settings);
      syncLiveOptionsDebounced();
    });
  });

  aggrRange.addEventListener("input", () => {
    settings.aggression = Number(aggrRange.value);
    updateAggressionUI(settings.aggression);
    writeStorage("lixian-ui-settings-v2", settings);
    syncLiveOptionsDebounced();
  });

  // Threads selector
  document.querySelectorAll("#threadsChoice button").forEach((button) => {
    button.addEventListener("click", () => {
      settings.threads = Number(button.dataset.threads);
      updateThreadsUI(settings.threads);
      writeStorage("lixian-ui-settings-v2", settings);
      syncLiveOptionsDebounced();
    });
  });

  // Gambit book toggle
  bookToggle.addEventListener("change", () => {
    settings.book = bookToggle.checked;
    writeStorage("lixian-ui-settings-v2", settings);
    syncLiveOptionsDebounced();
  });

  // Action buttons
  newGameBtn.addEventListener("click", newGame);
  newGameTopBtn.addEventListener("click", newGame);
  flipBtn.addEventListener("click", () => flipBoard(true));
  undoBtn.addEventListener("click", undo);
  resignBtn.addEventListener("click", resign);
  copyPgnBtn.addEventListener("click", () =>
    copyText(state.pgn || state.chess.pgn(), "已复制 PGN 棋谱"),
  );
  copyFenBtn.addEventListener("click", () =>
    copyText(state.chess.fen(), "已复制当前 FEN"),
  );

  // Promotion modal
  promotionEl.querySelectorAll("[data-piece]").forEach((button) => {
    button.addEventListener("click", () => {
      const pending = state.pendingPromotion;
      if (!pending) return;
      const piece = button.dataset.piece;
      state.pendingPromotion = null;
      promotionEl.classList.add("hidden");
      sendMove(`${pending.from}${pending.to}${piece}`, { viaDrag: false });
    });
  });

  $("#promoCancel").addEventListener("click", () => {
    state.pendingPromotion = null;
    promotionEl.classList.add("hidden");
    clearSelection();
  });

  // Global keyboard shortcuts
  document.addEventListener("keydown", (event) => {
    if (event.key === "Escape") {
      if (!promotionEl.classList.contains("hidden")) {
        state.pendingPromotion = null;
        promotionEl.classList.add("hidden");
        clearSelection();
      } else if (state.selected) {
        clearSelection();
      }
      return;
    }
    const typing = /^(INPUT|TEXTAREA|SELECT)$/.test(event.target?.tagName || "");
    if (!typing && !event.ctrlKey && !event.metaKey && !event.altKey) {
      if (event.key.toLowerCase() === "f") {
        event.preventDefault();
        flipBoard(true);
      }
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
    const data = await response.json();
    state.serverOnline = true;
    state.healthMeta = data;

    if (!hadSavedThreads && data.recommendedThreads) {
      settings.threads = Math.min(6, Math.max(1, Number(data.recommendedThreads) || 2));
      updateThreadsUI(settings.threads);
      writeStorage("lixian-ui-settings-v2", settings);
    }

    serverStatusEl.classList.remove("offline", "online", "nnue");
    if (!data.engineExists) {
      serverStatusEl.textContent = "缺少 lixian.exe";
      serverStatusEl.classList.add("offline");
      return false;
    }
    if (data.nnueLoaded) {
      serverStatusEl.textContent = "Lixian 2.0 · NNUE v3";
      serverStatusEl.classList.add("online", "nnue");
    } else {
      serverStatusEl.textContent = "Lixian 2.0 · HCE";
      serverStatusEl.classList.add("online");
    }
    return true;
  } catch {
    state.serverOnline = false;
    serverStatusEl.textContent = "引擎服务未连接";
    serverStatusEl.classList.add("offline");
    serverStatusEl.classList.remove("online", "nnue");
    return false;
  }
}

function normalizeSettings() {
  if (!["white", "black", "random"].includes(settings.humanColor)) settings.humanColor = "white";
  settings.movetime = Math.min(5000, Math.max(100, Number(settings.movetime) || 1000));
  settings.aggression = Math.min(200, Math.max(80, Number(settings.aggression) || 140));
  if (settings.threads != null) {
    settings.threads = Math.min(6, Math.max(1, Number(settings.threads) || 2));
  }
  settings.book = settings.book !== false;
  score.you = Number(score.you) || 0;
  score.engine = Number(score.engine) || 0;
  score.draws = Number(score.draws) || 0;
}

async function init() {
  normalizeSettings();
  if (!settings.threads) settings.threads = 2;
  applyPrefsToUI();
  applySettingsToUI();
  bindEvents();
  state.orientation = settings.humanColor === "black" ? "black" : "white";
  state.chess = new Chess();
  renderAll();

  const online = await checkServer();
  if (online) {
    await newGame();
  } else if (state.serverOnline && state.healthMeta && !state.healthMeta.engineExists) {
    toast("未找到 lixian.exe，请先运行 build_win.ps1 编译引擎。");
  } else {
    toast("无法连接引擎服务，请双击 play.bat 或运行 node ui/server.mjs");
  }
}

init();
