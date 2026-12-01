import http from "node:http";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFile } from "node:child_process";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(__dirname, "..");
const PUBLIC = path.join(__dirname, "public-monitor");
const NNUE_DIR = process.env.LIXIAN_NNUE || path.join(ROOT, "tools", "nnue");
const HOST = process.env.HOST || "127.0.0.1";
const PORT = Number(process.env.PORT || 18988);
const TICK_MS = 1500;
const STALE_MS = 180_000;
const BYTES_PER_POSITION = 120;  // matches tools/nnue/datagen.cpp record size
const MAX_LOG_LINES = 120;
const MAX_LOSS_POINTS = 300;
const GPU_CACHE_MS = 2_000;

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

const RE_GEN_CLOCK = /\[\s*([0-9]+(?:\.[0-9]+)?)\s*s\s*\]/i;
const RE_GEN_POS = /(\d[\d,]*)\s*pos(?:itions?)?\b/i;
const RE_STEP = /(?:step|iter)[=:\s]+([0-9]+)/i;
const RE_LOSS = /loss[=:\s]+([0-9]*\.?[0-9]+)/i;
const RE_EPOCH = /epoch[=:\s]+([0-9]+)/i;
const RE_WORKER = /worker\s*#?([0-9]+)/i;

/* ------------------------------------------------------------------ */
/* small utilities                                                     */
/* ------------------------------------------------------------------ */

function round(value, digits = 1) {
  const factor = 10 ** digits;
  return Number.isFinite(value) ? Math.round(value * factor) / factor : 0;
}

function clamp(value, min, max) {
  return Math.min(max, Math.max(min, value));
}

function numberOrNull(value) {
  if (value == null) return null;
  if (typeof value === "number") return Number.isFinite(value) ? value : null;
  const cleaned = String(value).replace(/[^0-9.+-]/g, "");
  if (!cleaned) return null;
  const number = Number(cleaned);
  return Number.isFinite(number) ? number : null;
}

function lastNonEmpty(lines) {
  for (let index = lines.length - 1; index >= 0; index -= 1) {
    if (String(lines[index]).trim()) return String(lines[index]);
  }
  return "";
}

/**
 * Read the tail of a text file without slurping the whole thing.
 * Returns the last complete lines, an mtime and whether the file exists.
 */
function readTail(file, maxBytes) {
  const empty = { lines: [], mtimeMs: 0, size: 0, exists: false };
  try {
    const stat = fs.statSync(file);
    if (!stat.isFile()) return empty;
    if (stat.size === 0) {
      return { lines: [], mtimeMs: stat.mtimeMs, size: 0, exists: true };
    }
    const start = Math.max(0, stat.size - maxBytes);
    const length = stat.size - start;
    const fd = fs.openSync(file, "r");
    try {
      const buffer = Buffer.alloc(length);
      const bytesRead = fs.readSync(fd, buffer, 0, length, start);
      const lines = buffer.subarray(0, bytesRead).toString("utf8").split(/\r?\n/);
      if (start > 0) lines.shift();
      while (lines.length && lines[lines.length - 1] === "") lines.pop();
      return { lines, mtimeMs: stat.mtimeMs, size: stat.size, exists: true };
    } finally {
      fs.closeSync(fd);
    }
  } catch {
    return empty;
  }
}

function execCapture(file, args, timeout) {
  return new Promise((resolve, reject) => {
    execFile(
      file,
      args,
      { timeout, encoding: "utf8", maxBuffer: 1024 * 1024 },
      (error, stdout) => {
        if (error && !stdout) reject(error);
        else resolve(String(stdout || ""));
      },
    );
  });
}

/* ------------------------------------------------------------------ */
/* pipeline readers                                                    */
/* ------------------------------------------------------------------ */

