// 运行真实工作线程：验证声卡采样率、跨 128 样本块的连续性与 60 ms 分包。
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const source = fs.readFileSync(path.join(__dirname, '../static/monitor-worklet.js'), 'utf8');
for (const rate of [16000, 24000, 44100, 48000, 96000]) {
  const packets = [];
  let Processor;
  vm.runInNewContext(source, {
    sampleRate: rate, Float32Array,
    AudioWorkletProcessor: class { constructor() { this.port = {postMessage: data => packets.push(data)}; } },
    registerProcessor: (name, cls) => { Processor = cls; }
  });
  const processor = new Processor();
  // 3 秒包含 50 个 60 ms 帧；不同输入块不能引入采样相位漂移。
  for (let start = 0; start < rate * 3; start += 128) {
    const input = new Float32Array(Math.min(128, rate * 3 - start));
    input.fill(.25);
    processor.process([[input]]);
  }
  assert.equal(packets.length, 50, 'frame count at ' + rate);
  assert.equal(processor.used, 0, 'no sample drift at ' + rate);
  for (const packet of packets) {
    assert.equal(packet.length, 960);
    assert.ok(packet.every(value => Math.abs(value - .25) < 1e-6));
  }
  console.log(rate + ' Hz -> 16 kHz: 50 continuous 60 ms frames, OK');
}
