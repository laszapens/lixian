// 离弦 · 氛围模式 (Atmosphere Mode) Mood Classifier & Canvas Particle Renderer

export const MOOD_META = {
  shadow: {
    key: "shadow",
    level: 0,
    title: "难知如阴",
    sub: "暗流涌动 · 蓄势待发",
    intensity: 20,
  },
  tension: {
    key: "tension",
    level: 1,
    title: "弦已满弓",
    sub: "锋芒初露 · 杀机微现",
    intensity: 48,
  },
  fire: {
    key: "fire",
    level: 2,
    title: "侵略如火",
    sub: "步步紧逼 · 烈焰压境",
    intensity: 76,
  },
  mate: {
    key: "mate",
    level: 3,
    title: "兵临城下",
    sub: "杀机四伏 · 绝杀将至",
    intensity: 100,
  },
  breakthrough: {
    key: "breakthrough",
    level: 4,
    title: "逆转破阵",
    sub: "破阵而出 · 反客为主",
    intensity: 64,
  },
};

export function computeMood({ evalInfo, tactical, gameOver, result, inCheck, checkedColor, humanColor, historyLen }) {
  // Game over overrides
  if (gameOver && result) {
    if (result.humanWin === true) {
      return {
        ...MOOD_META.breakthrough,
        title: "破阵制胜",
        sub: "云开月明 · 力克离弦",
        intensity: 100,
      };
    }
    if (result.humanWin === false) {
      return {
        ...MOOD_META.mate,
        title: "离弦一箭",
        sub: result.reason === "resign" ? "大势已去 · 投子认负" : "绝杀无解 · 兵败城破",
        intensity: 100,
      };
    }
    return {
      ...MOOD_META.shadow,
      title: "棋逢对手",
      sub: "阴阳相济 · 握手言和",
      intensity: 30,
    };
  }

  const cpEng = evalInfo?.cpEngine ?? null;
  const mateEng = evalInfo?.mateEngine ?? null;
  const humanChecked = Boolean(inCheck && checkedColor === humanColor);
  const sacrificeActive = Boolean(tactical?.isSacrifice || tactical?.sacrificeActive);
  const sharpCapture = Boolean(tactical?.isHeavyCapture);

  // State 3: Crushing / Forced Mate Threat for engine
  if ((mateEng != null && mateEng > 0) || (cpEng != null && cpEng >= 500)) {
    return {
      ...MOOD_META.mate,
      title: mateEng != null && mateEng > 0 ? "离弦一箭" : "兵临城下",
      sub:
        mateEng != null && mateEng > 0
          ? `无处可逃 · ${mateEng} 步杀棋迫近`
          : "杀机四伏 · 绝杀将至",
      intensity: 100,
    };
  }

  // State 4: Human Winning (Breakthrough)
  if ((mateEng != null && mateEng < 0) || (cpEng != null && cpEng <= -150)) {
    return {
      ...MOOD_META.breakthrough,
      title: mateEng != null && mateEng < 0 ? "绝地反杀" : "逆转破阵",
      sub:
        mateEng != null && mateEng < 0
          ? `胜券在握 · ${Math.abs(mateEng)} 步制胜`
          : "破阵而出 · 反客为主",
      intensity: mateEng != null ? 92 : Math.min(90, 50 + Math.round(Math.abs(cpEng || 150) / 10)),
    };
  }

  // State 2: Fierce Attack (engine +2.2..+5.0 OR delivers check OR sacrifice with positive eval)
  if (
    (cpEng != null && cpEng >= 220) ||
    humanChecked ||
    (sacrificeActive && (cpEng == null || cpEng >= 20))
  ) {
    let sub = "步步紧逼 · 烈焰压境";
    if (sacrificeActive) sub = "弃子争先 · 杀意已决";
    else if (humanChecked) sub = "剑指王城 · 压迫如火";
    return {
      ...MOOD_META.fire,
      sub,
      intensity: Math.min(92, 68 + Math.round(Math.max(0, (cpEng || 220) - 200) / 14)),
    };
  }

  // State 1: Tension / Initiative (engine +0.8..+2.2 OR sharp capture / book gambit)
  if ((cpEng != null && cpEng >= 80) || sharpCapture || (evalInfo?.book && historyLen >= 4)) {
    let sub = "锋芒初露 · 压迫渐生";
    if (evalInfo?.book && historyLen >= 4) sub = "弃兵开局 · 暗藏杀招";
    else if (sharpCapture) sub = "短兵相接 · 刀光剑影";
    return {
      ...MOOD_META.tension,
      sub,
      intensity: Math.min(65, 38 + Math.round(Math.max(0, (cpEng || 80) - 60) / 8)),
    };
  }

  // State 0: Shadowed / Balanced / Opening
  return {
    ...MOOD_META.shadow,
    sub:
      evalInfo?.book
        ? "开局定势 · 难知如阴"
        : historyLen < 4
          ? "沉渊蓄势 · 静待开弦"
          : "暗流涌动 · 难知如阴",
    intensity: 20,
  };
}

