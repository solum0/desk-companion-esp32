'use strict';
/* 有界播放缓冲吸收突发到帧，按实际接收能力调节播放节奏，不补帧。
 * 独立于 DOM 和解码器，停止/重连时可完整清空。 */
class MonitorFrameBuffer {
  constructor() { this.reset(); }
  reset() {
    this.queue = []; this.arrivals = []; this.readyAt = null; this.due = null;
    this.interval = 1000 / 16; this.rateAt = null; this.dropped = 0;
  }
  push(frame, now) {
    if (this.readyAt === null) this.readyAt = now + 500;
    this.queue.push({frame, at:now});
    this.arrivals.push(now);
    while (this.arrivals.length > 120 || (this.arrivals.length > 2 && this.arrivals[0] < now - 3000)) this.arrivals.shift();
    while (this.queue.length > 30) { this.queue.shift(); this.dropped++; }
  }
  take(now) {
    while (this.queue.length && this.queue[0].at < now - 1200) { this.queue.shift(); this.dropped++; }
    if (this.due !== null && now < this.due) return null;
    if (!this.queue.length) { this.readyAt = null; this.due = null; return null; }
    if (now < this.readyAt || (this.due !== null && now < this.due)) return null;
    if (this.rateAt === null || now - this.rateAt >= 500) {
      const n = this.arrivals.length;
      if (n > 1 && this.arrivals[n - 1] > this.arrivals[0]) {
        const rate = Math.max(1, Math.min(24, (n - 1) * 1000 / (this.arrivals[n - 1] - this.arrivals[0])));
        const interval = 1000 / rate;
        this.interval = this.rateAt === null ? interval : this.interval * .8 + interval * .2;
      }
      this.rateAt = now;
    }
    /* 库存反馈每帧更新，网络突然变慢时先减速，避免耗尽后频繁重新缓冲。 */
    const correction = Math.max(.4, Math.min(1.15, 1 + (this.queue.length - 500 / this.interval) * .075));
    const interval = Math.max(1000 / 24, this.interval / correction);
    /* 后台页面/慢解码回来后不突发追赶，最多显示一帧。 */
    this.due = (this.due !== null && now - this.due < interval ? this.due : now) + interval;
    return this.queue.shift().frame;
  }
}
const $ = id => document.getElementById(id);
const agentId = new URLSearchParams(location.search).get('agentId');
const roleUrl = agentId && /^[a-f0-9]{32}$/.test(agentId) ? '/#/role-config?agentId=' + agentId : '/#/home';
$('back-link').href = roleUrl;
$('role-link').href = roleUrl;
$('music-link').href = '/music-library/' + (agentId ? '?agentId=' + encodeURIComponent(agentId) : '');
let socket, frameUrl, frameTime = 0, stream, captureContext, captureNode, captureSource, encoder, decoder, playContext;
let audioClock = 0, inputClock = 0, playAt = 0, connecting = false, active = false;
let captureStarting = false, stopping = false, captureGeneration = 0;
let decodingFrame = false, frameGeneration = 0, frameTick = null;
const frameBuffer = new MonitorFrameBuffer();
let presentedFrames = [], receivedFrames = [];
let rateWindowStarted = null;
const playingSources = new Set();
let availableDevices = [];

