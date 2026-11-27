/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
// app.js — 主站控制页 + 从站子页 (Rx/Tx 两列分组 + Tx 自动刷新 + Rx 回车/选择立即下发)
import { get, post, put, wsUrl, fmtValue, uploadText } from './api.js';

const $ = (id) => document.getElementById(id);

// 主站只知 bit 长度; 类型由下拉选定 (无 ESI 时按 bit 长度给默认)
function bitOptions(bitLen) {
  if (bitLen === 8)  return ['u8', 's8'];
  if (bitLen === 16) return ['u16', 's16'];
  if (bitLen === 32) return ['u32', 's32', 'f32'];
  return [];
}

let slaves = [];
let activePos = -1;
let panel = null;          // { el, updateTx, setState }
let lastSlavesKey = '';    // 检测从站列表变化 (数量/名称/esi) — 热插拔后重新加载
let lastOnline = [];       // 各 position 上次在线状态 (applyStatus 维护, 用于掉线/恢复检测)
let eepromModal = null;    // EEPROM 工具弹窗单例 (避免切换从站后重复 ID)
let eepromPos = -1;        // 当前 EEPROM 工具操作的从站位置
let compatPending = null;  // 兼容性模式开关: 请求在途时记住目标值, 防止状态回弹

// 兼容性模式开关的标签高亮 (开启时文字变色, 一眼能看出当前模式)
function setCompatLabel(on) {
  const lbl = $('lbl-compat');
  if (lbl) lbl.classList.toggle('on', !!on);
}

function toast(msg, isErr) {
  // 移除旧 toast, 保证同一时间只有一个且各自定时消失 (避免堆积残留)
  document.querySelectorAll('.toast').forEach((el) => el.remove());
  const el = document.createElement('div');
  el.className = 'toast' + (isErr ? ' err' : '');
  el.textContent = msg;
  document.body.appendChild(el);
  setTimeout(() => el.remove(), 2600);
}

// 持久化通知 (右下角, 用户点击 ✕ 关闭, 不自动消失)
function notifyDisconnect(msg) {
  let host = document.getElementById('notif-host');
  if (!host) {
    host = document.createElement('div');
    host.id = 'notif-host';
    host.className = 'notif-host';
    document.body.appendChild(host);
  }
  const box = document.createElement('div');
  box.className = 'notif';
  const txt = document.createElement('span');
  txt.className = 'notif-txt';
  txt.textContent = msg;
  const btn = document.createElement('button');
  btn.className = 'notif-close';
  btn.textContent = '✕';
  btn.title = '关闭';
  btn.onclick = () => box.remove();
  box.appendChild(txt);
  box.appendChild(btn);
  host.appendChild(box);
}

function clearNotifications() {
  const host = document.getElementById('notif-host');
  if (host) host.innerHTML = '';
}

// 全屏锁定 (禁用一切交互): 返回 { set(msg), close(msg,isErr) }
function lockUI(lock, initial) {
  let overlay = document.getElementById('ui-lock');
  if (!overlay) {
    overlay = document.createElement('div');
    overlay.id = 'ui-lock';
    overlay.className = 'ui-lock';
    document.body.appendChild(overlay);
  }
  overlay.style.display = lock ? 'flex' : 'none';
  const box = document.createElement('div');
  box.className = 'ui-lock-box';
  const txt = document.createElement('div');
  txt.className = 'ui-lock-txt';
  txt.style.whiteSpace = 'pre-line';
  const btn = document.createElement('button');
  btn.textContent = '确定';
  btn.style.display = 'none';
  btn.onclick = () => { overlay.style.display = 'none'; };
  box.appendChild(txt);
  box.appendChild(btn);
  overlay.innerHTML = '';
  overlay.appendChild(box);
  txt.textContent = initial || '';
  return {
    set: (t) => { txt.textContent = t; btn.style.display = 'none'; },
    close: (t, isErr) => {
      txt.textContent = t;
      txt.classList.toggle('ui-lock-err', !!isErr);
      btn.style.display = 'block';
    },
  };
}

// 重新扫描按钮 (断开提示 / 手动重扫用)
function makeRescanBtn(label) {
  const b = document.createElement('button');
  b.textContent = label || '重新扫描';
  b.className = 'rescan-btn';
  b.onclick = async () => {
    setOpOverlay('rescanning', 0);   // 立即提示, 后续由状态流校正/关闭
    const r = await post('/master/rescan', {});
    if (r && r.code === 0) { toast('已重新扫描, 正在刷新…'); refreshAll(); }
    else toast((r && r.message) || '重扫失败', true);
  };
  return b;
}

async function call(op, body) {
  const r = await post(op, body);
  if (r.code !== 0) { toast(`[${op}] ${r.message}`, true); return null; }
  return r.data;
}

// 单条 RxPDO 立即下发 (回车 / bool 选择后触发); name 为 PDO 名称 (优先展示)
async function sendRxValue(pos, index, subindex, type, value, name) {
  const label = name || `${index}:${subindex}`;
  const json = await put(`/pdo/${pos}`, { values: [{ index, subindex, type, value }] });
  if (json.code !== 0) {
    toast(`写入 ${label} 失败: ${json.message}`, true);
  } else {
    const shown = type === 'bool' ? (value ? 'true' : 'false') : value;
    toast(`已写入 ${label} = ${shown}`);
  }
}