function readShards() {
  let bytes = 0;
  let count = 0;
  try {
    const dir = path.join(NNUE_DIR, "data");
    for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
      if (!entry.isFile() || !/^shard.*\.bin$/i.test(entry.name)) continue;
      try {
        const stat = fs.statSync(path.join(dir, entry.name));
        bytes += stat.size;
        count += 1;
      } catch {
        // Ignore a shard that disappeared mid-scan.
      }
    }
  } catch {
    // Missing data directory is a valid state.
  }
  return { bytes, count };
}

function genIsFinished(lines) {
  return lines
    .slice(-8)
    .some((line) => /^done\b/i.test(String(line).trim()));
}

/**
 * Positions/minute from the last two usable "N pos" reports.
 * Prefers two reports from the same worker when one is available, because
 * different workers report independent totals.
 */
function deriveGenRate(lines) {
  // The generator prints its own throughput; trust it over any recomputation.
  for (let i = lines.length - 1; i >= 0; i -= 1) {
    const m = /rate=(\d+)\/s/.exec(lines[i]);
    if (m) {
      const v = Number(m[1]);
      if (Number.isFinite(v) && v > 0) return v;
    }
  }
  const points = [];
  for (const line of lines) {
    const clock = RE_GEN_CLOCK.exec(line);
    const posMatch = RE_GEN_POS.exec(line);
    if (!clock || !posMatch) continue;
    const seconds = Number(clock[1]);
    const positions = Number(posMatch[1].replace(/,/g, ""));
    if (!Number.isFinite(seconds) || !Number.isFinite(positions)) continue;
    const workerMatch = RE_WORKER.exec(line);
    points.push({
      seconds,
      positions,
      worker: workerMatch ? workerMatch[1] : "?",
    });
  }

  const rateBetween = (a, b) => {
    if (!a || !b || b.positions === a.positions) return null;
    if (b.seconds <= a.seconds) return null;
    const rate = (b.positions - a.positions) / (b.seconds - a.seconds);
    return Number.isFinite(rate) && rate > 0 ? Math.round(rate) : null;
  };

  // Walk backwards looking for a last pair from the same worker first.
  for (let i = points.length - 1; i > 0; i -= 1) {
    const b = points[i];
    for (let j = i - 1; j >= 0; j -= 1) {
      const a = points[j];
      if (a.worker !== b.worker) continue;
      const rate = rateBetween(a, b);
      if (rate != null) return rate;
      break;
    }
  }

  // Fall back to any adjacent pair in file order.
  for (let i = points.length - 1; i > 0; i -= 1) {
    const rate = rateBetween(points[i - 1], points[i]);
    if (rate != null) return rate;
  }
  return 0;
}

function parseTrain(lines) {
  let epoch = 0;
  let lastStep = null;
  let autoStep = 1;
  const history = [];

  for (const rawLine of lines) {
    const line = String(rawLine);
    const epochMatch = RE_EPOCH.exec(line);
    if (epochMatch) {
      const value = Number(epochMatch[1]);
      if (Number.isFinite(value)) epoch = value;
    }

    const stepMatch = RE_STEP.exec(line);
    let step = null;
    if (stepMatch) {
      const value = Number(stepMatch[1]);
      if (Number.isFinite(value)) {
        step = value;
        lastStep = value;
        autoStep = Math.max(autoStep, value + 1);
      }
    }

    const lossMatch = RE_LOSS.exec(line);
    if (!lossMatch) continue;
    const loss = Number(lossMatch[1]);
    if (!Number.isFinite(loss)) continue;
    if (step == null) {
      step = autoStep;
      autoStep += 1;
      lastStep = step;
    }
    history.push({ step, loss });
  }

  if (history.length > MAX_LOSS_POINTS) {
    history.splice(0, history.length - MAX_LOSS_POINTS);
  }
  return {
    history,
    epoch,
    steps: lastStep ?? history.length,
  };
}

