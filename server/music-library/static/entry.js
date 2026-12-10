/* 为已部署的智控台导航添加入口，不改动现有 Vue 业务。 */
(() => {
  const firmwareUrl = '/music-library/firmware.html';
  const redirectFirmware = () => {
    if (/^#\/(?:otaManagement|ota-management|firmware)(?:[/?]|$)/i.test(location.hash)) {
      location.replace(firmwareUrl);
    }
  };
  addEventListener('hashchange', redirectFirmware);
  redirectFirmware();
  // 原参数字典菜单继续保留位置，固件管理指向已接通网关的管理页。
  document.addEventListener('click', event => {
    const item = event.target.closest('li,a');
    if (item && item.textContent.trim() === '固件管理') {
      event.preventDefault(); event.stopImmediatePropagation(); location.href = firmwareUrl;
    }
  }, true);
  const insert = () => {
    const nav = document.querySelector('.header-center');
    if (!nav || nav.querySelector('[data-music-library]')) return;
    const link = document.createElement('a');
    link.dataset.musicLibrary = 'true';
    link.textContent = '音乐库';
    link.className = 'equipment-management';
    link.style.cssText = 'display:flex;align-items:center;justify-content:center;cursor:pointer;text-decoration:none;color:inherit;padding:0 14px;white-space:nowrap';
    link.addEventListener('click', event => {
      event.preventDefault();
      const query = new URLSearchParams(location.hash.split('?')[1] || '');
      const id = query.get('agentId');
      location.href = '/music-library/' + (id ? '?agentId=' + encodeURIComponent(id) : '');
    });
    link.href = '/music-library/';
    nav.append(link);
    const monitor = link.cloneNode(false);
    monitor.removeAttribute('data-music-library');
    monitor.dataset.cameraMonitor = 'true';
    monitor.textContent = '相机监控';
    monitor.href = '/music-library/monitor.html';
    monitor.addEventListener('click', event => {
      event.preventDefault();
      const query = new URLSearchParams(location.hash.split('?')[1] || '');
      const id = query.get('agentId');
      location.href = '/music-library/monitor.html' + (id ? '?agentId=' + encodeURIComponent(id) : '');
    });
    nav.append(monitor);
    const lights = link.cloneNode(false);
    lights.removeAttribute('data-music-library');
    lights.dataset.lightBinding = 'true';
    lights.textContent = '设备绑定';
    lights.href = '/music-library/lights.html';
    lights.addEventListener('click', event => {
      event.preventDefault();
      const id = new URLSearchParams(location.hash.split('?')[1] || '').get('agentId');
      location.href = '/music-library/lights.html' + (id ? '?agentId=' + encodeURIComponent(id) : '');
    });
    nav.append(lights);
    const firmware = link.cloneNode(false);
    firmware.removeAttribute('data-music-library');
    firmware.dataset.firmwareManagement = 'true';
    firmware.textContent = '固件管理';
    firmware.href = firmwareUrl;
    nav.append(firmware);
    const expressions = link.cloneNode(false);
    expressions.removeAttribute('data-music-library');
    expressions.dataset.expressionManagement = 'true';
    expressions.textContent = '表情管理';
    expressions.href = '/music-library/expressions.html';
    nav.append(expressions);
  };
  new MutationObserver(insert).observe(document.documentElement, {childList: true, subtree: true});
  insert();
})();