// ---------- EEPROM 工具弹窗 (模块级单例, 避免切换从站后重复 DOM ID) ----------
function openEepromModal(pos) {
  eepromPos = pos;
  if (!eepromModal) {
    eepromModal = document.createElement('div');
    eepromModal.id = 'eeprom-modal';
    eepromModal.className = 'modal-overlay';
    eepromModal.innerHTML = `
      <div class="modal">
        <h3 id="m-title">EEPROM 工具</h3>
        <div class="modal-actions">
          <button id="m-up-only">📤 上传 ESI 到开发板</button>
          <button id="m-up-flash">🔥 上传并烧录到从站</button>
          <button id="m-dl">📥 下载 SII（验证烧录）</button>
          <button id="m-fmt" class="danger">⚠️ 格式化 EEPROM</button>
        </div>
        <input id="m-file" type="file" accept=".xml,text/xml" style="display:none">
        <p class="modal-hint">
          上传到开发板：仅保存 ESI XML 到 ESI 目录（下次重扫/重启后生效），不改写从站。
          <br>上传并烧录：保存 XML → siitool 转 SII → 烧写进从站 EEPROM（全程锁定，烧写后请给从站断电重启一次）。
          <br>下载 SII：读回从站 EEPROM 全量内容（含分类统计），可下载文件对比验证。
          <br>格式化：将 EEPROM 全部写为 0xFF，清除从站身份 / PDO / 字符串，<b>不可逆</b>，需输入 FORMAT 确认；之后必须重新烧录 ESI 恢复。
        </p>
        <div class="modal-footer">
          <button id="m-close">关闭</button>
        </div>
      </div>`;
    document.body.appendChild(eepromModal);
    eepromModal.addEventListener('click', (e) => {
      if (e.target === eepromModal) eepromModal.style.display = 'none';
    });
    document.getElementById('m-close').onclick = () => { eepromModal.style.display = 'none'; };

    // 上传 ESI: 两种模式 (仅上传到开发板 / 上传并烧录到从站)
    const mFile = document.getElementById('m-file');
    let mFileMode = 'upload';   // 'upload' = 仅上传, 'flash' = 上传并烧录
    document.getElementById('m-up-only').onclick = () => { mFileMode = 'upload'; mFile.click(); };
    document.getElementById('m-up-flash').onclick = () => { mFileMode = 'flash'; mFile.click(); };
    mFile.onchange = async () => {
      const f = mFile.files && mFile.files[0];
      const mode = mFileMode;
      mFile.value = '';
      if (!f) return;
      if (f.size > 500 * 1024) { toast(`文件过大 (${f.size} 字节, 上限 500KB)`, true); return; }

      // ---- 仅上传 ESI 到开发板 (不改写从站 EEPROM) ----
      if (mode === 'upload') {
        try {
          const text = await f.text();
          const up = await uploadText('/master/esi/upload', text, `name=${encodeURIComponent(f.name)}&pos=${eepromPos}`);
          if (!up || up.code !== 0) { toast(`上传失败: ${(up && up.message) || '未知'}`, true); return; }
          toast(`✅ 已上传 ${up.data.file} 到开发板 ESI 目录 (下次重扫/重启后生效)`);
          refreshAll();   // 立即刷新 ESI 目录与匹配
        } catch (err) {
          toast('上传失败: ' + err, true);
        }
        return;
      }

      // ---- 上传 + 烧录 (三步: 存 XML→目录 / siitool 转 SII / 烧写从站 EEPROM, 全程锁定) ----
      const lock = lockUI(true, '正在处理，请勿操作…');
      try {
        const text = await f.text();
        lock.set(`[1/3] 上传 ${f.name} 到开发板…`);
        const up = await uploadText('/master/esi/upload', text, `name=${encodeURIComponent(f.name)}&pos=${eepromPos}`);
        if (!up || up.code !== 0) { lock.close(`上传失败: ${(up && up.message) || '未知'}`, true); return; }
        lock.set(`[2/3] 转换 XML → SII (siitool)…`);
        const cv = await post(`/master/esi/${encodeURIComponent(up.data.file)}/sii?dc=1`);
        if (!cv || cv.code !== 0) { lock.close(`转换失败: ${(cv && cv.message) || '未知'}`, true); return; }
        lock.set(`[3/3] 烧写到从站 ${eepromPos} 的 EEPROM（约数秒）...\n已生成 SII ${cv.data.size} 字节`);
        const ap2 = await fetch(`/api/v1/master/slaves/${eepromPos}/esi-apply`, {
          method: 'POST',
          headers: { 'Content-Type': 'application/xml' },
          body: text,
        }).then(r => r.json());
        if (ap2 && ap2.code === 0) {
          lock.close(`✅ 完成\n已将 ${ap2.data.file} 烧写进从站 ${eepromPos} EEPROM\nSII ${ap2.data.sii_size} 字节 (${ap2.data.words} 字)\n⚠️ 请给从站断电重启，使 ESC 从 EEPROM 加载新配置，再点击「启动」重新扫描主站。`);
          refreshAll();
        } else {
          lock.close(`烧写失败: ${(ap2 && ap2.message) || '未知'}`, true);
        }
      } catch (err) {
        lock.close('处理失败: ' + err, true);
      }
    };

    // 下载 SII: 读回从站 EEPROM 全量内容, 验证烧录是否生效
    document.getElementById('m-dl').onclick = async () => {
      try {
        const json = await get(`/master/slaves/${eepromPos}/sii`);
        if (!json || json.code !== 0) { toast(`读取失败: ${(json && json.message) || '未知'}`, true); return; }
        const data = json.data;
        const catTxt = (data.categories || []).map(c => `0x${c.type.toString(16)}:${c.size_words}w`).join(' ');
        toast(`SII ${data.size} 字节 (${data.words} 字)\n分类: ${catTxt}`);
        const a = document.createElement('a');
        a.href = `/api/v1/master/slaves/${eepromPos}/sii?download=1`;
        a.download = `slave${eepromPos}.sii`;
        a.click();
      } catch (err) {
        toast('下载失败: ' + err, true);
      }
    };

    // 格式化 EEPROM: 高危, 需输入 FORMAT 确认
    document.getElementById('m-fmt').onclick = async () => {
      const ok = window.prompt(
        `⚠️ 高危操作！\n\n将把从站 ${eepromPos} 的 EEPROM 全部写为 0xFF：\n· 清除从站身份 (Vendor/Product)\n· 清除 PDO 映射与字符串\n· 之后必须重新烧录 ESI 才能恢复\n\n请输入 FORMAT 确认：`, '');
      if (ok !== 'FORMAT') { toast('已取消（未输入 FORMAT）', true); return; }
      const lock = lockUI(true, '正在格式化 EEPROM，请勿操作…');
      try {
        const r = await post(`/master/slaves/${eepromPos}/eeprom-format?confirm=1`, {});
        if (r && r.code === 0) {
          lock.close(`✅ 格式化完成\n已写入 ${r.data.formatted_bytes} 字节 0xFF\n${r.data.warning}`);
          refreshAll();
        } else {
          lock.close(`格式化失败: ${(r && r.message) || '未知'}`, true);
        }
      } catch (err) {
        lock.close('格式化失败: ' + err, true);
      }
    };
  }
  document.getElementById('m-title').textContent = `EEPROM 工具 — 从站 ${eepromPos}`;
  eepromModal.style.display = 'flex';
}

/**
 * Slot 配置弹窗 —— EtherCAT 模块化设备 Profile (ETG.5001.1)。
 * 读取 ESI 的 <Slots>/<Modules>, 为每个槽位的每个实例提供一个模块下拉;
 * 保存时写从站 CoE 0xF030 (Configured Module Ident List) 并触发重扫,
 * 关闭弹窗后重新渲染参数列表 (按新模块分组)。
 */