function listCheckpoints() {
  const out = [];
  try {
    const dir = path.join(NNUE_DIR, "weights");
    for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
      if (!entry.isFile() || !/\.bin$/i.test(entry.name)) continue;
      try {
        const stat = fs.statSync(path.join(dir, entry.name));
        out.push({ name: entry.name, size: stat.size, mtime: stat.mtimeMs });
      } catch {
        // Skip unreadable checkpoint.
      }
    }
  } catch {
    // Missing weights directory is a valid state.
  }
  return out.sort((a, b) => b.mtime - a.mtime);
}

function normalizeEloEntry(entry, fallbackLabel, mtime) {
  if (typeof entry === "number" && Number.isFinite(entry)) {
    return { label: fallbackLabel, elo: entry, note: "", mtime };
  }
  if (!entry || typeof entry !== "object") return null;
  const elo = numberOrNull(entry.elo ?? entry.rating ?? entry.score);
  if (elo == null) return null;
  return {
    label: String(entry.label ?? entry.name ?? fallbackLabel),
    elo,
    note: String(entry.note ?? entry.opponent ?? entry.detail ?? ""),
    mtime,
  };
}

function readEloHistory() {
  const out = [];

  // metrics.json — {"elo":[...]} or {"matches":[...]} (any other shape is ignored)
  try {
    const file = path.join(NNUE_DIR, "metrics.json");
    const stat = fs.statSync(file);
    const data = JSON.parse(fs.readFileSync(file, "utf8"));
    let list = [];
    if (Array.isArray(data)) list = data;
    else if (Array.isArray(data?.elo)) list = data.elo;
    else if (Array.isArray(data?.matches)) list = data.matches;
    else if (data && typeof data === "object") list = [data];
    list.forEach((entry, index) => {
      const item = normalizeEloEntry(
        entry,
        `指标 ${index + 1}`,
        stat.mtimeMs + index,
      );
      if (item) out.push(item);
    });
  } catch {
    // Optional file, or a shape we do not understand.
  }

  // matches/*.json — object, or an array of objects
  try {
    const dir = path.join(NNUE_DIR, "matches");
    for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
      if (!entry.isFile() || !/\.json$/i.test(entry.name)) continue;
      const file = path.join(dir, entry.name);
      try {
        const stat = fs.statSync(file);
        const data = JSON.parse(fs.readFileSync(file, "utf8"));
        const list = Array.isArray(data) ? data : [data];
        const fallback = entry.name.replace(/\.json$/i, "");
        list.forEach((item, index) => {
          const normalized = normalizeEloEntry(
            item,
            fallback,
            stat.mtimeMs + index,
          );
          if (normalized) out.push(normalized);
        });
      } catch {
        // Skip malformed match file.
      }
    }
  } catch {
    // Missing matches directory is a valid state.
  }

  return out.sort((a, b) => a.mtime - b.mtime);
}

function readCpu() {
  const cores = Math.max(1, os.cpus().length || 1);
  const [load1, load5] = os.loadavg();
  let total = 0;
  let available = 0;
  try {
    const meminfo = fs.readFileSync("/proc/meminfo", "utf8");
    const totalMatch = /^MemTotal:\s+(\d+)/m.exec(meminfo);
    const availableMatch = /^MemAvailable:\s+(\d+)/m.exec(meminfo);
    total = totalMatch ? Number(totalMatch[1]) * 1024 : 0;
    available = availableMatch ? Number(availableMatch[1]) * 1024 : 0;
  } catch {
    // /proc is not available on every platform; fall back to os.
  }
  if (!total || !Number.isFinite(total)) {
    total = os.totalmem();
    available = os.freemem();
  }
  const memUsedPct =
    total > 0 ? round(clamp(((total - available) / total) * 100, 0, 100)) : 0;
  return {
    load1: round(Number(load1) || 0, 2),
    load5: round(Number(load5) || 0, 2),
    cores,
    memUsedPct,
    memTotal: total,
  };
}

