// Pure Web Audio API procedural sound engine for Lixian Web Board (100% offline)

class SoundEngine {
  constructor() {
    this.ctx = null;
    this.enabled = true;
    this.noiseBuffer = null;
  }

  setEnabled(flag) {
    this.enabled = Boolean(flag);
  }

  unlock() {
    if (!this.enabled) return null;
    const AudioCtx = window.AudioContext || window.webkitAudioContext;
    if (!AudioCtx) return null;
    if (!this.ctx) {
      this.ctx = new AudioCtx();
    }
    if (this.ctx.state === "suspended") {
      this.ctx.resume().catch(() => {});
    }
    if (!this.noiseBuffer && this.ctx) {
      const length = Math.floor(this.ctx.sampleRate * 0.25);
      const buffer = this.ctx.createBuffer(1, length, this.ctx.sampleRate);
      const data = buffer.getChannelData(0);
      for (let i = 0; i < length; i += 1) {
        data[i] = Math.random() * 2 - 1;
      }
      this.noiseBuffer = buffer;
    }
    return this.ctx;
  }

  _woodClack(ctx, startTime, { pitch = 210, gain = 0.22, bright = 1400 } = {}) {
    // Filtered woody attack transient
    if (this.noiseBuffer) {
      const src = ctx.createBufferSource();
      src.buffer = this.noiseBuffer;
      const bp = ctx.createBiquadFilter();
      bp.type = "bandpass";
      bp.frequency.setValueAtTime(bright, startTime);
      bp.Q.setValueAtTime(2.6, startTime);

      const env = ctx.createGain();
      env.gain.setValueAtTime(0.0001, startTime);
      env.gain.linearRampToValueAtTime(gain * 0.85, startTime + 0.003);
      env.gain.exponentialRampToValueAtTime(0.0001, startTime + 0.042);

      src.connect(bp);
      bp.connect(env);
      env.connect(ctx.destination);
      src.start(startTime);
      src.stop(startTime + 0.05);
    }

    // Hollow wooden body resonance
    const osc = ctx.createOscillator();
    osc.type = "triangle";
    osc.frequency.setValueAtTime(pitch * 1.35, startTime);
    osc.frequency.exponentialRampToValueAtTime(pitch * 0.55, startTime + 0.065);

    const env = ctx.createGain();
    env.gain.setValueAtTime(0.0001, startTime);
    env.gain.linearRampToValueAtTime(gain, startTime + 0.004);
    env.gain.exponentialRampToValueAtTime(0.0001, startTime + 0.075);

    osc.connect(env);
    env.connect(ctx.destination);
    osc.start(startTime);
    osc.stop(startTime + 0.085);
  }

  playMove() {
    const ctx = this.unlock();
    if (!ctx) return;
    const now = ctx.currentTime;
    this._woodClack(ctx, now, { pitch: 225, gain: 0.2, bright: 1500 });
  }

  playCastle() {
    const ctx = this.unlock();
    if (!ctx) return;
    const now = ctx.currentTime;
    this._woodClack(ctx, now, { pitch: 215, gain: 0.19, bright: 1450 });
    this._woodClack(ctx, now + 0.085, { pitch: 250, gain: 0.21, bright: 1750 });
  }

  playCapture(heavy = false) {
    const ctx = this.unlock();
    if (!ctx) return;
    const now = ctx.currentTime;
    this._woodClack(ctx, now, {
      pitch: heavy ? 165 : 185,
      gain: heavy ? 0.32 : 0.26,
      bright: heavy ? 1950 : 1650,
    });

    // Low tactile board thump
    const thump = ctx.createOscillator();
    thump.type = "sine";
    thump.frequency.setValueAtTime(heavy ? 128 : 145, now);
    thump.frequency.exponentialRampToValueAtTime(48, now + 0.12);

    const env = ctx.createGain();
    env.gain.setValueAtTime(0.0001, now);
    env.gain.linearRampToValueAtTime(heavy ? 0.3 : 0.2, now + 0.006);
    env.gain.exponentialRampToValueAtTime(0.0001, now + 0.14);

    thump.connect(env);
    env.connect(ctx.destination);
    thump.start(now);
    thump.stop(now + 0.16);
  }