async function openSlotModal(pos) {
  const json = await get(`/master/slaves/${pos}/slots`);
  if (json.code !== 0) { toast(json.message || '读取槽位信息失败', true); return; }
  const data = json.data || {};
  if (!data.is_modular) {
    toast('该从站不是模块化设备（ESI 中无 <Slots> 定义）', true);
    return;
  }

  const slots   = data.slots || [];
  const modules = data.modules || [];
  const current = data.slot_config || [];   // 扁平: 槽位实例顺序

  // 模块库: ident → 名称
  const modName = new Map(modules.map((m) => [m.ident, m.name]));

  const overlay = document.createElement('div');
  overlay.className = 'modal-overlay';
  const modal = document.createElement('div');
  modal.className = 'modal';

  const title = document.createElement('h3');
  title.textContent = `Slot 配置 — 从站 ${pos} (${data.name || ''})`;
  modal.appendChild(title);

  const selects = [];   // 扁平顺序, 与 slot_config 一一对应
  let flat = 0;
  slots.forEach((sl, si) => {
    const box = document.createElement('div');
    box.className = 'slot-group';
    const head = document.createElement('div');
    head.className = 'slot-head';
    const slotName = sl.name || `Slot ${si}`;
    const range = (sl.min_instances === sl.max_instances)
      ? `${sl.max_instances} 个实例`
      : `${sl.min_instances}–${sl.max_instances} 个实例`;
    head.textContent = `${slotName}  (${range})`;
    box.appendChild(head);

    for (let inst = 0; inst < sl.max_instances; inst++) {
      const row = document.createElement('div');
      row.className = 'slot-row';
      const lbl = document.createElement('span');
      lbl.className = 'slot-lbl';
      lbl.textContent = `实例 ${inst}`;
      row.appendChild(lbl);

      const sel = document.createElement('select');
      const emptyOpt = document.createElement('option');
      emptyOpt.value = '';
      emptyOpt.textContent = '（空 / 不插入）';
      sel.appendChild(emptyOpt);
      for (const ident of (sl.module_idents || [])) {
        const opt = document.createElement('option');
        opt.value = ident;
        opt.textContent = modName.has(ident) ? `${modName.get(ident)}  [${ident}]` : ident;
        sel.appendChild(opt);
      }
      // 回显当前配置 (扁平索引对齐)
      const cur = current[flat];
      if (cur && (sl.module_idents || []).includes(cur)) sel.value = cur;
      flat++;
      selects.push({ sel, slot: si, inst, required: inst < sl.min_instances });
      row.appendChild(sel);
      box.appendChild(row);
    }
    modal.appendChild(box);
  });

  const hint = document.createElement('p');
  hint.className = 'modal-hint';
  hint.textContent =
    '保存会把模块列表写入从站 CoE 对象 0xF030（Configured Module Ident List），'
    + '从站据此重建 PDO 分配；随后自动重扫，参数列表按新模块分组刷新。'
    + '槽位可以留空 —— 全部留空时从站只运行设备级过程数据。';
  modal.appendChild(hint);

  const footer = document.createElement('div');
  footer.className = 'modal-footer';
  const saveBtn = document.createElement('button');
  saveBtn.textContent = '保存';
  const closeBtn = document.createElement('button');
  closeBtn.textContent = '关闭';
  closeBtn.onclick = () => overlay.remove();
  footer.appendChild(saveBtn);
  footer.appendChild(closeBtn);
  modal.appendChild(footer);
  overlay.appendChild(modal);
  document.body.appendChild(overlay);
  overlay.style.display = 'flex';   // .modal-overlay 默认 display:none, 必须显式显示

  saveBtn.onclick = async () => {
    // 槽位实例顺序一一对应; 空槽位用 0x00000000 占位, 保住位置语义
    const idents = [];
    for (const item of selects) {
      idents.push(item.sel.value ? item.sel.value : '0x00000000');
    }
    // 三个槽位都可以为空 (ESI MinInstances=0) —— 全空即「只跑设备级过程数据」。
    // 仅校验设备声明为必填的槽位实例。
    for (const item of selects) {
      if (item.required && !item.sel.value) {
        toast('存在必填槽位未选择模块', true);
        return;
      }
    }

    saveBtn.disabled = true;
    saveBtn.textContent = '保存中…';
    toast('正在保存模块配置并重扫总线…');
    const r = await put(`/master/slaves/${pos}/slots`, { idents });
    saveBtn.disabled = false;
    saveBtn.textContent = '保存';
    if (!r || r.code !== 0) { toast((r && r.message) || '保存失败', true); return; }

    overlay.remove();   // 保存成功 → 关闭配置界面
    toast((r.data && r.data.message) || '模块配置已保存');
    // 刷新参数列表 (强制重渲染当前从站面板)
    if (activePos === pos) await selectSlave(pos);
    else refreshAll();
  };
}

// ---------- 状态 ----------
let lastAttachEvents = 0;   // 已提示过的新从站接入事件计数
let lastOpActive = false;   // 上一次长操作是否进行中 (结束瞬间触发刷新)

// 长操作覆盖层 (启动/重启/重扫): state = starting|restarting|rescanning
let opOverlay = null;
function setOpOverlay(state, sinceS) {
  if (!state || state === 'idle') {
    if (opOverlay) opOverlay.style.display = 'none';
    return;
  }
  if (!opOverlay) {
    opOverlay = document.createElement('div');
    opOverlay.id = 'op-overlay';
    opOverlay.className = 'op-overlay';
    opOverlay.innerHTML = `
      <div class="op-box">
        <div class="op-spinner"></div>
        <div class="op-txt"></div>
      </div>`;
    document.body.appendChild(opOverlay);
  }
  const label = state === 'rescanning' ? '正在重新扫描总线…'
              : state === 'restarting' ? '正在重启主站…'
              : '正在启动主站…';
  opOverlay.querySelector('.op-txt').textContent =
    `⏳ ${label}\n已等待 ${sinceS || 0} 秒\n请勿关闭页面或重复操作`;
  opOverlay.style.display = 'flex';
}

