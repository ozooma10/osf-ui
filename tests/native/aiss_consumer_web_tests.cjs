// Exercise the installed, unchanged companion log through the shipped bridge.
// This checks messages and rendering logic, not browser layout or game data.
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

test('original AISS sends populated memory requests and renders memory replies',
  { skip: !process.env.OSFUI_AISS_ROOT }, async () => {
    class Element {
      constructor() {
        this.children = []; this.listeners = {}; this.style = {}; this.value = '';
        this.attributes = new Map();
        this.classList = { add() {}, remove() {}, toggle() {} };
      }
      set innerHTML(value) { this.html = value; this.children = []; }
      get innerHTML() { return this.html || ''; }
      appendChild(child) { child.parent = this; this.children.push(child); }
      append(...children) { for (const child of children) this.appendChild(child); }
      after(...siblings) {
        if (!this.parent) return;
        for (const sibling of siblings) sibling.parent = this.parent;
        this.parent.children.splice(this.parent.children.indexOf(this) + 1, 0, ...siblings);
      }
      find(predicate) {
        if (predicate(this)) return this;
        for (const child of this.children) {
          const match = child.find(predicate);
          if (match) return match;
        }
      }
      addEventListener(name, callback) { this.listeners[name] = callback; }
      setAttribute(name, value) { this.attributes.set(name, String(value)); }
    }
    const elements = new Map(), sent = [], body = new Element();
    const document = {
      getElementById(id) {
        if (!elements.has(id)) {
          const element = new Element();
          elements.set(id, element);
          body.appendChild(element);
        }
        return elements.get(id);
      },
      createElement() { return new Element(); }, addEventListener() {}, visibilityState: 'visible'
    };
    let deliver;
    const chrome = { webview: {
      postMessage: text => sent.push(JSON.parse(text)),
      addEventListener: (_, fn) => { deliver = fn; },
    } };
    const window = new EventTarget();
    window.chrome = chrome;
    class CustomEvent extends Event {
      constructor(type, options) { super(type); this.detail = options.detail; }
    }
    // The installed page's roster fallback timer can outlive the fixture by ten seconds.
    const context = vm.createContext({ window, chrome, document, console, TextEncoder,
      setTimeout: (...args) => setTimeout(...args).unref(), clearTimeout, CustomEvent });
    vm.runInContext(fs.readFileSync('tools/browser_shared/bridge-core.js', 'utf8') +
      fs.readFileSync('tools/webview2_host/scripts/bridge-shim.js', 'utf8'), context);
    vm.runInContext(fs.readFileSync('src/Compat/V1/web-transport.js', 'utf8'), context);
    vm.runInContext(fs.readFileSync('src/Compat/V1/web/osfui.js', 'utf8'), context);
    context.osfui = window.osfui;
    vm.runInContext(fs.readFileSync(path.join(process.env.OSFUI_AISS_ROOT,
      'SFSE/Plugins/OSFUI/views/x2357aiss.companionlog/companionlog/main.js'), 'utf8'), context);
    const receive = message => deliver({ data: message });
    receive({ kind: 'ready', payload: { version: '2.1.0' } });
    await Promise.resolve();
    assert.ok(sent.some(m => m.name === 'x2357aiss.companionlog.roster.get'));
    receive({ kind: 'event', name: 'x2357aiss.companionlog.roster', payload: { roster: [
      { npc_id: 'sarah_morgan', display_name: 'Sarah Morgan', core_identity: 'Test profile', curated: true }
    ] } });
    const item = elements.get('roster-list').find(e => e.listeners.click);
    assert.ok(item); item.listeners.click();
    // Current companions try their optional backend before sending the native fallback requests.
    await new Promise(setImmediate);
    for (const name of ['memory', 'history']) {
      const request = sent.find(m => m.name === `x2357aiss.companionlog.${name}.get`);
      assert.deepEqual(request.payload, { command: request.name, npc_id: 'sarah_morgan', save_slot: 'Default' });
    }
    assert.equal(elements.get('empty-state').hidden, true);
    assert.equal(elements.get('npc-detail').hidden, false);
    assert.equal(elements.get('npc-name').textContent, 'Sarah Morgan');
    assert.match(elements.get('npc-relationship-summary').innerHTML, /Loading/);
    receive({ kind: 'event', name: 'x2357aiss.companionlog.memory', payload: {
      relationship_summary: 'Memory reply reached the original consumer', priority_memories: []
    } });
    assert.equal(elements.get('npc-relationship-summary').children[0].textContent,
      'Memory reply reached the original consumer');
    receive({ kind: 'event', name: 'x2357aiss.companionlog.memory', payload: {} });
    assert.equal(elements.get('npc-relationship-summary').children[0].textContent,
      'No history with this companion yet.');
    elements.get('refresh-btn').listeners.click();
    await new Promise(setImmediate);
    assert.match(elements.get('npc-relationship-summary').innerHTML, /Loading/,
      'Without a native memory reply the original consumer remains loading');
    receive({ kind: 'event', name: 'x2357aiss.companionlog.memory', payload: null });
    assert.equal(elements.get('npc-relationship-summary').children[0].textContent,
      'No history with this companion yet.');
  });
