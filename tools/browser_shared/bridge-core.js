// Shared OSF UI page bridge. Each host appends its transport file, which
// supplies the call arguments: (post(text), listen(receive(text))).
((post, listen) => {
  const bridge = window.osfui = window.osfui || {};
  const acceptsEnvelope = Symbol.for('osfui.acceptsParsedEnvelope');
  const pending = [];
  let handler = typeof bridge.onMessage === 'function' ? bridge.onMessage : null;
  Object.defineProperty(bridge, 'onMessage', {
    configurable: true,
    get: () => handler,
    set: fn => {
      handler = fn;
      if (typeof fn === 'function') pending.splice(0).forEach(json => fn(json));
    },
  });
  bridge.postMessage = json => post(String(json));
  listen(json => {
    // This callback runs after the previous JS task and its microtasks.
    // Acknowledge on the same ordered channel as page commands. The reset
    // itself is synchronous, so its subscribers can immediately send fresh work.
    if (typeof json === 'string' && json.startsWith('__osfui.session:')) {
      post(json);
      json = '{"kind":"sessionReset"}';
      if (typeof handler !== 'function') {
        // The SDK has no cache yet. Do not replay retired state when it attaches.
        for (let i = pending.length - 1; i >= 0; --i) {
          try {
            const old = JSON.parse(pending[i]);
            if (old?.kind === 'event' || (old?.kind === 'state' && old.sessionScoped)) pending.splice(i, 1);
          } catch (_) {}
        }
        return;
      }
    }
    let m;
    try {
      m = JSON.parse(json);
      const visibility = m?.kind === 'event' && m.name === 'ui.visibility';
      if (visibility && typeof m.payload?.visible === 'boolean') bridge.performance?.setVisible(m.payload.visible);
      if (m?.kind === 'event' && m.name === 'osfui.debug.performance') {
        bridge.performance?.toggle();
        return;
      }
      if (visibility && m.payload?.visible === false) {
        const el = document.activeElement;
        if (el && el !== document.body && typeof el.blur === 'function') el.blur();
      }
    } catch (_) {}
    if (typeof handler === 'function') {
      if (handler[acceptsEnvelope]) handler(json, m);
      else handler(json);
    }
    // Bounded until the SDK attaches; the earliest (startup) messages are kept.
    else if (pending.length < 64) pending.push(json);
  });
})