function applyStatus(st) {
  const opActive = !!(st.op && st.op.state && st.op.state !== 'idle');
  setOpOverlay(opActive ? st.op.state : 'idle', st.op ? st.op.since_s : 0);
  // 长操作期间禁用主站控制 (避免重复命令排队)
  const disabled = opActive;
  for (const id of ['btn-start', 'btn-stop', 'btn-restart', 'btn-rescan', 'btn-estop']) {
    const b = $(id);
    if (b) b.disabled = disabled;
  }
  for (const id of ['ctl-mode', 'ctl-cycle']) {
    const el = $(id);
    if (el) el.disabled = disabled;
  }
  // 兼容性模式开关: 长操作期间禁用; 用户刚点过 (请求在途) 时不被旧状态回弹
  const compatBox = $('ctl-compat');
  if (compatBox) {
    compatBox.disabled = disabled;
    if (compatPending === null && typeof st.esi_compat_mode === 'boolean') {
      compatBox.checked = st.esi_compat_mode;
      setCompatLabel(st.esi_compat_mode);
    }
    const lbl = $('lbl-compat');
    if (lbl) lbl.classList.toggle('disabled', disabled);
  }
  // 长操作结束 (含请求被中断但引擎仍在执行的情况): 刷新从站列表/状态
  if (lastOpActive && !opActive) refreshAll();
  lastOpActive = opActive;

  const badge = $('st-state');
  badge.textContent = st.state;
  badge.className = 'badge ' + st.state;
  $('st-mode').textContent = 'mode: ' + st.mode;
  $('st-cycle').textContent = st.cycle_us + ' µs';
  // slaves 数: 直接显示当前在线从站数 (responding), 拔线后即降为实际数量
  const cfgSlaves = st.slave_count || 0;
  let onSlaves = (typeof st.responding === 'number' && st.responding >= 0)
                 ? st.responding : cfgSlaves;
  onSlaves = Math.max(0, Math.min(onSlaves, cfgSlaves));
  $('st-slaves').textContent = `${onSlaves} slaves`;
  $('st-op').textContent = st.op_count + ' OP';
  const link = $('st-link');
  link.textContent = st.link_up ? 'link up' : 'link DOWN';
  link.className = st.link_up ? '' : 'link-down';
  $('st-stats').textContent = `lat ${st.stats.max_latency_us}µs / exe ${st.stats.max_exec_us}µs`;

  // 热插拔提示: 新从站接入时按 auto_rescan 开关显示对应文案。
  // 注意后端重扫/重启会重置 attach_events 计数, 需同步基线避免漏报。
  if (typeof st.attach_events === 'number') {
    if (st.attach_events < lastAttachEvents) {
      lastAttachEvents = st.attach_events;   // 计数被重置: 重新同步
    } else if (st.attach_events > lastAttachEvents) {
      lastAttachEvents = st.attach_events;
      toast(st.auto_rescan
        ? '检测到新从站接入 — 正在自动加载 (不影响其它从站运行)…'
        : '检测到新从站接入 — 自动加载已关闭, 请手动「重新扫描」加载');
    }
  }

  if (Array.isArray(st.slaves)) {
    let disconnectedPos = -1;
    let reconnectedPos = -1;
    let activeDisconnected = false;
    st.slaves.forEach((s, i) => {
      const now = s.online ? true : false;
      const was = (i < lastOnline.length) ? lastOnline[i] : undefined;
      if (slaves[i]) {
        slaves[i].al_state = s.al_state;
        slaves[i].online   = now;
      }
      // 在线状态翻转检测 (lastOnline 未初始化时不判定)
      if (was === true && now === false) {
        disconnectedPos = i;
        if (i === activePos) activeDisconnected = true;
      } else if (was === false && now === true) {
        reconnectedPos = i;
      }
      lastOnline[i] = now;
      const dot = document.querySelector(`#tabs [data-pos="${i}"] .dot`);
      if (dot) dot.className = 'dot ' + (now ? (s.al_state === 'op' ? 'op' : '') : 'offline');
    });
    if (panel && activePos >= 0 && st.slaves[activePos]) {
      const sv = st.slaves[activePos];
      if (sv.online) panel.setState(sv.al_state);
      else panel.setState(null);   // 掉线: 清除状态高亮
    }
    if (disconnectedPos >= 0) {
      // 有从站掉线: 持久化提示 + 重绘标签(隐藏掉线从站) + 关闭其子页面
      const nm = (slaves[disconnectedPos] && slaves[disconnectedPos].name) || '';
      notifyDisconnect(`从站 ${disconnectedPos}${nm ? '（' + nm + '）' : ''} 已从总线断开`);
      renderTabs();
      if (activeDisconnected) closeActivePanel();
    } else if (reconnectedPos >= 0) {
      renderTabs();   // 从站恢复在线: 重新显示标签
    }
  }
}

// ---------- 页签 ----------
function renderTabs() {
  const tabs = $('tabs');
  tabs.innerHTML = '';
  slaves.forEach((s, i) => {
    if (s.online === false) return;   // 掉线从站不显示标签 (子页面已被关闭)
    const btn = document.createElement('button');
    btn.dataset.pos = i;
    if (i === activePos) btn.classList.add('active');
    const dot = document.createElement('span');
    dot.className = 'dot ' + (s.online ? (s.al_state === 'op' ? 'op' : '') : 'offline');
    btn.appendChild(dot);
    btn.appendChild(document.createTextNode(`${i}: ${s.name}`));
    btn.onclick = () => selectSlave(i);
    tabs.appendChild(btn);
  });
}

async function selectSlave(pos) {
  if (panel && panel.namePollTimer) clearTimeout(panel.namePollTimer);
  activePos = pos;
  renderTabs();
  const content = $('content');
  content.innerHTML = '';
  const json = await get(`/master/slaves/${pos}/pdo`);
  // 等待期间用户可能已切换到其它从站: 丢弃过期响应, 避免面板内容错位
  if (activePos !== pos) return;
  if (json.code !== 0) { content.innerHTML = '<div id="placeholder">加载从站失败</div>'; return; }
  const data = json.data || {};
  // online 以 pdo 接口为准; 若该从站已离线 → 直接关闭子页面, 不渲染断开页
  const sv = slaves[pos] || {};
  if (data.online === undefined) data.online = (sv.online !== false);
  if (data.online === false) {
    if (activePos === pos) closeActivePanel();
    return;
  }
  const initialState = (sv.al_state && sv.al_state !== 'unknown') ? sv.al_state : 'init';
  panel = renderSlavePanel(pos, data, initialState);
  content.appendChild(panel.el);
}

