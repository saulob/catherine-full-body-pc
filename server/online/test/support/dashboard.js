// The dashboard script run against the Worker's own routes, over a small stand-in for the DOM, and a service with both
// objects behind one env: the report store (limits off) and an in-process lobby answering the metrics routes.
import { LocalHost, objectBinding, sqliteStore } from '../../local/host.js';
import { ADMIN_HTML, ADMIN_JS } from '../../src/admin_page.js';
import { answerMetrics } from '../../src/lobby/internal.js';
import { Lobby } from '../../src/lobby/lobby.js';
import { ReportDesk } from '../../src/reports/desk.js';

export const LAYOUT = { listTop: 500, header: 30, row: 30, listView: 300 };

// worker: src/worker.js, imported by the caller once the 'cloudflare:workers' hook is in place.
export function onlineService(worker, token, { now = () => Date.now() } = {}) {
  const env = { CFB_DASHBOARD_TOKEN: token };
  const { binding, object, state } = objectBinding(worker.CfbReportsObject, env);
  env.REPORTS = binding;
  object.desk = new ReportDesk(worker.storageHost(state), { limits: false });
  const host = new LocalHost(sqliteStore(), { now, log: () => {} });
  const lobby = new Lobby(host, {});
  const stub = { fetch: async (input, init) => answerMetrics(lobby, new Request(input, init)) ?? new Response('Not found', { status: 404 }) };
  env.LOBBY = { idFromName: (name) => name, get: () => stub };
  const fetch = (path, init = {}) => worker.routeRequest(new Request(`https://cfb-online.example${path}`, init), env, () => {});
  return { env, object, lobby, host, fetch };
}

export async function adminPage(svc, { stored = {}, clipboard = null } = {}) {
  const page = { active: null, requests: [] };
  class Node {
    constructor(tag) {
      Object.assign(this, { tag, children: [], listeners: {}, className: '', hidden: false, value: '', ownText: '', attrs: {}, parent: null,
        disabled: false, checked: false, style: {}, offsetWidth: 50, offsetHeight: 20 });
    }

    get firstChild() { return this.children[0] ?? null; }

    get textContent() { return this.ownText + this.children.map((c) => c.textContent).join(''); }

    set textContent(text) {
      this.children = [];
      this.ownText = String(text);
    }

    appendChild(child) {
      child.parent = this;
      this.children.push(child);
      return child;
    }

    removeChild(child) {
      this.children = this.children.filter((c) => c !== child);
      child.parent = null;
      return child;
    }

    setAttribute(name, value) { this.attrs[name] = String(value); }

    getAttribute(name) { return this.attrs[name] ?? null; }

    hasClass(name) { return (this.attrs.class ?? this.className).split(' ').includes(name); }

    addEventListener(type, fn) { (this.listeners[type] ??= []).push(fn); }

    fire(type, e = { preventDefault() {} }) {
      for (const fn of this.listeners[type] ?? []) fn(e);
      return e;
    }

    click() {}

    focus() { page.active = this; }

    contains(node) { return node === this || this.children.some((c) => c.contains(node)); }

    getBoundingClientRect() { return { top: rectTop(this), left: 0 }; }

    scrollIntoView() { win.scrollTo(0, 1200); }

    find(predicate, found = []) {
      for (const child of this.children) {
        if (predicate(child)) found.push(child);
        child.find(predicate, found);
      }
      return found;
    }
  }
  const ids = new Map();
  const get = (id) => {
    if (!ids.has(id)) ids.set(id, new Node('div'));
    return ids.get(id);
  };
  for (const [, id] of ADMIN_HTML.matchAll(/id="([a-z-]+)"[^>]*\shidden/g)) get(id).hidden = true;
  get('range').value = /<option value="([0-9]+)" selected>/.exec(ADMIN_HTML)[1];
  const win = { innerWidth: 1200, innerHeight: 800, scrollX: 0, scrollY: 0, scrollTo(x, y) { this.scrollX = Math.max(0, x); this.scrollY = Math.max(0, y); } };
  const list = get('bug-list-scroll');
  const rowCount = () => get('bug-list').children.find((c) => c.tag === 'tbody')?.children.length ?? 0;
  let rawTop = 0;
  Object.defineProperty(list, 'scrollTop', {
    get: () => Math.max(0, Math.min(rawTop, LAYOUT.header + rowCount() * LAYOUT.row - LAYOUT.listView)),
    set: (v) => { rawTop = Math.max(0, Math.min(Number(v) || 0, LAYOUT.header + rowCount() * LAYOUT.row - LAYOUT.listView)); },
  });
  list.scrollLeft = 0;
  function rectTop(node) {
    const top = LAYOUT.listTop - win.scrollY;
    if (node === list) return top;
    if (node.tag === 'tr' && node.parent?.tag === 'tbody') return top + LAYOUT.header + node.parent.children.indexOf(node) * LAYOUT.row - list.scrollTop;
    return 0;
  }
  const documentListeners = {};
  const cards = [...ADMIN_HTML.matchAll(/<div class="card"[^>]*data-help="([^"]*)"/g)].map((m) => {
    const card = new Node('div');
    card.setAttribute('data-help', m[1]);
    return card;
  });
  const document = {
    hidden: false,
    getElementById: get,
    createElement: (tag) => new Node(tag),
    createElementNS: (ns, tag) => new Node(tag),
    createTextNode: (text) => Object.assign(new Node('#text'), { ownText: text }),
    querySelectorAll: () => cards,
    addEventListener: (type, fn) => { (documentListeners[type] ??= []).push(fn); },
    get activeElement() { return page.active; },
  };
  const store = new Map(Object.entries(stored));
  const storage = { getItem: (key) => store.get(key) ?? null, setItem: (key, value) => { store.set(key, String(value)); }, removeItem: (key) => { store.delete(key); } };
  const fetch = async (path, options) => {
    page.requests.push({ path, method: options.method, authorization: options.headers.Authorization, credentials: options.credentials });
    return svc.fetch(path, { method: options.method, body: options.body, headers: options.headers });
  };
  const urls = { createObjectURL: () => 'blob:test', revokeObjectURL() {} };
  const navigator = clipboard ? { clipboard } : {};
  const timers = [];
  new Function('document', 'window', 'fetch', 'sessionStorage', 'URL', 'navigator', 'setTimeout', 'setInterval', 'clearInterval', ADMIN_JS)(
    document, win, fetch, storage, urls, navigator, () => 0, (fn, ms) => timers.push({ fn, ms }), () => {});
  const settle = async () => {
    for (let i = 0; i < 40; i++) await new Promise((resolve) => setImmediate(resolve));
  };
  await settle();
  return Object.assign(page, { get, ids, settle, win, list, store, documentListeners, cards, timers });
}