function token() {
  const raw = localStorage.getItem('token') || '';
  try { const value = JSON.parse(raw); return typeof value === 'string' ? value : value.token || ''; }
  catch { return raw; }
}
function status(message) { $('status').textContent = message; }
function audioStatus(message) { $('audio-status').textContent = message; }
async function api(path, options = {}) {
  const response = await fetch('/monitor/api/' + path, {
    ...options, headers: {Authorization: 'Bearer ' + token(), ...(options.headers || {})}
  });
  if (response.status === 401) $('login').classList.remove('hidden');
  if (!response.ok) throw new Error((await response.text()).slice(0, 180) || '请求失败');
  return response.json();
}
function setButtons() {
  $('start').disabled = stopping || connecting || active || !availableDevices.some(device => device.key === $('device').value && device.online);
  $('stop').disabled = !connecting && !active;
  $('device').disabled = connecting || active;
  $('refresh').disabled = connecting || active || stopping;
  $('microphone').disabled = !active || captureStarting;
  $('speaker').disabled = !active;
}
async function loadDevices() {
  $('refresh').disabled = true;
  try {
    let agents;
    if (agentId && /^[a-f0-9]{32}$/.test(agentId)) {
      agents = [{id: agentId, agentName: ''}];
    } else {
      const response = await fetch('/xiaozhi/agent/list', {headers:{Authorization:'Bearer ' + token()}});
      const result = await response.json();
      if (!response.ok || result.code !== 0 || !Array.isArray(result.data)) throw new Error('角色列表读取失败');
      agents = result.data;
    }
    const groups = await Promise.all(agents.map(async agent => {
      const {devices} = await api('devices?agentId=' + encodeURIComponent(agent.id));
      return devices.map(device => ({...device, agentId:agent.id,
        key:agent.id + '|' + device.id, roleName:agent.agentName || ''}));
    }));
    availableDevices = groups.flat();
    const selected = $('device').value;
    $('device').replaceChildren();
    for (const device of availableDevices) {
      const option = new Option((device.roleName ? device.roleName + ' · ' : '') +
        device.name + (device.online ? ' · 在线' : ' · 离线'), device.key);
      option.disabled = !device.online;
      $('device').add(option);
    }
    if (selected && availableDevices.some(device => device.key === selected && device.online)) $('device').value = selected;
    else $('device').value = availableDevices.find(device => device.online)?.key || '';
    if (!availableDevices.some(device => device.online)) status('当前账号没有在线设备');
    else status('选择设备后打开监控');
    setButtons();
  } catch (error) { status('设备列表获取失败：' + error.message); }
  finally { $('refresh').disabled = connecting || active; setButtons(); }
}
function resetFrame() {
  frameGeneration++;
  frameBuffer.reset();
  if (frameTick !== null) cancelAnimationFrame(frameTick);
  frameTick = null;
  frameTime = 0;
  presentedFrames = []; receivedFrames = []; rateWindowStarted = null;
  $('frame-rate').textContent = '';
  if (frameUrl) URL.revokeObjectURL(frameUrl);
  frameUrl = null;
  $('frame').removeAttribute('src');
  $('frame').classList.add('hidden');
  $('placeholder').classList.remove('hidden');
  $('live').classList.add('hidden');
  $('frame-age').textContent = '';
}
function showFrame(blob) {
  if (!active) return;
  const now = performance.now();
  if (rateWindowStarted === null) rateWindowStarted = now;
  receivedFrames.push(now);
  frameBuffer.push(blob, now);
  if (frameTick === null) frameTick = requestAnimationFrame(pumpFrame);
}
function pumpFrame(now) {
  frameTick = null;
  if (!active) return;
  frameTick = requestAnimationFrame(pumpFrame);
  if (decodingFrame) return;
  const next = frameBuffer.take(now);
  if (next !== null) void decodeFrame(next);
}
/* 串行解码；播放时钟控制展示速度，迟到的旧会话不能重新显示。 */
async function decodeFrame(next) {
  decodingFrame = true;
  const generation = frameGeneration;
  const url = URL.createObjectURL(next);
  const image = new Image(); image.src = url;
  try {
    await image.decode();
    if (!active || generation !== frameGeneration) { URL.revokeObjectURL(url); return; }
    const previous = frameUrl;
    frameUrl = url;
    $('frame').src = url;
    if (previous) URL.revokeObjectURL(previous);
    frameTime = Date.now();
    presentedFrames.push(performance.now());
    $('frame-age').textContent = '刚刚';
    $('frame').classList.remove('hidden');
    $('placeholder').classList.add('hidden');
    $('live').classList.remove('hidden');
  } catch {
    URL.revokeObjectURL(url);
    if (active && generation === frameGeneration) $('frame-age').textContent = '画面解码失败，等待下一帧';
  } finally { decodingFrame = false; }
}
async function stopMicrophone() {
  captureGeneration++;
  captureStarting = false;
  if (captureSource) { captureSource.disconnect(); captureSource = null; }
  if (captureNode) { captureNode.disconnect(); captureNode.port.onmessage = null; captureNode = null; }
  if (encoder) { if (encoder.state !== 'closed') encoder.close(); encoder = null; }
  if (stream) { stream.getTracks().forEach(track => track.stop()); stream = null; }
  const context = captureContext; captureContext = null;
  if (context && context.state !== 'closed') await context.close();
  $('microphone').textContent = '打开电脑麦克风';
  setButtons();
}
async function stop() {
  stopping = true; connecting = false; active = false; setButtons();
  if (socket) { const ws = socket; socket = null; ws.close(); }
  resetFrame();
  await stopMicrophone();
  if (decoder) { if (decoder.state !== 'closed') decoder.close(); decoder = null; }
  const context = playContext; playContext = null;
  if (context && context.state !== 'closed') await context.close();
  playingSources.clear();
  audioClock = inputClock = playAt = 0;
  $('speaker').textContent = '打开电脑声音';
  audioStatus('尚未连接');
  stopping = false; setButtons();
}
function submitCaptureFrame(samples, rate) {
  if (!encoder || encoder.state !== 'configured' || samples.length === 0) return;
  const frame = new AudioData({format:'f32-planar',sampleRate:rate,numberOfFrames:samples.length,
    numberOfChannels:1,timestamp:inputClock,data:samples});
  inputClock += Math.round(samples.length * 1e6 / rate);
  encoder.encode(frame); frame.close();
}
function playSamples(data) {
  if (!playContext || !active || playContext.state !== 'running') { data.close(); return; }
  const samples = new Float32Array(data.numberOfFrames);
  data.copyTo(samples, {planeIndex: 0, format: 'f32-planar'});
  const buffer = playContext.createBuffer(1, samples.length, data.sampleRate);
  buffer.getChannelData(0).set(samples);
  const source = playContext.createBufferSource();
  source.buffer = buffer; source.connect(playContext.destination);
  playAt = Math.max(playAt, playContext.currentTime + .08);
  if (playAt - playContext.currentTime < .6) {
    playingSources.add(source);
    source.onended = () => playingSources.delete(source);
    source.start(playAt); playAt += buffer.duration;
  }
  data.close();
}
async function prepareAudio() {
  if (!window.AudioDecoder) {
    audioStatus('此浏览器不支持实时 Opus，请使用最新版 Chrome 或 Edge'); return;
  }
  try {
    const context = playContext;
    const support = await AudioDecoder.isConfigSupported({codec:'opus',sampleRate:16000,numberOfChannels:1});
    if (!support.supported) throw new Error('Opus 解码不可用');
    if (!active || !context || context !== playContext) return;
    decoder = new AudioDecoder({output:playSamples,error:error=>audioStatus('设备音频播放失败：'+error.message)});
    decoder.configure(support.config);
    audioStatus(playContext.state === 'running' ? '可听到设备声音' : '点击“打开电脑声音”开始收听');
    $('speaker').textContent = playContext.state === 'running' ? '关闭电脑声音' : '打开电脑声音';
  } catch (error) { audioStatus('音频初始化失败：' + error.message); }
}
function receive(data) {
  const bytes = new Uint8Array(data);
  if (bytes[0] === 70 && bytes.length > 3) {
    showFrame(new Blob([bytes.subarray(1)], {type:'image/jpeg'}));
  } else if (bytes[0] === 65 && decoder && decoder.state === 'configured') {
    try { decoder.decode(new EncodedAudioChunk({type:'key',timestamp:audioClock,data:bytes.subarray(1)})); audioClock += 60000; }
    catch { audioStatus('设备音频数据无法解码'); }
  }
}
async function start() {
  if (connecting || active || stopping) return;
  const device = availableDevices.find(item => item.key === $('device').value && item.online);
  if (!device) { status('请先选择在线设备'); return; }
  connecting = true; setButtons(); status('等待设备确认空闲状态…');
  /* 在点击事件中解锁播放，不能等 WebSocket ready 后才创建音频上下文。 */
  try { playContext = new AudioContext(); void playContext.resume().catch(() => {}); }
  catch (error) { audioStatus('电脑声音不可用：' + error.message); }
  try {
    const {ticket} = await api('ticket', {method:'POST',headers:{'Content-Type':'application/json'},
      body:JSON.stringify({agentId:device.agentId,deviceId:device.id})});
    if (!connecting) return;
    const url = new URL('/monitor/api/ws', location.href);
    url.protocol = location.protocol === 'https:' ? 'wss:' : 'ws:';
    url.searchParams.set('ticket', ticket);
    const ws = new WebSocket(url); ws.binaryType = 'arraybuffer'; socket = ws;
    ws.onmessage = async event => {
      if (socket !== ws) return;
      if (typeof event.data !== 'string') { receive(event.data); return; }
      const message = JSON.parse(event.data);
      if (message.type !== 'status') return;
      if (message.state === 'ready') {
        connecting = false; active = true; setButtons(); status('设备在拍摄中');
        await prepareAudio();
      } else {
        status(message.state === 'busy' ? '设备忙碌：' + (message.reason || '正在播放或采集音频') :
          '监控已结束：' + (message.reason || message.state));
        await stop();
      }
    };
    ws.onerror = () => status('监控连接失败，请稍后重试');
    ws.onclose = async () => {
      if (socket === ws) { const wasActive = active, wasConnecting = connecting; await stop(); if (wasActive) status('监控连接已断开'); else if (wasConnecting) status('设备未响应监控请求'); }
    };
  } catch (error) { await stop(); status('无法打开监控：' + error.message); }
}
async function startMicrophone() {
  if (stream) { await stopMicrophone(); audioStatus('电脑麦克风已关闭'); return; }
  if (!active) { audioStatus('请先打开监控'); return; }
  if (captureStarting) return;
  captureStarting = true;
  const generation = ++captureGeneration;
  $('microphone').disabled = true;
  try {
    if (!isSecureContext || !navigator.mediaDevices?.getUserMedia) throw new Error('请通过 HTTPS 打开页面以使用麦克风');
    if (!window.AudioEncoder || !window.AudioData) throw new Error('请使用最新版 Chrome 或 Edge');
    /* 用声卡原生采样率打开上下文，避免 Chromium 拒绝连接不同采样率的麦克风。
     * 在工作线程连续重采样到 16 kHz，并保留跨音频块的采样相位。 */
    captureContext = new AudioContext();
    void captureContext.resume().catch(() => {});
    const config = {codec:'opus',sampleRate:16000,numberOfChannels:1,bitrate:24000,
      opus:{frameDuration:60000}};
    const support = await AudioEncoder.isConfigSupported(config);
    if (!support.supported) throw new Error('此浏览器不支持 16 kHz 单声道 Opus 编码');
    if (generation !== captureGeneration || !active) return;
    const acquired = await navigator.mediaDevices.getUserMedia({
      audio:{channelCount:1,echoCancellation:true,noiseSuppression:true,autoGainControl:true},video:false});
    if (generation !== captureGeneration || !active) { acquired.getTracks().forEach(track => track.stop()); return; }
    stream = acquired;
    if (!captureContext.audioWorklet) throw new Error('此浏览器不支持 AudioWorklet（需 HTTPS 或 localhost）');
    await captureContext.audioWorklet.addModule('/music-library/monitor-worklet.js?v=5');
    if (generation !== captureGeneration || !active) return;
    captureSource = captureContext.createMediaStreamSource(stream);
    captureNode = new AudioWorkletNode(captureContext,'monitor-capture');
    captureNode.port.onmessage = event => {
      if (generation === captureGeneration && active) submitCaptureFrame(event.data, 16000);
    };
    inputClock = 0;
    encoder = new AudioEncoder({output:chunk => {
      if (generation !== captureGeneration || !active || !socket || socket.readyState !== WebSocket.OPEN || socket.bufferedAmount > 64000) return;
      const packet = new Uint8Array(chunk.byteLength + 1); packet[0] = 65;
      chunk.copyTo(packet.subarray(1)); socket.send(packet);
    },error:async error=>{ if (generation === captureGeneration) { await stopMicrophone(); audioStatus('电脑麦克风编码失败：'+error.message); } }});
    encoder.configure(support.config || config);
    captureSource.connect(captureNode);
    captureNode.connect(captureContext.destination);
    await captureContext.resume();
    if (generation !== captureGeneration || !active) return;
    $('microphone').textContent = '关闭电脑麦克风';
    audioStatus('电脑麦克风已打开（16 kHz）');
  } catch (error) {
    /* 区分"用户拒绝授权"与"链路不支持"，避免都显示成无法定位的失败。 */
    if (generation !== captureGeneration) return;
    await stopMicrophone();
    if (error && error.name === 'NotAllowedError') audioStatus('麦克风权限被拒绝，请在浏览器地址栏允许后重试');
    else if (error && error.name === 'NotFoundError') audioStatus('未检测到可用的麦克风设备');
    else if (error && error.name === 'NotReadableError') audioStatus('麦克风被占用或无法读取，请关闭占用它的应用后重试');
    else audioStatus('无法使用电脑麦克风：' + error.message);
  } finally {
    if (generation === captureGeneration) captureStarting = false;
    setButtons();
  }
}
async function toggleSpeaker() {
  try {
    if (!playContext || !decoder || decoder.state !== 'configured') throw new Error('设备音频未就绪，请重新打开监控');
    if (playContext.state === 'running') {
      for (const source of playingSources) { try { source.stop(); } catch {} }
      playingSources.clear(); playAt = 0;
      await playContext.suspend(); $('speaker').textContent = '打开电脑声音'; audioStatus('电脑声音已关闭');
    } else {
      await playContext.resume(); playAt = 0;
      $('speaker').textContent = '关闭电脑声音'; audioStatus('可听到设备声音');
    }
  } catch (error) { audioStatus('无法打开电脑声音：' + error.message); }
}
$('refresh').addEventListener('click',loadDevices);
$('device').addEventListener('change',setButtons);
$('start').addEventListener('click',start);
$('stop').addEventListener('click',async()=>{await stop();status('监控已结束');});
$('microphone').addEventListener('click',startMicrophone);
$('speaker').addEventListener('click',toggleSpeaker);
setButtons();
setInterval(()=>{
  const now = Date.now();
  const clock = performance.now();
  presentedFrames = presentedFrames.filter(at => at > clock - 5000);
  receivedFrames = receivedFrames.filter(at => at > clock - 5000);
  if (frameTime && active) {
    $('frame-age').textContent = Math.round((now-frameTime)/1000)+' 秒前';
    const windowMs = Math.max(1000, Math.min(5000, clock - rateWindowStarted));
    $('frame-rate').textContent = '播放 ' + (presentedFrames.length * 1000 / windowMs).toFixed(1) +
      ' / 接收 ' + (receivedFrames.length * 1000 / windowMs).toFixed(1) + ' 帧/秒 · ';
  }
},1000);
window.addEventListener('beforeunload',()=>{if(socket)socket.close();});
if (!token()) { $('login').classList.remove('hidden'); status('请先登录智控台'); }
else { $('content').classList.remove('hidden'); loadDevices(); }