// ---------- 从站面板 ----------
function renderSlavePanel(pos, data, initialState) {
  const el = document.createElement('div');
  el.className = 'slave-panel';

  const txEntries = new Map(); // key 'index:sub' -> { span, sel, raw, opts }
  const nameCells = new Map(); // key 'index:sub' -> 名称 td (名称轮询用)
  const rxInputs = [];         // RxPDO 值输入控件 (bool 下拉 / 数值输入框), 清0时重置

  // ===== 头部 =====
  const head = document.createElement('div');
  head.className = 'slave-head';

  const info = document.createElement('div');
  info.className = 'slave-info';
  const esiHtml = data.esi_file
    ? `<span><span class="k">ESI</span> <span class="esi-ok">✓ ${data.esi_file}</span></span>`
    : `<span><span class="k">ESI</span> <span class="esi-miss">未找到</span></span>`;
  const mismatchHtml = data.mismatch
    ? `<span class="esi-mismatch">⚠ SII 与固件名不匹配 — 请点「上传 ESI」下载正确文件</span>`
    : '';
  const warnHtml = (data.warnings && data.warnings.length)
    ? data.warnings.map(w => `<span class="esi-mismatch">⚠ ${w}</span>`).join('')
    : '';
  // 别名地址: 十进制显示; 0 表示该从站未设别名, 按环形位置寻址
  const aliasVal = Number.isFinite(Number(data.alias)) ? Number(data.alias) : 0;
  const aliasTip = aliasVal === 0
    ? '别名 0：该从站未设别名，按环形位置寻址'
    : '从站别名地址（十进制），主站启动/重扫总线时刷新';
  const aliasHtml =
    `<span title="${aliasTip}"><span class="k">别名</span> ` +
    `<span class="${aliasVal === 0 ? 'alias-zero' : 'alias-val'}">${aliasVal}</span></span>`;
  const infoInner = document.createElement('div');
  infoInner.innerHTML =
    `<span><span class="k">名称</span> ${data.name}</span>` +
    `<span><span class="k">Vendor</span> 0x${(data.vendor_id || 0).toString(16).padStart(8, '0')}</span>` +
    `<span><span class="k">Product</span> 0x${(data.product_code || 0).toString(16).padStart(8, '0')}</span>` +
    `<span><span class="k">类型</span> 0x${(data.device_type || 0).toString(16).padStart(4, '0')}</span>` +
    `<span><span class="k">序列号</span> 0x${(data.serial || 0).toString(16).padStart(8, '0')}</span>` +
    aliasHtml +
    `<span><span class="k">position</span> ${pos}</span>` +
    esiHtml + mismatchHtml + warnHtml;
  info.appendChild(infoInner);

  const sendWrap = document.createElement('div');
  sendWrap.className = 'send-wrap';

  const eepromBtn = document.createElement('button');
  eepromBtn.textContent = 'EEPROM 工具';
  eepromBtn.onclick = () => openEepromModal(pos);
  sendWrap.appendChild(eepromBtn);

  // Slot 配置 (模块化设备 Profile, ETG.5001.1): 配置模块列表 (CoE 0xF030)
  const slotBtn = document.createElement('button');
  slotBtn.textContent = 'Slot 配置';
  slotBtn.title = '配置模块化设备的模块(Slot)列表 — 保存后写入从站 0xF030 并重扫刷新参数';
  slotBtn.onclick = () => openSlotModal(pos);
  sendWrap.appendChild(slotBtn);

  // 清0当前从站全部 RxPDO 并立即下发 (下一 RT 周期清零 domain 输出)
  const clearRxBtn = document.createElement('button');
  clearRxBtn.textContent = '清0 RxPDO';
  clearRxBtn.className = 'danger';
  clearRxBtn.title = '将当前从站的全部 RxPDO 输出清零并立即下发';
  clearRxBtn.onclick = async () => {
    const r = await post(`/pdo/${pos}/clear`, {});
    if (r.code === 0) {
      // 后端已清零下发; 同步把前端 RxPDO 输入框里已有的数值重置为 0
      for (const ctrl of rxInputs) ctrl.value = '0';
      toast(`已清0从站 ${pos} 全部 RxPDO 并下发`);
    } else {
      toast(r.message || '清0失败', r.code !== 0);
    }
  };
  sendWrap.appendChild(clearRxBtn);

  info.appendChild(sendWrap);
  head.appendChild(info);

  // 状态按钮
  const stc = document.createElement('div');
  stc.className = 'state-ctrl';
  const lbl = document.createElement('span');
  lbl.className = 'lbl';
  lbl.textContent = '从站状态:';
  stc.appendChild(lbl);

  // 状态切换保护: 记录当前实际状态 + 5 秒冷却 (防止快速切换触发重扫)
  let curState = initialState;
  let cooldownUntil = 0;        // 冷却截止时间戳 (ms)

  const refreshStateBtns = () => {
    stc.querySelectorAll('button').forEach((b) => {
      b.classList.toggle('active', b.dataset.state === curState);
    });
  };

  for (const s of ['init', 'preop', 'safeop', 'op']) {
    const b = document.createElement('button');
    b.dataset.state = s;
    b.textContent = s.toUpperCase();
    b.onclick = async () => {
      if (Date.now() < cooldownUntil) {   // 冷却中: 提示稍后重试, 不响应
        toast('状态切换冷却中，请稍后重试', true);
        return;
      }
      if (s === curState) return;         // 已是当前状态: 静默忽略
      cooldownUntil = Date.now() + 5000;  // 5 秒冷却
      const r = await post(`/master/slaves/${pos}/state`, { state: s });
      if (r && r.code !== 0) {
        cooldownUntil = 0;   // 失败: 解除冷却允许重试
        toast(r.message, true);
      } else {
        toast(`已请求切换 ${s.toUpperCase()}`);
      }
    };
    stc.appendChild(b);
  }
  head.appendChild(stc);
  el.appendChild(head);

  function setState(state) {
    if (state && state !== 'unknown') curState = state;
    refreshStateBtns();
  }
  setState(initialState);

  // ===== 从站已断开: 保留子页面但清空参数, 提示重新扫描 =====
  const offline = (data && data.online === false);
  if (offline) {
    // 保留头部 (身份信息 + 断开状态), 不渲染参数列
    const off = document.createElement('div');
    off.className = 'slave-offline';
    const msg = document.createElement('div');
    msg.className = 'offline-msg';
    msg.textContent = '⚠ 从站已断开连接 — 参数已清空';
    off.appendChild(msg);
    const tip = document.createElement('div');
    tip.className = 'offline-tip';
    tip.textContent = '请先恢复物理连接, 然后点击下方「重新扫描」以重新加载该从站。';
    off.appendChild(tip);
    off.appendChild(makeRescanBtn('重新扫描总线'));
    el.appendChild(off);
    return { el, updateTx: () => {}, setState: () => {}, namePollTimer: null };
  }

  // ===== ESI 文件未找到: 该从站被无条件按在 PREOP, 提示上传 ESI =====
  const esiMissing = (data && data.esi_missing === true && data.online !== false);
  if (esiMissing) {
    const em = document.createElement('div');
    em.className = 'slave-mismatch';
    const msg = document.createElement('div');
    msg.className = 'mismatch-msg';
    msg.textContent = '⚠ 未找到该从站的 ESI 文件 — 已保持在 PREOP (不参与过程数据)';
    em.appendChild(msg);
    const tip = document.createElement('div');
    tip.className = 'mismatch-tip';
    tip.textContent = '没有 ESI 就无法确定参数名称与类型, 主站不保证过程数据配置正确, 故不允许进入 OP。'
      + '请上传该从站对应的 ESI XML 文件, 然后重新扫描总线; 匹配成功后该从站即可正常显示参数并进入 OP。';
    em.appendChild(tip);
    // 直达上传入口 (EEPROM 工具里的「上传 ESI 到开发板」)
    const upBtn = document.createElement('button');
    upBtn.textContent = '📤 上传该从站的 ESI 文件';
    upBtn.onclick = () => openEepromModal(pos);
    em.appendChild(upBtn);
    em.appendChild(makeRescanBtn('重新扫描总线'));
    el.appendChild(em);
    return { el, updateTx: () => {}, setState: () => {}, namePollTimer: null };
  }

  // ===== 身份不匹配: 只显示从站信息, 不显示具体参数 =====
  const mismatch = (data && data.mismatch === true && data.online !== false);
  if (mismatch) {
    const mm = document.createElement('div');
    mm.className = 'slave-mismatch';
    const msg = document.createElement('div');
    msg.className = 'mismatch-msg';
    msg.textContent = '⚠ SII(EEPROM) 名称与从站固件(CoE)名称不一致 — 已阻止该从站进 OP';
    mm.appendChild(msg);
    const tip = document.createElement('div');
    tip.className = 'mismatch-tip';
    tip.textContent = '为保证参数正确，具体参数暂不显示。请使用上方「上传 ESI」为该从站下载正确的 XML 配置，下载后重新扫描即可正常显示参数并进入 OP。';
    mm.appendChild(tip);
    el.appendChild(mm);
    return { el, updateTx: () => {}, setState: () => {}, namePollTimer: null };
  }

  // ===== 两列 =====
  const cols = document.createElement('div');
  cols.className = 'columns';
  cols.appendChild(buildCol('rx', 'RxPDO (主站 → 从站)', data.rx, true, pos, txEntries, nameCells, rxInputs));
  cols.appendChild(buildCol('tx', 'TxPDO (从站 → 主站)', data.tx, false, pos, txEntries, nameCells, null));
  el.appendChild(cols);

  // Tx 更新 (WS pdo 流)
  function updateTx(txList) {
    for (const v of txList) {
      const key = `${v.index}:${v.subindex}`;
      const ent = txEntries.get(key);
      if (!ent) continue;
      ent.raw = v.raw;
      ent.span.textContent = ent.opts.length
        ? fmtFromRaw(v.raw, ent.sel.value)
        : fmtValue(v.type, v.value);
    }
  }

  // 名称轮询: 主站 SDO 字典是增量抓取的, 重扫/重启后名称可能要 1~3 分钟才补齐;
  // 每 4s 拉一次布局, 就地更新名称单元格, 名称连续稳定一段时间后停止。
  let nameStale = 0;
  let namePolls = 0;
  let namePollTimer = null;
  async function pollNames() {
    if (activePos !== pos) return;   // 已切换从站
    if (++namePolls > 90) return;    // 最多轮询 ~6 min
    const json = await get(`/master/slaves/${pos}/pdo`);
    if (json.code !== 0) return;
    let changed = false;
    const all = [...(json.data.rx || []), ...(json.data.tx || [])];
    for (const e of all) {
      const td = nameCells.get(`${e.index}:${e.subindex}`);
      if (td && td.textContent !== e.name) {
        td.textContent = e.name;
        td.title = e.name;
        changed = true;
      }
    }
    nameStale = changed ? 0 : nameStale + 1;
    if (nameStale >= 10) return;     // 连续 40s 名称无变化 → 已稳定, 停止轮询
    namePollTimer = setTimeout(pollNames, 4000);
  }
  namePollTimer = setTimeout(pollNames, 4000);

  return { el, updateTx, setState, namePollTimer };
}