// The heavy lifting happens on the cluster, so the dashboard shows both this
// machine and the remote node instead of pretending the laptop is the worker.
function mergeClusterCpu(local, cloud) {
  if (!cloud || !Number(cloud.cores)) return { ...local, cluster: null, remote: false };
  const total = Number(cloud.memTotal) || 0;
  const avail = Number(cloud.memAvail) || 0;
  const usedPct = total > 0 ? round(clamp(((total - avail) / total) * 100, 0, 100)) : 0;
  // Present the cluster's numbers as the primary ones: it is the actual worker.
  return {
    load1: round(Number(cloud.load1) || 0, 2),
    load5: round(Number(cloud.load5) || 0, 2),
    cores: Number(cloud.cores) || 0,
    memUsedPct: usedPct,
    memTotal: total,
    remote: true,
    local: {
      cores: local.cores,
      load1: local.load1,
      memUsedPct: local.memUsedPct,
    },
    cluster: {
      cores: Number(cloud.cores) || 0,
      load1: round(Number(cloud.load1) || 0, 2),
      memUsedPct: usedPct,
      memTotal: total,
    },
  };
}

/* ------------------------------------------------------------------ */
/* GPU                                                                 */
/* ------------------------------------------------------------------ */

function parseNvidia(output) {
  const line = String(output)
    .split(/\r?\n/)
    .map((part) => part.trim())
    .find(Boolean);
  if (!line) return null;
  const parts = line.split(",").map((part) => part.trim());
  if (parts.length < 4) return null;
  const [name, util, used, total, temp, power] = parts;
  const utilValue = numberOrNull(util);
  const usedValue = numberOrNull(used);
  const totalValue = numberOrNull(total);
  const memPct =
    usedValue != null && totalValue != null && totalValue > 0
      ? (usedValue / totalValue) * 100
      : 0;
  return {
    name: name || "NVIDIA GPU",
    utilPct: round(clamp(utilValue ?? 0, 0, 100)),
    memUsedPct: round(clamp(memPct, 0, 100)),
    tempC: numberOrNull(temp),
    powerW: numberOrNull(power),
  };
}

function parseRocm(output) {
  const text = String(output);
  const start = text.indexOf("{");
  if (start < 0) return null;
  let json;
  try {
    json = JSON.parse(text.slice(start));
  } catch {
    return null;
  }
  if (!json || typeof json !== "object") return null;
  const cardKey =
    Object.keys(json).find((key) => /^card\d+$/i.test(key)) ||
    Object.keys(json).find(
      (key) => json[key] && typeof json[key] === "object",
    );
  if (!cardKey) return null;
  const card = json[cardKey];
  if (!card || typeof card !== "object") return null;

  // rocm-smi key casing varies between versions ("Card Series" vs "card series").
  const entries = new Map(
    Object.entries(card).map(([key, value]) => [key.toLowerCase(), value]),
  );
  const pick = (...keys) => {
    for (const key of keys) {
      let value;
      if (Object.prototype.hasOwnProperty.call(card, key)) value = card[key];
      else value = entries.get(key.toLowerCase());
      if (value == null) continue;
      const stringValue = String(value).trim();
      if (!stringValue || /^n\/?a$/i.test(stringValue)) continue;
      return value;
    }
    return null;
  };

  const name = String(
    pick(
      "Card Series",
      "Card SKU",
      "Device Name",
      "GPU Name",
      "Card Model",
    ) || "AMD GPU",
  );
  const util = numberOrNull(pick("GPU use (%)", "GPU utilization (%)"));
  let memPct = null;
  const usedBytes = numberOrNull(
    pick("VRAM Total Used Memory (B)", "GPU Memory Allocated (B)"),
  );
  const totalBytes = numberOrNull(pick("VRAM Total Memory (B)"));
  if (usedBytes != null && totalBytes != null && totalBytes > 0) {
    memPct = (usedBytes / totalBytes) * 100;
  }
  if (memPct == null) {
    memPct = numberOrNull(
      pick("GPU Memory Allocated (VRAM%)", "GPU memory use (%)"),
    );
  }
  const temp = numberOrNull(
    pick(
      "Temperature (Sensor edge) (C)",
      "Temperature (Sensor junction) (C)",
      "Temperature (Sensor memory) (C)",
      "Temperature (GPU) (C)",
    ),
  );
  const power = numberOrNull(
    pick(
      "Average Graphics Package Power (W)",
      "Current Socket Graphics Package Power (W)",
      "GPU Power (W)",
    ),
  );

  if (util == null && memPct == null && temp == null && power == null) {
    return null;
  }
  return {
    name,
    utilPct: round(clamp(util ?? 0, 0, 100)),
    memUsedPct: round(clamp(memPct ?? 0, 0, 100)),
    tempC: temp == null ? null : round(temp),
    powerW: power == null ? null : round(power),
  };
}