// Mood visual profiles for the particle canvas
const CANVAS_PROFILES = {
  shadow: {
    emberCount: 16,
    smokeCount: 9,
    speedY: [0.14, 0.36],
    driftX: 0.18,
    emberColors: ["rgba(214, 174, 110, 0.42)", "rgba(116, 168, 148, 0.34)"],
    smokeColors: ["rgba(72, 82, 88, 0.08)", "rgba(118, 98, 74, 0.06)"],
    sizeRange: [1.1, 2.4],
    glow: 6,
  },
  tension: {
    emberCount: 34,
    smokeCount: 10,
    speedY: [0.35, 0.85],
    driftX: 0.32,
    emberColors: ["rgba(235, 134, 62, 0.65)", "rgba(206, 68, 44, 0.58)", "rgba(248, 194, 108, 0.55)"],
    smokeColors: ["rgba(116, 46, 32, 0.09)", "rgba(86, 38, 28, 0.07)"],
    sizeRange: [1.2, 2.8],
    glow: 10,
  },
  fire: {
    emberCount: 62,
    smokeCount: 12,
    speedY: [0.65, 1.55],
    driftX: 0.55,
    emberColors: ["rgba(255, 106, 48, 0.82)", "rgba(232, 46, 38, 0.78)", "rgba(255, 198, 92, 0.72)"],
    smokeColors: ["rgba(148, 28, 22, 0.11)", "rgba(92, 18, 16, 0.09)"],
    sizeRange: [1.3, 3.3],
    glow: 14,
  },
  mate: {
    emberCount: 92,
    smokeCount: 14,
    speedY: [1.05, 2.35],
    driftX: 0.85,
    emberColors: ["rgba(255, 68, 48, 0.92)", "rgba(255, 152, 56, 0.86)", "rgba(255, 224, 130, 0.78)"],
    smokeColors: ["rgba(168, 18, 18, 0.13)", "rgba(74, 10, 12, 0.12)"],
    sizeRange: [1.4, 3.8],
    glow: 18,
  },
  breakthrough: {
    emberCount: 44,
    smokeCount: 10,
    speedY: [0.32, 0.88],
    driftX: 0.28,
    emberColors: ["rgba(126, 224, 218, 0.72)", "rgba(218, 232, 248, 0.65)", "rgba(236, 206, 132, 0.62)"],
    smokeColors: ["rgba(48, 118, 132, 0.09)", "rgba(76, 108, 148, 0.08)"],
    sizeRange: [1.2, 3.0],
    glow: 12,
  },
};

function rand(min, max) {
  return min + Math.random() * (max - min);
}

