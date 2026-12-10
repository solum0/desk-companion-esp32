class MonitorCapture extends AudioWorkletProcessor {
  constructor() {
    super();
    this.buffer = new Float32Array(960); this.used = 0;
    this.step = sampleRate / 16000;
    this.weight = 0; this.sum = 0;
  }
  process(inputs) {
    const input = inputs[0] && inputs[0][0];
    if (!input) return true;
    for (const sample of input) {
      // 按输入采样覆盖的时间加权平均，44.1/48 kHz 均连续输出 16 kHz。
      let remaining = 1;
      while (remaining > 1e-9) {
        const weight = Math.min(remaining, this.step - this.weight);
        this.sum += sample * weight; this.weight += weight; remaining -= weight;
        if (this.weight >= this.step - 1e-9) {
          this.buffer[this.used++] = this.sum / this.step;
          this.sum = this.weight = 0;
          if (this.used === this.buffer.length) {
            this.port.postMessage(this.buffer, [this.buffer.buffer]);
            this.buffer = new Float32Array(960); this.used = 0;
          }
        }
      }
    }
    return true;
  }
}
registerProcessor('monitor-capture', MonitorCapture);