let gpuCacheAt = 0;
let gpuCached = null;
let gpuInFlight = null;

async function readGpu() {
  if (Date.now() - gpuCacheAt < GPU_CACHE_MS) return gpuCached;
  if (gpuInFlight) return gpuInFlight;

  const work = (async () => {
    let result = null;
    try {
      const output = await execCapture(
        "nvidia-smi",
        [
          "--query-gpu=name,utilization.gpu,memory.used,memory.total,temperature.gpu,power.draw",
          "--format=csv,noheader,nounits",
        ],
        2_000,
      );
      result = parseNvidia(output);
    } catch {
      // nvidia-smi is optional.
    }
    if (!result) {
      // Plain `--json` bare output is unsupported on some ROCm builds, so ask
      // for the metrics explicitly and fall back to the bare form.
      const argSets = [
        [
          "--showproductname",
          "--showuse",
          "--showmemuse",
          "--showtemp",
          "--showpower",
          "--json",
        ],
        ["--showuse", "--showmemuse", "--showtemp", "--showpower", "--json"],
        ["--json"],
      ];
      for (const args of argSets) {
        try {
          const output = await execCapture("rocm-smi", args, 2_000);
          result = parseRocm(output);
        } catch {
          // rocm-smi is optional.
        }
        if (result) break;
      }
    }
    gpuCached = result;
    gpuCacheAt = Date.now();
    return result;
  })();

  gpuInFlight = work
    .catch(() => null)
    .finally(() => {
      gpuInFlight = null;
    });
  return gpuInFlight;
}

/* ------------------------------------------------------------------ */
/* snapshot                                                            */
/* ------------------------------------------------------------------ */

function buildLogs(genLines, trainLines) {
  const genTail = genLines
    .slice(-MAX_LOG_LINES)
    .filter((line) => String(line).trim());
  const trainTail = trainLines
    .slice(-MAX_LOG_LINES)
    .filter((line) => String(line).trim());

  if (!genTail.length && !trainTail.length) return [];
  if (!genTail.length) return trainTail.map((line) => ({ stream: "train", line }));
  if (!trainTail.length) return genTail.map((line) => ({ stream: "gen", line }));

  const half = Math.floor(MAX_LOG_LINES / 2);
  let genBudget = Math.min(genTail.length, half);
  let trainBudget = Math.min(trainTail.length, MAX_LOG_LINES - genBudget);
  genBudget = Math.min(genTail.length, MAX_LOG_LINES - trainBudget);

  return [
    ...genTail.slice(-genBudget).map((line) => ({ stream: "gen", line })),
    ...trainTail.slice(-trainBudget).map((line) => ({ stream: "train", line })),
  ];
}

let lastCloudSample = null;  // { positions, at }