export class AtmosphereCanvas {
  constructor(canvas) {
    this.canvas = canvas;
    this.ctx = canvas.getContext("2d");
    this.enabled = true;
    this.mood = "shadow";
    this.reducedMotion = window.matchMedia("(prefers-reduced-motion: reduce)").matches;
    this.rafId = null;
    this.width = 0;
    this.height = 0;
    this.dpr = 1;
    this.embers = [];
    this.smokes = [];
    this.bursts = [];
    this.lastTime = 0;

    this._onResize = () => this.resize();
    window.addEventListener("resize", this._onResize, { passive: true });
    this.resize();
    this._syncPopulation();
  }

  resize() {
    this.dpr = Math.min(window.devicePixelRatio || 1, 2);
    this.width = window.innerWidth;
    this.height = window.innerHeight;
    this.canvas.width = Math.floor(this.width * this.dpr);
    this.canvas.height = Math.floor(this.height * this.dpr);
    this.ctx.setTransform(this.dpr, 0, 0, this.dpr, 0, 0);
  }

  setEnabled(enabled) {
    this.enabled = Boolean(enabled);
    if (!this.enabled || this.reducedMotion) {
      this.stop();
      this.ctx.clearRect(0, 0, this.width, this.height);
    } else {
      this._syncPopulation();
      this.start();
    }
  }

  setMood(moodKey) {
    const next = CANVAS_PROFILES[moodKey] ? moodKey : "shadow";
    if (this.mood === next) return;
    this.mood = next;
    this._syncPopulation();
  }

  // Trigger a dramatic brief spark surge on Check / Sacrifice / Heavy Capture
  triggerBurst(kind = "fire") {
    if (!this.enabled || this.reducedMotion) return;
    const count = kind === "mate" ? 36 : 20;
    const palette =
      kind === "breakthrough"
        ? ["rgba(136, 232, 224, 0.9)", "rgba(244, 214, 140, 0.9)"]
        : ["rgba(255, 96, 48, 0.95)", "rgba(255, 198, 92, 0.9)", "rgba(220, 38, 38, 0.9)"];
    for (let i = 0; i < count; i += 1) {
      this.bursts.push({
        x: rand(this.width * 0.12, this.width * 0.88),
        y: rand(this.height * 0.65, this.height * 1.02),
        vx: rand(-1.3, 1.3),
        vy: -rand(2.0, 4.6),
        size: rand(1.6, 3.8),
        alpha: 1,
        decay: rand(0.014, 0.028),
        color: palette[Math.floor(Math.random() * palette.length)],
      });
    }
  }

  _makeEmber(randomY = false) {
    const profile = CANVAS_PROFILES[this.mood];
    const [minS, maxS] = profile.speedY;
    const [minR, maxR] = profile.sizeRange;
    return {
      x: rand(0, this.width),
      y: randomY ? rand(0, this.height) : this.height + rand(10, 80),
      vx: rand(-profile.driftX, profile.driftX),
      vy: -rand(minS, maxS),
      size: rand(minR, maxR),
      phase: rand(0, Math.PI * 2),
      wobble: rand(0.008, 0.025),
      color: profile.emberColors[Math.floor(Math.random() * profile.emberColors.length)],
      life: rand(0.45, 1),
    };
  }

  _makeSmoke(randomPos = false) {
    const profile = CANVAS_PROFILES[this.mood];
    return {
      x: randomPos ? rand(0, this.width) : rand(-120, this.width + 120),
      y: randomPos ? rand(0, this.height) : this.height + rand(80, 200),
      r: rand(120, 280),
      vx: rand(-0.22, 0.22),
      vy: -rand(0.12, 0.32),
      color: profile.smokeColors[Math.floor(Math.random() * profile.smokeColors.length)],
    };
  }

