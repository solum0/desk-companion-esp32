'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const path = require('node:path');
const source = fs.readFileSync(path.join(__dirname, '../static/monitor.js'), 'utf8');
const context = {};
vm.runInNewContext(source.slice(0, source.indexOf('const $ =')) + '\nthis.Buffer = MonitorFrameBuffer;', context);
const Player = context.Buffer;
const percentile = (values, p) => values.sort((a,b) => a-b)[Math.floor((values.length-1)*p)];
function simulate(arrivals) {
  const player = new Player(), shown = [], gaps = [], ages = [];
  let index = 0, last = null, maxQueue = 0;
  for (let now = 0; now < arrivals.at(-1) + 1500; now += 1000 / 60) {
    while (index < arrivals.length && arrivals[index] <= now) {
      player.push({id:index, at:arrivals[index]}, arrivals[index]); index++;
    }
    maxQueue = Math.max(maxQueue, player.queue.length);
    const frame = player.take(now);
    if (frame === null) continue;
    assert(frame.id > (shown.at(-1)?.id ?? -1), 'frames remain ordered without duplicates');
    if (last !== null) assert(now - last >= 1000/24 - 1000/60 - 1e-6, 'no burst catch-up');
    if (last !== null && now > 1500 && now < arrivals.at(-1)) gaps.push(now - last);
    shown.push({id:frame.id, at:now}); ages.push(now - frame.at); last = now;
  }
  assert(maxQueue <= 30); assert(Math.max(...ages) <= 1200 + 1e-6);
  return {shown:shown.length, dropped:player.dropped, p95:percentile(gaps,.95), maximum:Math.max(...gaps)};
}
const player = new Player();
for (let i = 0; i < 10; i++) player.push(i, i * 50);
assert.equal(player.take(499), null);
assert.equal(player.take(500), 0);
assert.equal(player.take(501), null);
player.reset(); assert.equal(player.take(600), null);
player.push('new-session', 600); assert.equal(player.take(1099), null);
assert.equal(player.take(1100), 'new-session');
assert.equal(player.take(1200), null);
assert.equal(player.take(1400), null);
player.push('after-stall', 1500); assert.equal(player.take(1999), null);
assert.equal(player.take(2000), 'after-stall');
for (let i = 0; i < 100; i++) player.push(i, 2100);
assert.equal(player.queue.length, 30); assert.equal(player.dropped, 70);
assert.equal(player.take(4000), null); assert.equal(player.queue.length, 0);
// Four JPEGs arrive together every 200 ms: display must spread them over time.
const bursts = Array.from({length:400}, (_,i) => Math.floor(i/4)*200);
const burst = simulate(bursts);
assert(burst.p95 < 70, JSON.stringify(burst));
assert(burst.shown > 380 && burst.dropped === 0, JSON.stringify(burst));
const slow = simulate(Array.from({length:80}, (_,i) => i*400));
assert(slow.shown >= 75 && slow.dropped === 0, JSON.stringify(slow));
console.log('PASS bounded buffer, FIFO, prebuffer/rebuffer, reset, pause, burst pacing and sustained slow source');
for (const file of process.argv.slice(2)) {
  const result = fs.readFileSync(file, 'utf8').split(/\r?\n/).filter(line => line.startsWith('{')).map(line=>JSON.parse(line)).find(item=>item.frame_arrivals);
  const playback = simulate(result.frame_arrivals.map(at=>at*1000));
  console.log(JSON.stringify({file, received_gap_ms:result.frame_gap_ms, simulated_playback:playback}));
}
async function decodeLifecycle() {
  const elements = new Map(), images = [], urls = new Set();
  const document = {getElementById(id) {
    if (!elements.has(id)) elements.set(id, {value:'', classList:{add(){},remove(){}},
      addEventListener(){}, removeAttribute(name){delete this[name];}});
    return elements.get(id);
  }};
  const browser = {
    document, location:{search:'',href:'http://fixture/'}, URLSearchParams,
    localStorage:{getItem(){return '';}}, window:{addEventListener(){}},
    performance:{now:()=>1000}, setInterval(){},
    requestAnimationFrame(){return 1;}, cancelAnimationFrame(){},
    URL:{createObjectURL(){const url='blob:'+urls.size; urls.add(url); return url;},revokeObjectURL(url){urls.delete(url);}},
    Image:class { decode(){return new Promise((resolve,reject)=>images.push({resolve,reject}));} }
  };
  vm.createContext(browser); vm.runInContext(source, browser);
  let pending = vm.runInContext('active=true; decodeFrame({})', browser);
  vm.runInContext('resetFrame()', browser);
  images.shift().resolve(); await pending;
  assert.equal(elements.get('frame').src, undefined); assert.equal(urls.size, 0);
  pending = vm.runInContext('decodeFrame({})', browser);
  images.shift().resolve(); await pending;
  const previous = elements.get('frame').src;
  assert(previous); assert.equal(urls.size,1);
  pending = vm.runInContext('decodeFrame({})', browser);
  images.shift().reject(new Error('broken JPEG')); await pending;
  assert.equal(elements.get('frame').src,previous); assert.equal(urls.size,1);
  assert.equal(vm.runInContext('presentedFrames.length',browser),1, 'failed JPEG cannot inflate FPS');
  pending = vm.runInContext('decodeFrame({})', browser);
  await vm.runInContext('stop()', browser);
  images.shift().resolve(); await pending;
  assert.equal(elements.get('frame').src, undefined); assert.equal(urls.size,0);
  assert.equal(vm.runInContext('presentedFrames.length',browser),0);
  console.log('PASS decoder: stale completion/reset/stop cannot repaint, decode failure preserves last image, object URLs released, no false FPS');
}
decodeLifecycle().catch(error=>{console.error(error);process.exitCode=1;});