// Positions/second measured from two consecutive synced snapshots. The log
// tail alone cannot give this: it is truncated to a few minutes and its clock
// restarts with each job.
function cloudRatePerMin(cloud) {
  if (!cloud || !Number.isFinite(cloud.positions) || !Number.isFinite(cloud.syncedAt)) return 0;
  const sample = { positions: Number(cloud.positions), at: Number(cloud.syncedAt) };
  if (!lastCloudSample) {
    lastCloudSample = sample;
    return 0;
  }
  const dt = sample.at - lastCloudSample.at;
  const dpos = sample.positions - lastCloudSample.positions;
  if (dt <= 0 || dpos < 0) {
    lastCloudSample = sample;
    return 0;
  }
  lastCloudSample = sample;
  return Math.round(dpos / dt);
}

function readCloudSummary() {
  try {
    const raw = fs.readFileSync(path.join(NNUE_DIR, "cloud.json"), "utf8");
    const parsed = JSON.parse(raw);
    if (!parsed || typeof parsed !== "object") return null;
    return parsed;
  } catch {
    return null;
  }
}

async function buildStatus() {
  const now = Date.now();
  const gen = readTail(path.join(NNUE_DIR, "gen.log"), 256 * 1024);
  const train = readTail(path.join(NNUE_DIR, "train.log"), 512 * 1024);
  const shards = readShards();
  const trainParsed = parseTrain(train.lines);
  const gpu = await readGpu().catch(() => null);
  const cloud = readCloudSummary();

  // When the numbers come from a synced cluster summary, trust it: the local
  // shard files are only a mirror of the log, not of the data itself.
  const cloudFresh = cloud && Number.isFinite(cloud.syncedAt) &&
                     now - cloud.syncedAt * 1000 < 120000;
  const positions = cloudFresh
    ? Number(cloud.positions || 0)
    : Math.floor(shards.bytes / BYTES_PER_POSITION);
  const dataBytes = cloudFresh ? Number(cloud.dataBytes || 0) : shards.bytes;
  const shardCount = cloudFresh ? Number(cloud.shards || 0) : shards.count;
  const genFinished = genIsFinished(gen.lines);

  return {
    running:
      cloudFresh
        ? cloud.state === "R"
        : gen.exists && !genFinished && now - gen.mtimeMs < STALE_MS,
    dataBytes,
    positions,
    shards: shardCount,
    cloud: cloudFresh
      ? { state: cloud.state || "?", node: cloud.node || "?", jobid: cloud.jobid || "" }
      : null,
    genRatePerMin: deriveGenRate(gen.lines) || cloudRatePerMin(cloud),
    lastGenLine: lastNonEmpty(gen.lines),
    trainRunning:
      train.exists && now - train.mtimeMs < STALE_MS,
    lastTrainLine: lastNonEmpty(train.lines),
    lossHistory: trainParsed.history,
    epoch: trainParsed.epoch,
    steps: trainParsed.steps,
    checkpoints: listCheckpoints(),
    eloHistory: readEloHistory(),
    cpu: mergeClusterCpu(readCpu(), cloud),
    gpu,
    logs: buildLogs(gen.lines, train.lines),
    ts: Date.now(),
  };
}

/* ------------------------------------------------------------------ */
/* HTTP                                                                */
/* ------------------------------------------------------------------ */

function sendJson(res, status, payload) {
  const body = JSON.stringify(payload);
  res.writeHead(status, {
    "content-type": "application/json; charset=utf-8",
    "cache-control": "no-store",
    "content-length": Buffer.byteLength(body),
  });
  res.end(body);
}

