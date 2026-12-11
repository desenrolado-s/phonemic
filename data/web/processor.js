class PhoneMicProcessor extends AudioWorkletProcessor {
  constructor() {
    super();
    this.targetRate = 48000;
    this.chunkSamples = 480; /* 10ms @ 48kHz */
    this.outBuf = new Int16Array(this.chunkSamples);
    this.outIdx = 0;
    this.gain = 1.0;
    this.muted = false;
    this.phase = 0;
    this.lastSample = 0;
    this.meterCounter = 0;
    this.peak = 0;

    this.port.onmessage = (e) => {
      if (e.data && typeof e.data.gain === 'number') this.gain = e.data.gain;
      if (e.data && typeof e.data.muted === 'boolean') this.muted = e.data.muted;
    };
  }

  pushOutput(sampleFloat) {
    let s = this.muted ? 0 : sampleFloat * this.gain;
    if (s > 1) s = 1;
    else if (s < -1) s = -1;

    const abs = s < 0 ? -s : s;
    if (abs > this.peak) this.peak = abs;

    this.outBuf[this.outIdx++] = (s * 32767) | 0;
    if (this.outIdx >= this.chunkSamples) {
      const copy = new Int16Array(this.outBuf);
      this.port.postMessage({ pcm: copy.buffer, peak: this.peak }, [copy.buffer]);
      this.outIdx = 0;
      this.peak = 0;
    }
  }

  process(inputs) {
    const input = inputs[0];
    if (!input || input.length === 0 || !input[0]) return true;
    const ch = input[0];
    const inRate = sampleRate;

    if (inRate === this.targetRate) {
      for (let i = 0; i < ch.length; i++) {
        this.pushOutput(ch[i]);
      }
    } else {
      const step = inRate / this.targetRate;
      while (this.phase < ch.length) {
        const idx = Math.floor(this.phase);
        const frac = this.phase - idx;
        const s0 = idx === 0 ? this.lastSample : ch[idx - 1];
        const s1 = ch[idx];
        this.pushOutput(s0 + (s1 - s0) * frac);
        this.phase += step;
      }
      this.phase -= ch.length;
      this.lastSample = ch[ch.length - 1];
    }
    return true;
  }
}

registerProcessor('phonemic-processor', PhoneMicProcessor);
