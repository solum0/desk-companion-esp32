/* 仅用于本地 UI 验证的静态服务：复刻 app.py 的静态白名单与 CSP 头，
 * 并模拟 /monitor/api/* 的网关行为（状态、画面、音频），不接触生产环境。 */
const http = require('http');
const fs = require('fs');
const path = require('path');

const STATIC_DIR = path.join(__dirname, '..', 'static');
const PORT = Number(process.env.FIXTURE_PORT || 18090);
const ALLOWED = new Set(['index.html', 'library.js', 'library.css', 'entry.js',
  'monitor.html', 'monitor.js', 'monitor.css', 'monitor-worklet.js']);
const CSP = [
  "default-src 'self'", "script-src 'self'", "style-src 'self'",
  "media-src 'self' blob:", "img-src 'self' data: blob:",
  "connect-src 'self' ws: wss:", "worker-src 'self' blob:",
  "object-src 'none'", "base-uri 'none'", "frame-ancestors 'self'"
].join('; ');

/* 用纯 JS 生成一张 240x320 灰度 JPEG，作为画面夹具。 */
function buildJpeg(width, height) {
  const zig = [0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
    35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63];
  const q = [16,11,10,16,24,40,51,61,12,12,14,19,26,58,60,55,14,13,16,24,40,57,69,56,14,17,22,29,51,87,80,62,
    18,22,37,56,68,109,103,77,24,35,55,64,81,104,113,92,49,64,78,87,103,121,120,101,72,92,95,98,112,100,103,99];
  const bitsDc = [0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0];
  const valsDc = [0,1,2,3,4,5,6,7,8,9,10,11];
  const bitsAc = [0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,0x7d];
  const valsAc = [0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
    0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,
    0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
    0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
    0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
    0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
    0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,
    0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,
    0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
    0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa];
  const cos = [];
  for (let x = 0; x < 8; x++) { cos.push([]); for (let u = 0; u < 8; u++) cos[x].push(Math.cos((2*x+1)*u*Math.PI/16)); }
  function codes(bits, values) {
    const table = new Map(); let code = 0, index = 0;
    for (let len = 1; len <= 16; len++) {
      for (let i = 0; i < bits[len-1]; i++) { table.set(values[index++], [code, len]); code++; }
      code <<= 1;
    }
    return table;
  }
  const dcCodes = codes(bitsDc, valsDc), acCodes = codes(bitsAc, valsAc);
  const out = [0xFF, 0xD8];
  const push = (...b) => out.push(...b);
  push(0xFF,0xC0,0x00,0x0B,0x08, (height>>8)&255, height&255, (width>>8)&255, width&255, 0x01, 0x01, 0x11, 0x00);
  push(0xFF,0xC4,0x00,0x1F,0x00, ...bitsDc, ...valsDc);
  push(0xFF,0xC4,0x00,0xB5,0x10, ...bitsAc, ...valsAc);
  push(0xFF,0xDB,0x00,0x43,0x00, ...q);
  push(0xFF,0xDA,0x00,0x08,0x01,0x01,0x00,0x00,0x3F,0x00);
  let bits = 0, count = 0;
  const emit = (code, len) => {
    for (let s = len - 1; s >= 0; s--) {
      bits = (bits << 1) | ((code >> s) & 1); count++;
      if (count === 8) { out.push(bits & 255); if ((bits & 255) === 0xFF) out.push(0x00); bits = count = 0; }
    }
  };
  const mag = v => { const size = v === 0 ? 0 : Math.floor(Math.log2(Math.abs(v))) + 1; return [size, v < 0 ? v + (1 << size) - 1 : v]; };
  const pixel = (x, y) => Math.min(255, Math.trunc(30 + y * 180 / height) + (((x / 12) | 0) % 2 ? 40 : 0));
  let prev = 0;
  for (let by = 0; by < height; by += 8) {
    for (let bx = 0; bx < width; bx += 8) {
      const block = [];
      for (let y = 0; y < 8; y++) for (let x = 0; x < 8; x++)
        block.push(pixel(Math.min(bx+x, width-1), Math.min(by+y, height-1)) - 128);
      const coeff = new Array(64).fill(0);
      for (let v = 0; v < 8; v++) for (let u = 0; u < 8; u++) {
        let s = 0;
        for (let y = 0; y < 8; y++) for (let x = 0; x < 8; x++) s += block[y*8+x] * cos[x][u] * cos[y][v];
        const cu = u === 0 ? 1/Math.SQRT2 : 1, cv = v === 0 ? 1/Math.SQRT2 : 1;
        coeff[v*8+u] = 0.25 * cu * cv * s;
      }
      const ordered = new Array(64);
      for (let i = 0; i < 64; i++) ordered[i] = Math.round(coeff[zig[i]] / q[i]);
      const [ds, dv] = mag(ordered[0] - prev); prev = ordered[0];
      emit(...dcCodes.get(ds)); if (ds) emit(dv, ds);
      let run = 0;
      for (let i = 1; i < 64; i++) {
        if (ordered[i] === 0) { run++; continue; }
        while (run > 15) { emit(...acCodes.get(0xF0)); run -= 16; }
        const [s, v] = mag(ordered[i]); emit(...acCodes.get((run << 4) | s)); emit(v, s); run = 0;
      }
      if (run) emit(...acCodes.get(0x00));
    }
  }
  while (count) emit(1, 1);
  out.push(0xFF, 0xD9);
  return Buffer.from(out);
}