function serveStatic(req, res) {
  const url = new URL(req.url, `http://${req.headers.host || "127.0.0.1"}`);
  let pathname;
  try {
    pathname = decodeURIComponent(url.pathname);
  } catch {
    res.writeHead(400, { "content-type": "text/plain; charset=utf-8" });
    res.end("Bad request");
    return;
  }
  if (pathname === "/") pathname = "/index.html";
  if (pathname.includes("\0")) {
    res.writeHead(403, { "content-type": "text/plain; charset=utf-8" });
    res.end("Forbidden");
    return;
  }
  const filePath = path.resolve(PUBLIC, "." + pathname);
  if (filePath !== PUBLIC && !filePath.startsWith(PUBLIC + path.sep)) {
    res.writeHead(403, { "content-type": "text/plain; charset=utf-8" });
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

const streams = new Set();

function openStream(req, res) {
  res.writeHead(200, {
    "content-type": "text/event-stream; charset=utf-8",
    "cache-control": "no-cache, no-transform",
    connection: "keep-alive",
    "x-accel-buffering": "no",
  });
  res.write("retry: 3000\n\n");

  let busy = false;
  let closed = false;
  const tick = async () => {
    if (busy || closed || res.writableEnded) return;
    busy = true;
    try {
      const status = await buildStatus();
      if (!closed && !res.writableEnded) {
        res.write(`data: ${JSON.stringify(status)}\n\n`);
      }
    } catch (error) {
      if (!closed && !res.writableEnded) {
        res.write(
          `data: ${JSON.stringify({
            running: false,
            dataBytes: 0,
            positions: 0,
            shards: 0,
            genRatePerMin: 0,
            lastGenLine: "",
            trainRunning: false,
            lastTrainLine: "",
            lossHistory: [],
            epoch: 0,
            steps: 0,
            checkpoints: [],
            eloHistory: [],
            cpu: mergeClusterCpu(readCpu(), cloud),
            gpu: null,
            logs: [],
            ts: Date.now(),
            error: String(error?.message || error),
          })}\n\n`,
        );
      }
    } finally {
      busy = false;
    }
  };

  const cleanup = () => {
    if (closed) return;
    closed = true;
    clearInterval(timer);
    streams.delete(cleanup);
    req.off("close", cleanup);
    res.off("close", cleanup);
    res.off("error", cleanup);
  };

  const timer = setInterval(tick, TICK_MS);
  streams.add(cleanup);
  req.on("close", cleanup);
  res.on("close", cleanup);
  res.on("error", cleanup);

  tick();
}

async function handleRequest(req, res) {
  const url = new URL(req.url, `http://${req.headers.host || "127.0.0.1"}`);
  const route = url.pathname;

  if (route === "/api/train/status") {
    if (req.method !== "GET") {
      sendJson(res, 405, { error: "method not allowed" });
      return;
    }
    try {
      sendJson(res, 200, await buildStatus());
    } catch (error) {
      sendJson(res, 500, { error: String(error?.message || error) });
    }
    return;
  }

  if (route === "/api/train/stream") {
    if (req.method !== "GET") {
      sendJson(res, 405, { error: "method not allowed" });
      return;
    }
    openStream(req, res);
    return;
  }

  if (route === "/api/health") {
    sendJson(res, 200, {
      ok: true,
      nnue: NNUE_DIR,
      uptime: Math.round(process.uptime()),
      streams: streams.size,
    });
    return;
  }

  if (route.startsWith("/api/")) {
    sendJson(res, 404, { error: "unknown api route" });
    return;
  }

  if (req.method !== "GET" && req.method !== "HEAD") {
    res.writeHead(405, { "content-type": "text/plain; charset=utf-8" });
    res.end("Method not allowed");
    return;
  }
  serveStatic(req, res);
}

const server = http.createServer((req, res) => {
  handleRequest(req, res).catch((error) => {
    if (!res.headersSent) {
      sendJson(res, 500, { error: String(error?.message || error) });
    } else if (!res.writableEnded) {
      res.end();
    }
  });
});

server.requestTimeout = 0;
server.headersTimeout = 60_000;
server.listen(PORT, HOST, () => {
  console.log(`Lixian monitor: http://${HOST}:${PORT}`);
  console.log(`Watching: ${NNUE_DIR}`);
});

process.on("unhandledRejection", (error) => {
  console.error("unhandled rejection:", error);
});

for (const signal of ["SIGINT", "SIGTERM"]) {
  process.on(signal, () => {
    for (const cleanup of [...streams]) cleanup();
    server.close(() => process.exit(0));
    setTimeout(() => process.exit(0), 600).unref();
  });
}