  playCheckOrSacrifice(isSacrifice = false) {
    const ctx = this.unlock();
    if (!ctx) return;
    const now = ctx.currentTime;

    // Grounded impact first
    this._woodClack(ctx, now, { pitch: 175, gain: 0.26, bright: 2100 });

    // Tense metallic bowstring / blade chime ("离弦之箭")
    const base = isSacrifice ? 440 : 523.25;
    const ratios = isSacrifice ? [1, 1.498, 2.24] : [1, 1.5, 2.02];
    ratios.forEach((ratio, idx) => {
      const osc = ctx.createOscillator();
      osc.type = idx === 0 ? "triangle" : "sine";
      const freq = base * ratio;
      osc.frequency.setValueAtTime(freq * (isSacrifice ? 0.96 : 1.02), now + 0.01);
      osc.frequency.exponentialRampToValueAtTime(freq, now + 0.09);

      const lp = ctx.createBiquadFilter();
      lp.type = "lowpass";
      lp.frequency.setValueAtTime(3600, now + 0.01);
      lp.frequency.exponentialRampToValueAtTime(900, now + 0.55);

      const env = ctx.createGain();
      const peak = (isSacrifice ? 0.14 : 0.11) / (idx + 1);
      env.gain.setValueAtTime(0.0001, now + 0.01);
      env.gain.linearRampToValueAtTime(peak, now + 0.025);
      env.gain.exponentialRampToValueAtTime(0.0001, now + 0.62);

      osc.connect(lp);
      lp.connect(env);
      env.connect(ctx.destination);
      osc.start(now + 0.01);
      osc.stop(now + 0.65);
    });
  }

  playCheckmate(humanWin = false) {
    const ctx = this.unlock();
    if (!ctx) return;
    const now = ctx.currentTime;

    if (humanWin) {
      // Luminous jade bell major fifth chord
      const freqs = [293.66, 440, 587.33, 739.99];
      freqs.forEach((f, idx) => {
        const osc = ctx.createOscillator();
        osc.type = idx < 2 ? "triangle" : "sine";
        osc.frequency.setValueAtTime(f, now + idx * 0.05);

        const env = ctx.createGain();
        env.gain.setValueAtTime(0.0001, now + idx * 0.05);
        env.gain.linearRampToValueAtTime(0.13 / (1 + idx * 0.35), now + idx * 0.05 + 0.02);
        env.gain.exponentialRampToValueAtTime(0.0001, now + 1.55);

        osc.connect(env);
        env.connect(ctx.destination);
        osc.start(now + idx * 0.05);
        osc.stop(now + 1.6);
      });
    } else {
      // Deep resonant temple gong + dark fifth drone
      const partials = [
        { freq: 98, gain: 0.28, dur: 1.9, type: "sine" },
        { freq: 146.83, gain: 0.16, dur: 1.6, type: "triangle" },
        { freq: 233.08, gain: 0.09, dur: 1.25, type: "sine" },
        { freq: 311.13, gain: 0.06, dur: 0.95, type: "sine" },
      ];
      partials.forEach((p) => {
        const osc = ctx.createOscillator();
        osc.type = p.type;
        osc.frequency.setValueAtTime(p.freq * 1.015, now);
        osc.frequency.exponentialRampToValueAtTime(p.freq * 0.992, now + p.dur);

        const env = ctx.createGain();
        env.gain.setValueAtTime(0.0001, now);
        env.gain.linearRampToValueAtTime(p.gain, now + 0.025);
        env.gain.exponentialRampToValueAtTime(0.0001, now + p.dur);

        osc.connect(env);
        env.connect(ctx.destination);
        osc.start(now);
        osc.stop(now + p.dur + 0.05);
      });
    }
  }

  playFlip() {
    const ctx = this.unlock();
    if (!ctx) return;
    const now = ctx.currentTime;
    this._woodClack(ctx, now, { pitch: 310, gain: 0.08, bright: 1900 });
  }
}

export const soundEngine = new SoundEngine();
