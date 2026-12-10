'use strict';
const $ = id => document.getElementById(id);
const state = {admin: false, songs: [], trash: [], view: 'songs', busy: false, rename: '', delete: '', previewSeq: 0, previewController: null, previewTimer: null};
const agentId = new URLSearchParams(location.search).get('agentId');
const roleUrl = agentId && /^[a-f0-9]{32}$/.test(agentId) ? '/#/role-config?agentId=' + agentId : '/#/home';
$('back-link').href = roleUrl;
$('role-link').href = roleUrl;
$('role-link').textContent = roleUrl.includes('role-config') ? '返回角色配置' : '返回智能体管理';
$('login-link').href = '/#/login?redirect=' + encodeURIComponent(roleUrl.slice(2));

function token() {
  const raw = localStorage.getItem('token') || '';
  try { const value = JSON.parse(raw); return typeof value === 'string' ? value : value.token || ''; }
  catch { return raw; }
}
let toastTimer;
function toast(message, error = false) {
  $('toast').textContent = message;
  $('toast').className = 'toast' + (error ? ' error' : '');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => $('toast').classList.add('hidden'), error ? 9000 : 4000);
}
function loginNeeded() { stopPreview(); $('library').classList.add('hidden'); $('auth-card').classList.remove('hidden'); }
async function api(path, options = {}) {
  const headers = {Authorization: 'Bearer ' + token(), ...(options.headers || {})};
  const response = await fetch('/music-library/api/' + path, {...options, headers});
  if (response.status === 401) loginNeeded();
  if (!response.ok) {
    let data; try { data = await response.json(); } catch { data = {}; }
    throw new Error(data.error || '请求失败，请稍后重试');
  }
  return response.json();
}
function size(bytes) { return bytes < 1024 * 1024 ? (bytes / 1024).toFixed(0) + ' KB' : (bytes / 1024 / 1024).toFixed(1) + ' MB'; }
function element(tag, className, text) { const node = document.createElement(tag); node.className = className; if (text !== undefined) node.textContent = text; return node; }
function action(label, className, fn) {
  const button = element('button', className, label);
  button.type = 'button'; button.addEventListener('click', fn); return button;
}
function render() {
  $('song-count').replaceChildren(document.createTextNode(state.songs.length + ' '), element('small', '', '首'));
  $('total-size').textContent = size(state.songs.reduce((total, song) => total + song.size, 0));
  $('songs-tab').classList.toggle('active', state.view === 'songs');
  $('trash-tab').classList.toggle('active', state.view === 'trash');
  $('trash-note').classList.toggle('hidden', state.view !== 'trash');
  $('trash-tab').textContent = '回收站' + (state.trash.length ? ' · ' + state.trash.length : '');
  const list = $('songs-list'); list.replaceChildren();
  const keyword = $('search').value.trim().toLocaleLowerCase();
  const source = state.view === 'songs' ? state.songs : state.trash;
  const rows = source.filter(song => song.name.toLocaleLowerCase().includes(keyword));
  if (!rows.length) { list.append(element('div', 'empty', keyword ? '没有找到匹配的歌曲' : state.view === 'trash' ? '回收站是空的' : '音乐库还是空的，上传第一首喜欢的歌吧。')); return; }
  for (const song of rows) {
    const row = element('div', 'song-row');
    row.append(element('div', 'song-icon', state.view === 'trash' ? '↺' : '♪'));
    const info = element('div', 'song-info');
    info.append(element('div', 'song-title', song.title || song.name));
    let detail = song.name + ' · ' + size(song.size);
    if (state.view === 'trash') detail += ' · ' + new Date(song.deletedAt).toLocaleString('zh-CN') + ' 删除';
    else if (!song.preview) detail += ' · 仅设备播放';
    info.append(element('div', 'song-detail', detail)); row.append(info);
    const controls = element('div', 'song-actions');
    if (state.view === 'trash') {
      controls.append(action('恢复歌曲', 'button secondary', async () => {
        try { await api('trash/' + song.id + '/restore', {method: 'POST'}); await refresh(); toast('歌曲已恢复'); } catch (e) { toast(e.message, true); }
      }));
    } else {
      if (song.preview) controls.append(action('▷ 试听', 'button secondary', () => preview(song)));
      if (state.admin) {
        controls.append(action('重命名', 'text-button', () => {
          state.rename = song.name; $('rename-input').value = song.name;
          $('rename-dialog').showModal(); $('rename-input').focus();
          $('rename-input').setSelectionRange(0, song.name.lastIndexOf('.'));
        }));
        controls.append(action('删除', 'text-button delete', () => {
          state.delete = song.name; $('delete-name').textContent = song.name; $('delete-dialog').showModal();
        }));
      }
    }
    row.append(controls); list.append(row);
  }
}
async function refresh() {
  $('refresh').disabled = true;
  try {
    const results = await Promise.all([api('songs'), state.admin ? api('trash') : Promise.resolve({songs: []})]);
    state.songs = results[0].songs; state.trash = results[1].songs; render();
  } finally { $('refresh').disabled = false; }
}
function stopPreview() {
  clearTimeout(state.previewTimer); state.previewTimer = null;
  if (state.previewController) state.previewController.abort(); state.previewController = null;
  state.previewSeq++; $('player').pause(); $('player').removeAttribute('src'); $('player').load();
  $('player-card').classList.add('hidden');
}
async function preview(song) {
  stopPreview(); const seq = state.previewSeq;
  $('playing-title').textContent = song.title; $('player-card').classList.remove('hidden');
  $('player-status').textContent = '正在加载试听…';
  const controller = new AbortController(); state.previewController = controller;
  const player = $('player');
  const active = () => seq === state.previewSeq && !controller.signal.aborted;
  const clearTimer = () => { clearTimeout(state.previewTimer); state.previewTimer = null; };
  const failed = message => {
    if (!active()) return;
    clearTimer(); controller.abort(); player.pause(); player.removeAttribute('src'); player.load();
    $('player-status').textContent = '试听失败'; toast(message, true);
  };
  const armTimeout = () => {
    clearTimer(); state.previewTimer = setTimeout(() => failed('试听加载超时，请检查网络后重试'), 20000);
  };
  armTimeout();
  try {
    const data = await api('songs/' + encodeURIComponent(song.name) + '/preview', {method: 'POST', signal: controller.signal});
    if (!active()) return;
    const listen = (event, fn) => player.addEventListener(event, () => { if (active()) fn(); }, {signal: controller.signal});
    listen('loadedmetadata', () => { clearTimer(); $('player-status').textContent = player.paused ? '已加载，点击播放' : '正在试听'; });
    listen('canplay', () => { clearTimer(); $('player-status').textContent = player.paused ? '已加载，点击播放' : '正在试听'; });
    listen('playing', () => { clearTimer(); $('player-status').textContent = '正在试听'; });
    listen('waiting', () => { $('player-status').textContent = '正在缓冲…'; armTimeout(); });
    listen('pause', () => { if (player.readyState >= 2 && !player.ended) $('player-status').textContent = '已暂停'; });
    listen('ended', () => { clearTimer(); $('player-status').textContent = '试听结束'; });
    listen('error', () => failed(player.error?.code === 2 ? '试听网络连接中断，请重试' : '浏览器无法播放这首歌，请检查音频文件或换用标准 MP3/WAV'));
    // 直接交给播放器按需读取，支持 Range 和拖动进度，不等待整首下载完成。
    player.preload = 'auto'; player.src = data.audioUrl; player.load();
    player.play().catch(error => {
      if (!active() || error.name === 'AbortError') return;
      if (error.name === 'NotAllowedError') { $('player-status').textContent = '已加载，请点击播放'; toast('点击播放器的播放按钮开始试听'); }
      else failed('浏览器无法播放这首歌，请检查音频文件后重试');
    });
    $('player-card').scrollIntoView({behavior: 'smooth', block: 'nearest'});
  } catch (e) { if (active()) failed(e.message || '试听加载失败，请重试'); }
}
function uploadOne(file) {
  return new Promise((resolve, reject) => {
    const xhr = new XMLHttpRequest(); xhr.open('POST', '/music-library/api/upload');
    xhr.setRequestHeader('Authorization', 'Bearer ' + token()); xhr.timeout = 180000;
    xhr.upload.onprogress = event => {
      if (!event.lengthComputable) return;
      const percent = Math.round(100 * event.loaded / event.total);
      $('progress').value = percent; $('upload-percent').textContent = percent === 100 ? '检查音频…' : percent + '%';
    };
    xhr.onload = () => {
      let data; try { data = JSON.parse(xhr.responseText); } catch { data = {}; }
      if (xhr.status === 401) loginNeeded();
      if (xhr.status >= 200 && xhr.status < 300) resolve(data);
      else reject(new Error(data.error || '上传失败，请重试'));
    };
    xhr.onerror = () => reject(new Error('网络中断，上传失败'));
    xhr.ontimeout = () => reject(new Error('上传超时，请检查网络后重试'));
    const form = new FormData(); form.append('file', file); xhr.send(form);
  });
}
async function uploadFiles(files) {
  if (!state.admin || state.busy || !files.length) return;
  state.busy = true; $('file-input').disabled = true; $('upload-progress').classList.remove('hidden');
  const failures = []; let succeeded = 0;
  try {
    for (let i = 0; i < files.length; i++) {
      const file = files[i]; $('upload-label').textContent = (i + 1) + '/' + files.length + ' · ' + file.name;
      $('progress').value = 0; $('upload-percent').textContent = '0%';
      if (!/\.(mp3|wav)$/i.test(file.name)) { failures.push(file.name + '：仅支持 MP3/WAV'); continue; }
      if (file.size > 50 * 1024 * 1024) { failures.push(file.name + '：超过 50 MB'); continue; }
      try { await uploadOne(file); succeeded++; } catch (e) { failures.push(file.name + '：' + e.message); }
    }
    await refresh();
    toast('成功上传 ' + succeeded + ' 首' + (failures.length ? '\n' + failures.slice(0, 3).join('\n') + (failures.length > 3 ? '\n另有 ' + (failures.length - 3) + ' 首未上传' : '') : '，下次点歌即可播放。'), Boolean(failures.length));
  } catch (e) { toast(e.message, true); }
  finally { state.busy = false; $('file-input').disabled = false; $('file-input').value = ''; $('upload-progress').classList.add('hidden'); }
}
async function roleStatus() {
  if (!agentId || !/^[a-f0-9]{32}$/.test(agentId)) return;
  try {
    const response = await fetch('/xiaozhi/agent/' + agentId, {headers: {Authorization: 'Bearer ' + token()}});
    const data = await response.json(); if (data.code !== 0 || !data.data) return;
    const agent = data.data;
    const enabled = (agent.functions || []).some(fn => fn.pluginId === 'SYSTEM_PLUGIN_MUSIC');
    const box = $('role-status'); box.classList.remove('hidden');
    box.textContent = '当前角色：' + (agent.agentName || '小智') + ' · ' + (enabled ? '已开启服务器音乐播放，可以直接点歌。' : '还未开启服务器音乐播放。');
    if (!enabled) { const link = element('a', '', ' 前往角色配置启用'); link.href = roleUrl; box.append(link); }
  } catch { /* 曲库服务可独立使用，角色状态失败不阻塞音乐管理。 */ }
}
$('search').addEventListener('input', render);
$('songs-tab').addEventListener('click', () => { state.view = 'songs'; render(); });
$('trash-tab').addEventListener('click', () => { state.view = 'trash'; render(); });
$('refresh').addEventListener('click', () => refresh().catch(e => toast(e.message, true)));
$('file-input').addEventListener('change', event => uploadFiles(Array.from(event.target.files)));
for (const type of ['dragenter', 'dragover']) $('drop-zone').addEventListener(type, event => { event.preventDefault(); $('drop-zone').classList.add('dragging'); });
for (const type of ['dragleave', 'drop']) $('drop-zone').addEventListener(type, event => { event.preventDefault(); $('drop-zone').classList.remove('dragging'); });
$('drop-zone').addEventListener('drop', event => uploadFiles(Array.from(event.dataTransfer.files)));
$('close-player').addEventListener('click', stopPreview);
window.addEventListener('beforeunload', event => { if (state.busy) { event.preventDefault(); event.returnValue = ''; } });
$('cancel-rename').addEventListener('click', () => $('rename-dialog').close());
$('rename-form').addEventListener('submit', async event => {
  event.preventDefault(); const button = event.submitter; button.disabled = true;
  try {
    await api('rename', {method: 'POST', headers: {'Content-Type': 'application/json'}, body: JSON.stringify({name: state.rename, newName: $('rename-input').value})});
    stopPreview(); $('rename-dialog').close(); await refresh(); toast('歌曲已重命名');
  } catch (e) { toast(e.message, true); } finally { button.disabled = false; }
});
$('cancel-delete').addEventListener('click', () => $('delete-dialog').close());
$('confirm-delete').addEventListener('click', async () => {
  $('confirm-delete').disabled = true;
  try {
    await api('songs/' + encodeURIComponent(state.delete), {method: 'DELETE'});
    stopPreview(); $('delete-dialog').close(); await refresh(); toast('已移入回收站，可随时恢复');
  } catch (e) { toast(e.message, true); } finally { $('confirm-delete').disabled = false; }
});
(async () => {
  if (!token()) { loginNeeded(); return; }
  try {
    const session = await api('session'); state.admin = session.admin;
    $('library').classList.remove('hidden'); $('upload-card').classList.toggle('hidden', !state.admin);
    $('trash-tab').classList.toggle('hidden', !state.admin); $('readonly-note').classList.toggle('hidden', state.admin);
    await refresh(); await roleStatus();
  } catch (e) { toast(e.message, true); }
})();