// ---------- 位模式重解释 ----------
function u32AsF32(u32) {
  const buf = new ArrayBuffer(4);
  new Uint32Array(buf)[0] = u32;
  return new Float32Array(buf)[0];
}
function u32AsS32(u32) {
  const buf = new ArrayBuffer(4);
  new Uint32Array(buf)[0] = u32;
  return new Int32Array(buf)[0];
}
function fmtFromRaw(raw, type) {
  if (type === 'u8')  return String(raw & 0xFF);
  if (type === 's8')  { const v = raw & 0xFF; return String(v >= 128 ? v - 256 : v); }
  if (type === 'u16') return String(raw & 0xFFFF);
  if (type === 's16') { const v = raw & 0xFFFF; return String(v >= 32768 ? v - 65536 : v); }
  if (type === 'u32') return String(raw >>> 0);
  if (type === 's32') return String(u32AsS32(raw >>> 0));
  if (type === 'f32') return u32AsF32(raw >>> 0).toPrecision(6);
  return String(raw);
}

// ---------- 分组 ----------
function groupByPdo(entries) {
  const groups = [];
  for (const m of entries) {
    const last = groups[groups.length - 1];
    if (last && last.pdo_index === m.pdo_index) last.items.push(m);
    else groups.push({ pdo_index: m.pdo_index, pdo_name: m.pdo_name, items: [m] });
  }
  return groups;
}

/** 按所属模块分组 (模块化设备)。module_ident 为空 = 设备级公共参数,
 *  该组始终排在最前; 其余模块保持条目原顺序。 */
function groupByModule(entries) {
  const order = [];
  const map = new Map();
  for (const m of entries) {
    const key = m.module_ident || '';
    let g = map.get(key);
    if (!g) {
      g = { ident: m.module_ident || '', name: m.module_name || '', items: [] };
      map.set(key, g);
      order.push(g);
    }
    g.items.push(m);
  }
  // 设备级组置顶 (其余保持稳定顺序)
  return order.sort((a, b) => {
    if (a.ident === '' && b.ident !== '') return -1;
    if (a.ident !== '' && b.ident === '') return 1;
    return 0;
  });
}

function typeSelect(bitLen, defaultType, onChange) {
  const opts = bitOptions(bitLen);
  const sel = document.createElement('select');
  for (const o of opts) {
    const opt = document.createElement('option');
    opt.value = o;
    opt.textContent = o;
    sel.appendChild(opt);
  }
  sel.value = opts.includes(defaultType) ? defaultType : (opts[0] || '');
  if (onChange) sel.onchange = onChange;
  return sel;
}

