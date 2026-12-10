'use strict';
const $ = id => document.getElementById(id);
let speakers = [], busy = false;
function token() {const raw = localStorage.getItem('token') || ''; try {const value = JSON.parse(raw); return typeof value === 'string' ? value : value.token || '';} catch {return raw;}}
function status(text) {$('status').textContent = text;}
async function api(path, options = {}) {
  const response = await fetch('/lights/api/' + path, {...options, headers: {Authorization:'Bearer ' + token(), 'Content-Type':'application/json', ...(options.headers || {})}});
  const data = await response.json();
  if (!response.ok) throw new Error(data.error || '操作失败');
  return data;
}
function scope() {const item = speakers.find(s => s.key === $('speaker').value); if (!item) throw new Error('请先选择小智设备'); return {agentId:item.agentId, speaker:item.id};}
function setBusy(value) {busy = value; document.querySelectorAll('button,input,select').forEach(el => el.disabled = value);}
async function loadLights() {
  $('lights').replaceChildren();
  if (!speakers.length) return;
  const data = await api('devices?' + new URLSearchParams(scope()));
  if (!data.lights.length) {$('lights').textContent = '尚未绑定灯光，请在下方填写 MAC 和绑定码。'; return;}
  for (const light of data.lights) {
    const card = document.createElement('div'); card.className = 'card';
    const title = document.createElement('h3'); title.textContent = light.name; card.append(title);
    const info = document.createElement('p');
    info.textContent = light.mac + ' · ' + (light.online ? '在线' : '离线') + (light.state ? ' · 最近回报：' + (light.state.on ? '开灯' : '关灯') : ''); card.append(info);
    for (const [label, action, on] of [['开灯','control',true],['关灯','control',false],['查询状态','control',null],['解绑','unbind',null]]) {
      const button = document.createElement('button'); button.type = 'button'; button.textContent = label;
      if (on === true) button.className = 'on';
      button.addEventListener('click', async () => {
        if (busy || (action === 'unbind' && !confirm('解绑后，小智将无法控制“' + light.name + '”。确认解绑？'))) return;
        setBusy(true); status(action === 'control' ? '等待设备确认…' : '正在解绑…');
        try {const result = await api(action, {method:'POST', body:JSON.stringify({...scope(), mac:light.mac, ...(action === 'control' ? {on} : {})})});
          status(action === 'unbind' ? '已解绑' : result.name + '已确认：' + (result.state.on ? '开灯' : '关灯')); await loadLights();}
        catch (error) {status(error.message);} finally {setBusy(false);}
      }); card.append(button);
    }
    $('lights').append(card);
  }
}
async function refresh() {
  setBusy(true);
  try {
    const requested = new URLSearchParams(location.search).get('agentId');
    let agents;
    if (/^[a-f0-9]{32}$/.test(requested || '')) agents = [{id:requested}];
    else {const r = await fetch('/xiaozhi/agent/list',{headers:{Authorization:'Bearer ' + token()}}); const data = await r.json(); if (!r.ok || data.code !== 0 || !Array.isArray(data.data)) throw new Error('请先登录智控台'); agents = data.data;}
    const groups = await Promise.all(agents.map(async agent => {
      const r = await fetch('/monitor/api/devices?agentId=' + encodeURIComponent(agent.id),{headers:{Authorization:'Bearer ' + token()}}); const data = await r.json();
      if (!r.ok) throw new Error('无法读取小智设备，请确认登录和角色权限');
      return data.devices.map(device => ({...device, agentId:agent.id, key:agent.id + '|' + device.id, role:agent.agentName || ''}));
    }));
    speakers = groups.flat(); const selected = $('speaker').value; $('speaker').replaceChildren();
    for (const s of speakers) $('speaker').add(new Option((s.role ? s.role + ' · ' : '') + s.name + (s.online ? ' · 在线' : ' · 离线'),s.key));
    if (speakers.some(s => s.key === selected)) $('speaker').value = selected;
    await loadLights(); status(speakers.length ? '选择小智设备，管理它可以控制的灯光。' : '当前账号没有绑定的小智设备。');
  } catch(error) {status(error.message);} finally {setBusy(false);}
}
$('bind-form').addEventListener('submit',async event => {
  event.preventDefault(); if (busy) return; setBusy(true);
  try {await api('bind',{method:'POST',body:JSON.stringify({...scope(),mac:$('mac').value.trim(),name:$('name').value.trim(),claim:$('claim').value})}); $('claim').value=''; await loadLights(); status('绑定成功，可以说“开灯”或“关灯”。');}
  catch(error) {status(error.message);} finally {setBusy(false);}
});
$('refresh').addEventListener('click',refresh);
$('speaker').addEventListener('change',async () => {setBusy(true); try {await loadLights(); status('已切换小智设备');} catch(error) {status(error.message);} finally {setBusy(false);}});
refresh();
