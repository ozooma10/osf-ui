// Injected after the native bridge only for views discovered in the legacy root.
// Bundled 1.x helpers cannot be replaced through the shared/osfui.js asset URL.
(() => {
  const bridge = window.osfui;
  const post = bridge.postMessage;
  const acceptsEnvelope = Symbol.for('osfui.acceptsParsedEnvelope');
  const receiver = Object.getOwnPropertyDescriptor(bridge, 'onMessage');
  let handler = receiver.get();
  let greeted = false;

  // Bundled helpers can restart at q1 after a page-initiated reload. Keep
  // their IDs local to this document, including for typed replies and errors.
  const prefix = 'v1-' + (window.crypto?.randomUUID?.() ?? Math.random().toString(36).slice(2)) + '-';
  const requests = new Map();
  const sessionKeys = new Set();
  const utf8 = new TextEncoder();
  let sequence = 0;

  const hello = () => {
    if (greeted) return;
    greeted = true;
    post(JSON.stringify({ kind: 'send', name: 'osfui.hello', payload: {} }));
  };

  bridge.postMessage = json => {
    let message;
    try { message = JSON.parse(json); } catch (_) { return post(json); }
    if (message && !Object.hasOwn(message, 'kind') && message.type === 'ui.command') {
      const payload = message.payload;
      if (payload && typeof payload === 'object' && !Array.isArray(payload)) {
        const request = Object.hasOwn(message, 'requestId');
        message = { kind: request ? 'request' : 'send', name: payload.command, payload,
          ...(request ? { id: message.requestId } : {}) };
        if (!request) json = JSON.stringify(message);
      }
    }
    if (message && message.kind === 'send' && message.name === 'osfui.hello') return hello();
    if (message?.kind === 'request') {
      const id = message.id;
      // Preserve malformed IDs for native rejection.
      if (typeof id !== 'string' || !id.length || id.length > 64 || utf8.encode(id).length > 64)
        return post(JSON.stringify(message));
      const wireId = prefix + (++sequence);
      // Native allows 64 in flight. Bound extra entries for lost messages.
      if (requests.size >= 4096) requests.delete(requests.keys().next().value);
      requests.set(wireId, id);
      message.id = wireId;
      try { return post(JSON.stringify(message)); }
      catch (error) { requests.delete(wireId); throw error; }
    }
    return post(json);
  };

  function receive(json, message) {
    if (arguments.length < 2) {
      try { message = JSON.parse(json); } catch (_) { return handler(json); }
    } else if (message === undefined) return handler(json);
    if (message) {
      if (message.kind === 'reply' || message.kind === 'error') {
        const original = requests.get(message.id);
        if (original === undefined) return;
        requests.delete(message.id);
        message.id = original;
      }
      switch (message.kind) {
        case 'ready': message = { type: 'runtime.ready', payload: message.payload }; break;
        case 'event': message = { type: message.name, payload: message.payload }; break;
        case 'state': {
          const key = String(message.key).toLowerCase();
          if (message.sessionScoped === true) sessionKeys.add(key);
          else sessionKeys.delete(key);
          message = { type: 'data.state', payload: {
            mod: message.mod, key: message.key, value: message.value } };
          break;
        }
        case 'sessionReset':
          if (!sessionKeys.size) return;
          message = { type: 'data.reset', payload: { keys: Array.from(sessionKeys) } };
          sessionKeys.clear();
          break;
        case 'reply':
          message = message.payload && message.payload.__osfuiV1Reply === true
            ? { type: message.payload.type, payload: message.payload.payload, requestId: message.id }
            : { type: 'ui.result', payload: message.payload, requestId: message.id };
          break;
        case 'error': message = { type: 'ui.error', payload: message.payload, requestId: message.id }; break;
        default: return handler[acceptsEnvelope] ? handler(json, message) : handler(json);
      }
    }
    if (handler[acceptsEnvelope]) handler(undefined, message);
    else handler(JSON.stringify(message));
  }
  receive[acceptsEnvelope] = true;

  Object.defineProperty(bridge, 'onMessage', {
    configurable: true,
    get: () => handler,
    set: fn => {
      handler = fn;
      receiver.set(typeof fn === 'function' ? receive : fn);
      // Original helpers wait for runtime.ready without initiating a greeting.
      if (typeof fn === 'function') hello();
    },
  });
  if (typeof handler === 'function') bridge.onMessage = handler;
})();