const JPEG = buildJpeg(240, 320);
console.log('fixture jpeg bytes', JPEG.length);

function header(res, type) {
  res.setHeader('Content-Security-Policy', CSP);
  res.setHeader('Content-Type', type);
  res.setHeader('Cache-Control', 'no-store');
}

const server = http.createServer((req, res) => {
  const url = new URL(req.url, 'http://127.0.0.1');
  const pathname = url.pathname;

  if (pathname === '/monitor/api/devices') {
    header(res, 'application/json');
    res.end(JSON.stringify({devices: [{id: 'aa:bb:cc:dd:ee:ff', name: 'fixture-device', online: true}]}));
    return;
  }
  if (pathname === '/monitor/api/ticket') {
    header(res, 'application/json');
    res.end(JSON.stringify({ticket: 'fixture-ticket'}));
    return;
  }
  if (pathname === '/xiaozhi/agent/list') {
    header(res, 'application/json');
    res.end(JSON.stringify({code: 0, data: [{id: 'a'.repeat(32), agentName: 'xiaozhi'}]}));
    return;
  }
  if (pathname.startsWith('/music-library/') || pathname === '/music-library') {
    const name = pathname === '/music-library/' || pathname === '/music-library'
      ? 'index.html' : pathname.slice('/music-library/'.length);
    if (!ALLOWED.has(name)) { res.statusCode = 404; res.end('not found'); return; }
    const file = path.join(STATIC_DIR, name);
    const type = name.endsWith('.css') ? 'text/css' : name.endsWith('.js') ? 'text/javascript' : 'text/html';
    header(res, type);
    res.end(fs.readFileSync(file));
    return;
  }
  res.statusCode = 404;
  res.end('not found');
});

server.on('upgrade', (req, socket) => {
  const url = new URL(req.url, 'http://127.0.0.1');
  if (url.pathname !== '/monitor/api/ws') { socket.destroy(); return; }
  const key = req.headers['sec-websocket-key'];
  const accept = require('crypto').createHash('sha1')
    .update(key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest('base64');
  socket.write('HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n' +
    'Connection: Upgrade\r\nSec-WebSocket-Accept: ' + accept + '\r\n\r\n');
  const send = (opcode, payload) => {
    const head = [0x80 | opcode];
    if (payload.length < 126) head.push(payload.length);
    else { head.push(126, (payload.length >> 8) & 255, payload.length & 255); }
    socket.write(Buffer.concat([Buffer.from(head), payload]));
  };
  send(0x1, Buffer.from(JSON.stringify({type: 'status', state: 'ready'})));
  let n = 0;
  const timer = setInterval(() => {
    if (socket.destroyed) { clearInterval(timer); return; }
    // 模拟设备画面帧（网关原样透传 "F" + JPEG）
    send(0x2, Buffer.concat([Buffer.from('F'), JPEG]));
    if (++n >= 4) { clearInterval(timer); }
  }, 400);
  socket.on('close', () => clearInterval(timer));
  socket.on('error', () => clearInterval(timer));
});

server.listen(PORT, '127.0.0.1', () => {
  console.log('ui fixture on http://127.0.0.1:' + PORT + '/music-library/monitor.html');
});