function buildCol(dir, title, entries, isRx, pos, txEntries, nameCells, rxInputs) {
  const col = document.createElement('div');
  col.className = 'col ' + dir;

  const h = document.createElement('h3');
  h.textContent = title;
  col.appendChild(h);

  /* 模块化设备 Profile: 先按模块分组, 每个模块一个浅色背景框
   * (设备级公共参数单独一组, 无背景色)。组内仍按 PDO 分小框。 */
  const modGroups = groupByModule(entries);
  let colorIndex = 0;
  for (const mg of modGroups) {
    const sect = document.createElement('div');
    sect.className = 'module-section';
    if (mg.ident) {
      sect.classList.add('module-color-' + (colorIndex % 6));
      colorIndex++;
      const mh = document.createElement('div');
      mh.className = 'module-head';
      mh.textContent = mg.name ? `${mg.name}  [${mg.ident}]` : `模块 ${mg.ident}`;
      sect.appendChild(mh);
    } else {
      sect.classList.add('module-none');
      if (modGroups.length > 1) {   // 与模块并存时才标注「设备公共参数」
        const mh = document.createElement('div');
        mh.className = 'module-head';
        mh.textContent = '设备公共参数';
        sect.appendChild(mh);
      }
    }
    for (const g of groupByPdo(mg.items)) {
      sect.appendChild(buildPdoGroup(g, isRx, pos, txEntries, nameCells, rxInputs));
    }
    col.appendChild(sect);
  }
  return col;
}

/** 构建单个 PDO 小框 (模块化设备的模块内部也用它)。 */
function buildPdoGroup(g, isRx, pos, txEntries, nameCells, rxInputs) {
  {
    const box = document.createElement('div');
    box.className = 'pdo-group';
    const gh = document.createElement('h4');
    const idx = document.createElement('span');
    idx.textContent = g.pdo_index;
    gh.appendChild(idx);
    if (g.pdo_name) {
      const nm = document.createElement('span');
      nm.className = 'nm';
      nm.textContent = g.pdo_name;
      gh.appendChild(nm);
    }
    box.appendChild(gh);

    const table = document.createElement('table');
    table.innerHTML =
      '<colgroup>' +
      '<col style="width:20%"><col style="width:36%"><col style="width:10%"><col style="width:34%">' +
      '</colgroup>' +
      '<thead><tr><th>索引</th><th>名称</th><th>位数</th><th>值</th></tr></thead>';
    const tbody = document.createElement('tbody');
    table.appendChild(tbody);

    for (const m of g.items) {
      const opts = bitOptions(m.bit_length);
      // 索引列 subindex 用 16 进制 (2 位, 大写), 与 ethercat pdo 风格一致
      const subHex = m.subindex.toString(16).padStart(2, '0').toUpperCase();
      const key = `${m.index}:${m.subindex}`;
      const tr = document.createElement('tr');

      const idxTd = document.createElement('td');
      idxTd.className = 'mono';
      idxTd.textContent = `${m.index}:${subHex}`;
      tr.appendChild(idxTd);

      const nameTd = document.createElement('td');
      nameTd.title = m.name;
      nameTd.textContent = m.name;
      tr.appendChild(nameTd);
      nameCells.set(key, nameTd);

      const bitTd = document.createElement('td');
      bitTd.textContent = String(m.bit_length);
      tr.appendChild(bitTd);

      const td = document.createElement('td');

      if (isRx) {
        const wrap = document.createElement('div');
        wrap.className = 'val-cell';
        // 单条立即下发: 数值回车生效, bool 选择后生效
        const sendOne = (type, value) => sendRxValue(pos, m.index, m.subindex, type, value, m.name);
        // 后端缓存了上次下发的值: 重新打开网页或多个用户同时打开时回显该值
        // (无缓存则默认 0)。
        const cachedValue = (m.has_value && typeof m.value === 'number') ? m.value : null;
        if (m.type === 'bool') {
          const sel = document.createElement('select');
          sel.innerHTML = '<option value="0">false</option><option value="1">true</option>';
          if (cachedValue !== null) sel.value = cachedValue ? '1' : '0';
          sel.onchange = () => sendOne('bool', parseInt(sel.value, 10));
          wrap.appendChild(sel);
          if (rxInputs) rxInputs.push(sel);   // 清0时重置
        } else {
          const input = document.createElement('input');
          input.type = 'number';
          input.step = m.type === 'f32' ? 'any' : '1';
          input.value = (cachedValue !== null) ? String(cachedValue) : '0';
          // 禁用滚轮调整 (只能键盘输入), 光标不在输入框时不拦截滚动
          input.addEventListener('wheel', (e) => {
            if (document.activeElement === input) e.preventDefault();
          }, { passive: false });
          wrap.appendChild(input);
          if (rxInputs) rxInputs.push(input);   // 清0时重置
          if (opts.length && !m.type_locked) {
            // 无 ESI → 类型可切换 (用缓存的类型回显用户上次选择)
            const sel = typeSelect(m.bit_length, m.cached_type || m.type, () => {
              input.step = sel.value === 'f32' ? 'any' : '1';
            });
            if (sel.value === 'f32') input.step = 'any';
            wrap.appendChild(sel);
            // 回车立即生效 (按当前选中的类型解释)
            input.addEventListener('keydown', (e) => {
              if (e.key !== 'Enter') return;
              e.preventDefault();
              input.blur();   // 提交后移出焦点, 明确「已下发」观感
              const t = sel.value;
              sendOne(t, t === 'f32' ? (parseFloat(input.value) || 0)
                                     : (parseInt(input.value, 10) || 0));
            });
          } else {
            // ESI 锁定类型 (或非常规位宽): 固定类型, 仅显示类型文本
            if (opts.length) {
              const lbl = document.createElement('span');
              lbl.className = 'type-lock';
              lbl.title = 'ESI 已锁定类型';
              lbl.textContent = m.type;
              wrap.appendChild(lbl);
            }
            input.addEventListener('keydown', (e) => {
              if (e.key !== 'Enter') return;
              e.preventDefault();
              input.blur();   // 提交后移出焦点, 明确「已下发」观感
              sendOne(m.type, m.type === 'f32' ? (parseFloat(input.value) || 0)
                                               : (parseInt(input.value, 10) || 0));
            });
          }
        }
        td.appendChild(wrap);
      } else {
        const wrap = document.createElement('div');
        wrap.className = 'val-cell';
        const span = document.createElement('span');
        span.textContent = '-';
        wrap.appendChild(span);
        const key = `${m.index}:${m.subindex}`;
        if (opts.length && !m.type_locked) {
          const sel = typeSelect(m.bit_length, m.type, () => {
            const ent = txEntries.get(key);
            if (ent) ent.span.textContent = fmtFromRaw(ent.raw, sel.value);
          });
          wrap.appendChild(sel);
          txEntries.set(key, { span, sel, raw: 0, opts });
        } else {
          if (opts.length) {
            const lbl = document.createElement('span');
            lbl.className = 'type-lock';
            lbl.title = 'ESI 已锁定类型';
            lbl.textContent = m.type;
            wrap.appendChild(lbl);
          }
          // opts 置空: updateTx 走 fmtValue(v.type, v.value), 避免解引用 null sel
          txEntries.set(key, { span, sel: null, raw: 0, opts: [] });
        }
        td.appendChild(wrap);
      }
      tr.appendChild(td);
      tbody.appendChild(tr);
    }
    box.appendChild(table);
    return box;
  }
}

