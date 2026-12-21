// Exercise the real injected scripts and SDK together without starting a browser.
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const bridge = fs.readFileSync('tools/browser_shared/bridge-core.js', 'utf8') +
  fs.readFileSync('tools/cef_host/bridge.js', 'utf8');
const modern = fs.readFileSync('web/osfui.js', 'utf8');
const legacy = fs.readFileSync('src/Compat/V1/web/osfui.js', 'utf8');
const adapter = fs.readFileSync('src/Compat/V1/web-transport.js', 'utf8');

function fixture() {
  const sent = [], blurred = [];
  const window = { __osfCefPost: text => sent.push(text.startsWith('__osfui.session:') ? text : JSON.parse(text)) };
  const context = vm.createContext({ window, console, TextEncoder, setTimeout, clearTimeout,
    document: { activeElement: { blur: () => blurred.push(true) } } });
  vm.runInContext(bridge, context);
  return { window, context, sent, blurred, api: window.osfui,
    receive: message => window.__osfCefReceive(JSON.stringify(message)) };
}

test('a load before SDK attachment drops retired state and acknowledges on the page channel', () => {
  const { window, api, context, sent, receive } = fixture();
  receive({ kind: 'ready', payload: { mod: 'acme' } });
  receive({ kind: 'state', mod: 'acme', key: 'form', value: 42, sessionScoped: true });
  receive({ kind: 'state', mod: 'acme', key: 'native', value: 1 });
  window.__osfCefReceive('__osfui.session:18');
  vm.runInContext(modern, context);
  assert.equal(sent[0], '__osfui.session:18');
  assert.equal(sent[1].name, 'osfui.hello');
  assert.equal(api.state.get('form'), undefined);
  assert.equal(api.state.get('native'), 1);
});

test('CEF bridge preserves buffered startup, modern requests, state and gamepad events', async () => {
  const { api, context, sent, receive } = fixture();
  receive({ kind: 'ready', payload: { mod: 'acme' } });
  receive({ kind: 'state', mod: 'acme', key: 'count', value: 4 });
  vm.runInContext(modern, context);
  assert.equal(sent[0].name, 'osfui.hello');
  assert.equal(api.state.get('count'), 4);
  const reply = api.request('change', { value: 5 });
  const id = sent.at(-1).id;
  assert.deepEqual(sent.at(-1), { kind: 'request', name: 'change', id, payload: { value: 5 } });
  receive({ kind: 'reply', id, payload: { ok: true } });
  assert.equal((await reply).ok, true);
  let button;
  api.on('ui.gamepad', event => { button = event.button; });
  receive({ kind: 'event', name: 'ui.gamepad', payload: { button: 'confirm' } });
  assert.equal(button, 'confirm');
});

test('CEF injection supports the existing legacy facade and correlation IDs', async () => {
  const { api, context, sent, receive } = fixture();
  vm.runInContext(adapter, context);
  vm.runInContext(legacy, context);
  assert.equal(sent.filter(message => message.name === 'osfui.hello').length, 1);
  receive({ kind: 'ready', payload: { version: '2.0.0' } });
  assert.equal((await api.ready).version, '2.0.0');
  const reply = api.call('menu.close');
  receive({ kind: 'reply', id: sent.at(-1).id, payload: {
    __osfuiV1Reply: true, type: 'menu.closed', payload: { ok: true } } });
  assert.equal((await reply).ok, true);
});

for (const legacyMode of [false, true]) {
  test(`a late reply cannot settle a replacement ${legacyMode ? 'legacy' : 'modern'} request`, async () => {
    function request() {
      const f = fixture();
      if (legacyMode) vm.runInContext(adapter, f.context);
      vm.runInContext(legacyMode ? legacy : modern, f.context);
      const result = legacyMode ? f.api.call('example.read') : f.api.request('example.read');
      const id = f.sent.at(-1).id;
      assert.ok(id && id.length <= 64);
      return { result, id, receive: f.receive };
    }
    const old = request(), current = request();
    assert.notEqual(old.id, current.id);
    const late = { kind: 'reply', id: old.id, payload: { value: 1 } };
    old.receive(late);
    current.receive(late);
    current.receive({ ...late, id: current.id, payload: { value: 2 } });
    assert.equal((await old.result).value, 1);
    assert.equal((await current.result).value, 2);
  });
  test(`live ${legacyMode ? 'legacy' : 'modern'} SDK state uses one JSON parse and replays buffered state`, () => {
    const { api, context, receive } = fixture();
    if (legacyMode) vm.runInContext(adapter, context);
    receive({ kind: 'state', mod: 'acme', key: 'early', value: 4 });
    vm.runInContext(legacyMode ? legacy : modern, context);
    const read = key => legacyMode ? api.data.get(key) : api.state.get('acme/' + key);
    assert.equal(read('early'), 4);
    vm.runInContext("let parses = 0; const parse = JSON.parse; JSON.parse = s => { ++parses; return parse(s); };", context);
    receive({ kind: 'state', mod: 'acme', key: 'live', value: 9 });
    assert.equal(read('live'), 9);
    assert.equal(vm.runInContext('parses', context), 1);
  });
}

test('raw onMessage handlers still receive exactly the original text argument', () => {
  const { api, window } = fixture();
  const received = [];
  api.onMessage = (...args) => received.push(args);
  for (const text of ['{ "kind" : "ready" }', 'not json']) window.__osfCefReceive(text);
  assert.deepEqual(received, [['{ "kind" : "ready" }'], ['not json']]);
});

test('CEF visibility clears DOM focus and delivery is bounded before the SDK attaches', () => {
  const { api, window, receive, blurred } = fixture();
  for (let i = 0; i < 70; ++i) receive({ index: i });
  const received = [];
  api.onMessage = text => received.push(JSON.parse(text));
  assert.equal(received.length, 64);
  assert.equal(received.at(-1).index, 63);
  receive({ kind: 'event', name: 'ui.visibility', payload: { visible: false } });
  assert.equal(blurred.length, 1);
  receive({ kind: 'event', name: 'ui.visibility', payload: { visible: true } });
  assert.equal(blurred.length, 1);
  assert.equal(Object.getOwnPropertyDescriptor(window, '__osfCefReceive').writable, false);
});
