/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
// api.js — REST / WebSocket 客户端封装
const API = '/api/v1';

async function request(method, path, body) {
  const opt = { method, headers: {} };
  if (body !== undefined) {
    opt.headers['Content-Type'] = 'application/json';
    opt.body = JSON.stringify(body);
  }
  let resp;
  try {
    resp = await fetch(API + path, opt);
  } catch (err) {
    // 网络层失败 (服务不可达/连接重置): 统一转成业务错误对象, 调用方按 code!==0 处理
    return { code: -1, message: `网络错误: ${err.message || err}` };
  }
  try {
    return await resp.json();
  } catch (err) {
    return { code: -1, message: `响应解析失败 (HTTP ${resp.status})` };
  }
}

export const get  = (p) => request('GET', p);
export const post = (p, b) => request('POST', p, b);
export const put  = (p, b) => request('PUT', p, b);

// 上传原始文本 (ESI XML): POST raw body, 非 JSON
export const uploadText = (p, text, query = '') =>
  fetch(API + p + (query ? '?' + query : ''), {
    method: 'POST',
    headers: { 'Content-Type': 'application/xml' },
    body: text,
  })
    .then((r) => r.json())
    .catch((err) => ({ code: -1, message: `网络错误: ${err.message || err}` }));

export function wsUrl(path) {
  const proto = location.protocol === 'https:' ? 'wss:' : 'ws:';
  return `${proto}//${location.host}${path}`;
}

// 值格式化 (按 PDO 类型)
export function fmtValue(type, v) {
  if (type === 'bool') return v ? 'true' : 'false';
  if (type === 'f32') return (typeof v === 'number') ? v.toPrecision(6) : String(v);
  // 整型
  return String(Math.round(v));
}

export function inputType(type) {
  return type === 'bool' ? 'checkbox' : 'number';
}