// ---------- 主站控制 ----------
function bindControls() {
  $('btn-start').onclick = async () => {
    setOpOverlay('starting', 0);   // 立即提示, 后续由状态流校正/关闭
    const r = await call('/master/start', {
      mode: $('ctl-mode').value,
      cycle_us: parseInt($('ctl-cycle').value, 10) || 1000,
    });
    if (r) refreshAll();
  };
  $('btn-stop').onclick = async () => {
    const r = await call('/master/stop');
    if (r) { closeSlaveViews(); toast('主站已停止 — 请点击「启动」'); }
    refreshStatus();
  };
  $('btn-restart').onclick = async () => {
    setOpOverlay('restarting', 0);   // 立即提示, 后续由状态流校正/关闭
    const r = await call('/master/restart', {
      mode: $('ctl-mode').value,
      cycle_us: parseInt($('ctl-cycle').value, 10) || 1000,
    });
    if (r) refreshAll();
  };
  $('btn-rescan').onclick = async () => {
    setOpOverlay('rescanning', 0);   // 立即提示, 后续由状态流校正/关闭
    const r = await call('/master/rescan');
    if (r) refreshAll();
  };

  $('btn-estop').onclick = async () => {
    const r = await call('/master/estop');
    if (r) {
      closeSlaveViews();
      toast('已急停: 清零所有输出 → 从站切 INIT → 主站已停止');
      refreshAll();
    }
  };

  // 兼容性模式开关: 只按 Product Code + Serial 匹配 ESI 文件。
  // 立即写后端并持久化; 若主站正在运行, 需重启才会按新模式重新匹配。
  const compatBox = $('ctl-compat');
  if (compatBox) {
    compatBox.onchange = async () => {
      const want = compatBox.checked;
      compatPending = want;
      setCompatLabel(want);
      const r = await call('/master/esi-compat', { enable: want, persist: true });
      compatPending = null;
      if (!r) {                       // 失败: 回弹到后端真实状态
        await refreshStatus();
        return;
      }
      compatBox.checked = !!r.enable;
      setCompatLabel(r.enable);
      if (r.enable) {
        toast(r.need_restart
          ? '兼容模式已开启 (仅 Product Code + Serial) — 请点「重启」重新匹配 ESI'
          : '兼容模式已开启 (仅 Product Code + Serial)');
      } else {
        toast(r.need_restart
          ? '兼容模式已关闭 (设备名 + 全字段匹配) — 请点「重启」重新匹配 ESI'
          : '兼容模式已关闭 (设备名 + 全字段匹配)');
      }
      if (r.need_restart) refreshAll();
    };
  }
}

// ---------- 刷新 ----------
async function refreshStatus() {
  const json = await get('/master/status');
  if (json.code === 0) applyStatus(json.data);
}
function slavesKey(list) {
  // 拓扑指纹: 数量 + position + esi 文件。
  // 不含 name: 名称由面板内 pollNames 就地更新, 不应触发整表重建;
  // 不含 online: 在线状态由 WS status 实时驱动。
  if (!list || !list.length) return '0';
  return list.map((s) => `${s.position}:${s.esi_file || ''}`).join('|');
}
// 仅刷新从站数组; 仅当拓扑指纹变化或 activePos 越界时才操作 DOM (重绘标签/重建面板)。
// 避免固定 3s 重建标签造成闪动 / 打断正在编辑的输入框。
async function refreshSlaves() {
  const json = await get('/master/slaves');
  if (json.code !== 0) return;
  const newList = json.data || [];
  const key = slavesKey(newList);
  const listChanged = (key !== lastSlavesKey);
  const posInvalid = (activePos >= newList.length);
  const needInit = (activePos < 0 && newList.length > 0);
  lastSlavesKey = key;
  slaves = newList;
  if (listChanged) lastOnline = [];   // 拓扑变化: 重置在线状态基线, 由 applyStatus 重新学习

  if (needInit) {
    activePos = 0;
    selectSlave(activePos);
    return;
  }
  if (posInvalid) {
    if (newList.length === 0) {
      // 主站被外部停止 / 重扫后从站清空: 关闭子页面回到占位态,
      // 避免残留旧的从站面板与数据
      if (activePos >= 0) closeSlaveViews();
      else renderTabs();
      return;
    }
    activePos = 0;
    renderTabs();
    selectSlave(0);
    return;
  }
  if (listChanged) renderTabs();   // 拓扑变化: 重绘标签 (不重建面板)
}
// 关闭所有从站页面并重置到「主站未启动」占位态
function closeSlaveViews() {
  if (panel && panel.namePollTimer) clearTimeout(panel.namePollTimer);
  panel = null;
  activePos = -1;
  slaves = [];
  lastSlavesKey = '';
  lastOnline = [];
  clearNotifications();   // 主站停止后清空掉线通知
  const tabs = $('tabs');
  if (tabs) tabs.innerHTML = '';
  const content = $('content');
  if (content) content.innerHTML = '<div id="placeholder">主站已停止 — 请点击「启动」重新扫描从站。</div>';
}

// 关闭当前从站子页面 (掉线时): 回到占位态, 其它从站标签保留
function closeActivePanel() {
  if (panel && panel.namePollTimer) clearTimeout(panel.namePollTimer);
  panel = null;
  activePos = -1;
  renderTabs();
  const content = $('content');
  if (content) content.innerHTML = '<div id="placeholder">从站已断开 — 已关闭其子页面。</div>';
}

function refreshAll() { refreshStatus(); refreshSlaves(); }

// ---------- WebSocket ----------
function connectWs() {
  const ws = new WebSocket(wsUrl('/api/v1/ws'));
  ws.onopen = () => ws.send(JSON.stringify({ type: 'subscribe', streams: ['pdo', 'status'] }));
  ws.onmessage = (e) => {
    let m;
    try { m = JSON.parse(e.data); } catch { return; }
    if (m.type === 'status') applyStatus(m.data);
    else if (m.type === 'pdo' && m.data && Array.isArray(m.data.slaves)) {
      for (const s of m.data.slaves) {
        if (s.position === activePos && panel) panel.updateTx(s.tx);
      }
    }
  };
  ws.onclose = () => setTimeout(connectWs, 2000);
}

// ---------- 启动 ----------
bindControls();
refreshAll();
connectWs();

// 热插拔: 轮询从站列表, 检测到拓扑变化 (数量/名称/esi 变化) 时自动重建标签与子页面;
// 在线/掉线翻转由 WS status 实时驱动 (applyStatus → refreshSlaves)。
setInterval(refreshSlaves, 3000);
// 状态轮询兜底 (WS 断开时): 保证顶栏状态与「启动/重启/重扫」覆盖层仍能更新
setInterval(refreshStatus, 3000);
