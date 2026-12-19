// Print the page-facing window.osfui members the candidate build gives modern and legacy views.
// Loads only OSF UI's own scripts (never consumer code) in a VM with a minimal DOM.
// Usage: node tests/consumers/api_surface.cjs [repo root]
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const repo = path.resolve(process.argv[2] || path.join(__dirname, '../..'));
const read = file => fs.readFileSync(path.join(repo, file), 'utf8');

function surface(files) {
  const node = () => new Proxy(function () {}, {
    get: (target, key) => key === Symbol.toPrimitive ? () => '' : key === 'length' ? 0 : node(),
    apply: () => node(), construct: () => node(), set: () => true,
  });
  const window = { addEventListener() {}, removeEventListener() {}, dispatchEvent() { return true; },
    chrome: { webview: { postMessage() {}, addEventListener() {} } },
    location: { href: 'https://osfui.local/mod/view/index.html', search: '', hash: '' },
    navigator: { userAgent: 'consumer-surface', getGamepads: () => [] } };
  const document = { readyState: 'complete', addEventListener() {}, removeEventListener() {},
    getElementById: () => null, querySelector: () => null, querySelectorAll: () => [],
    createElement: () => node(), documentElement: node(), head: node(), body: node(),
    currentScript: { src: 'https://osfui.local/shared/osfui.js', dataset: {} } };
  const context = vm.createContext({ window, document, console: { log() {}, warn() {}, error() {}, info() {}, debug() {} },
    chrome: window.chrome, navigator: window.navigator, location: window.location,
    setTimeout: () => 0, clearTimeout() {}, setInterval: () => 0, clearInterval() {},
    requestAnimationFrame: () => 0, cancelAnimationFrame() {}, queueMicrotask: () => {},
    CustomEvent: class { constructor(type, init) { this.type = type; this.detail = init && init.detail; } },
    Event: class { constructor(type) { this.type = type; } }, EventTarget, performance, Promise, URL, JSON, Symbol, TextEncoder });
  window.window = window; window.document = document; window.self = window; window.globalThis = window;
  // bridge-core.js is a function expression; the transport file supplies its call arguments.
  const [core, transport, ...rest] = files;
  // Releases before the shared core (2.0.0) ship a self-contained shim.
  const coreText = fs.existsSync(path.join(repo, core)) ? read(core) : '';
  vm.runInContext(coreText + read(transport), context, { filename: transport });
  for (const file of rest) vm.runInContext(read(file), context, { filename: file });
  const out = new Set();
  const walk = (value, prefix, depth) => {
    // Functions are leaves; objects list own and inherited members, minus the realm's Object.prototype.
    if (value === null || typeof value !== 'object' || depth > 2) return;
    const keys = new Set();
    for (let o = value; o && Object.getPrototypeOf(o) !== null; o = Object.getPrototypeOf(o))
      for (const key of Object.getOwnPropertyNames(o)) if (key !== 'constructor') keys.add(key);
    for (const key of keys) {
      const name = prefix + '.' + key;
      out.add(name);
      let child;
      try { child = value[key]; } catch (_) { continue; }
      walk(child, name, depth + 1);
    }
  };
  walk(window.osfui, 'osfui', 1);
  return [...out].sort();
}

const bridge = ['tools/browser_shared/bridge-core.js', 'tools/webview2_host/scripts/bridge-shim.js'];
process.stdout.write(JSON.stringify({
  modern: surface([...bridge, 'web/osfui.js']),
  modernInjectedOnly: surface(bridge),
  legacy: surface([...bridge, 'src/Compat/V1/web-transport.js', 'src/Compat/V1/web/osfui.js']),
}, null, 1));