  _syncPopulation() {
    const profile = CANVAS_PROFILES[this.mood];
    while (this.embers.length < profile.emberCount) {
      this.embers.push(this._makeEmber(true));
    }
    if (this.embers.length > profile.emberCount) {
      this.embers.length = profile.emberCount;
    }
    while (this.smokes.length < profile.smokeCount) {
      this.smokes.push(this._makeSmoke(true));
    }
    if (this.smokes.length > profile.smokeCount) {
      this.smokes.length = profile.smokeCount;
    }
    // Re-tint existing particles gradually on mood change
    for (const e of this.embers) {
      e.color = profile.emberColors[Math.floor(Math.random() * profile.emberColors.length)];
    }
    for (const s of this.smokes) {
      s.color = profile.smokeColors[Math.floor(Math.random() * profile.smokeColors.length)];
    }
  }

  start() {
    if (!this.enabled || this.reducedMotion || this.rafId != null) return;
    this.lastTime = performance.now();
    const tick = (now) => {
      if (!this.enabled) {
        this.rafId = null;
        return;
      }
      const dt = Math.min(2.2, Math.max(0.5, (now - this.lastTime) / 16.67));
      this.lastTime = now;
      this.render(dt);
      this.rafId = requestAnimationFrame(tick);
    };
    this.rafId = requestAnimationFrame(tick);
  }

  stop() {
    if (this.rafId != null) {
      cancelAnimationFrame(this.rafId);
      this.rafId = null;
    }
  }

  render(dt) {
    const ctx = this.ctx;
    const profile = CANVAS_PROFILES[this.mood];
    ctx.clearRect(0, 0, this.width, this.height);

    // 1. Drifting ink-smoke / atmospheric mist wisps
    for (let i = 0; i < this.smokes.length; i += 1) {
      const s = this.smokes[i];
      s.x += s.vx * dt;
      s.y += s.vy * dt;
      if (s.y + s.r < -40 || s.x < -s.r * 2 || s.x > this.width + s.r * 2) {
        this.smokes[i] = this._makeSmoke(false);
        continue;
      }
      const grad = ctx.createRadialGradient(s.x, s.y, 0, s.x, s.y, s.r);
      grad.addColorStop(0, s.color);
      grad.addColorStop(1, "rgba(0,0,0,0)");
      ctx.fillStyle = grad;
      ctx.beginPath();
      ctx.arc(s.x, s.y, s.r, 0, Math.PI * 2);
      ctx.fill();
    }

    // 2. Ambient embers / lantern motes / moonlit stardust
    ctx.save();
    ctx.shadowBlur = profile.glow;
    for (let i = 0; i < this.embers.length; i += 1) {
      const e = this.embers[i];
      e.phase += e.wobble * dt;
      e.x += (e.vx + Math.sin(e.phase) * profile.driftX) * dt;
      e.y += e.vy * dt;
      if (e.y < -20 || e.x < -30 || e.x > this.width + 30) {
        this.embers[i] = this._makeEmber(false);
        continue;
      }
      const flicker = 0.65 + 0.35 * Math.sin(e.phase * 2.4);
      ctx.globalAlpha = e.life * flicker;
      ctx.fillStyle = e.color;
      ctx.shadowColor = e.color;
      ctx.beginPath();
      ctx.arc(e.x, e.y, e.size, 0, Math.PI * 2);
      ctx.fill();
    }

    // 3. Transient tactical burst sparks
    for (let i = this.bursts.length - 1; i >= 0; i -= 1) {
      const b = this.bursts[i];
      b.x += b.vx * dt;
      b.y += b.vy * dt;
      b.vy *= 0.985;
      b.alpha -= b.decay * dt;
      if (b.alpha <= 0) {
        this.bursts.splice(i, 1);
        continue;
      }
      ctx.globalAlpha = b.alpha;
      ctx.fillStyle = b.color;
      ctx.shadowColor = b.color;
      ctx.beginPath();
      ctx.arc(b.x, b.y, b.size, 0, Math.PI * 2);
      ctx.fill();
    }
    ctx.restore();
  }
}
