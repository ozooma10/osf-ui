// Injected automatically for Prisma UI compatibility views (Data/PrismaUI/views/*).
(() => {
  const bridge = window.osfui;
  if (!bridge || typeof bridge.postMessage !== "function") return;
  if (!window.oskui) window.oskui = bridge;

  const acceptsEnvelope = Symbol.for("osfui.acceptsParsedEnvelope");
  const w3cToSkyrim = [
    0x1000, // 0: A
    0x2000, // 1: B
    0x4000, // 2: X
    0x8000, // 3: Y
    0x0100, // 4: LB
    0x0200, // 5: RB
    0x0009, // 6: LT
    0x000A, // 7: RT
    0x0020, // 8: Back
    0x0010, // 9: Start
    0x0040, // 10: LS
    0x0080, // 11: RS
    0x0001, // 12: DPad Up
    0x0002, // 13: DPad Down
    0x0004, // 14: DPad Left
    0x0008, // 15: DPad Right
  ];

  const prismaUi = (window.prismaUi && typeof window.prismaUi === "object")
    ? window.prismaUi
    : (window.prismaUi = {});

  if (!prismaUi.controls) {
    const controls = new EventTarget();
    controls.map = undefined;
    controls.refresh = function () {
      post({ kind: "prisma.refreshControls" });
    };
    controls.getEventIdByButtonIndex = function (w3cButtonIndex, contextName = "Gameplay") {
      const code = w3cToSkyrim[w3cButtonIndex];
      if (code == null) {
        throw new Error("code was undefined for w3cButtonIndex " + w3cButtonIndex);
      }
      if (!controls.map) {
        throw new Error("controls.map was not set.");
      }
      const context = Array.isArray(controls.map.contexts)
        ? controls.map.contexts.find((c) => c && c.name === contextName)
        : null;
      if (!context) {
        throw new Error("context " + contextName + " not found.");
      }
      const gamepad = context.devices && Array.isArray(context.devices.gamepad)
        ? context.devices.gamepad
        : [];
      const mapping = gamepad.find((m) => m && m.inputKey === code);
      return mapping ? mapping.eventID : null;
    };
    prismaUi.controls = controls;
  }

  function post(msg) {
    bridge.postMessage(JSON.stringify(msg));
  }

  function bindJsListener(name) {
    if (!name || typeof name !== "string") return;
    window[name] = function (arg) {
      let str = "";
      if (arg !== undefined && arg !== null) {
        str = typeof arg === "string" ? arg : String(arg);
      }
      post({ kind: "prisma.call", name: name, arg: str });
    };
  }

  function invokeScript(id, script) {
    let result = "";
    try {
      const value = (0, eval)(script);
      if (value === undefined) result = "undefined";
      else if (value === null) result = "null";
      else result = String(value);
    } catch (err) {
      console.error("[PrismaUI] Invoke error:", err);
      result = "";
    }
    if (id) {
      post({ kind: "prisma.invokeResult", id: id, result: result });
    }
  }

  function interopCall(name, arg) {
    if (!name || typeof name !== "string") return;
    const fn = window[name];
    if (typeof fn !== "function") {
      console.warn("[PrismaUI] InteropCall: global function not found:", name);
      return;
    }
    try {
      fn(arg);
    } catch (err) {
      console.error("[PrismaUI] InteropCall '" + name + "' threw:", err);
    }
  }

  let userHandler = typeof bridge.onMessage === "function" ? bridge.onMessage : null;

  function receive(json, parsed) {
    let msg = parsed;
    if (msg === undefined && typeof json === "string") {
      try { msg = JSON.parse(json); } catch (_) { msg = null; }
    }
    if (msg && typeof msg.kind === "string" && msg.kind.startsWith("prisma.")) {
      switch (msg.kind) {
        case "prisma.bind":
          bindJsListener(msg.name);
          return;
        case "prisma.invoke":
          invokeScript(msg.id || "", msg.script || "");
          return;
        case "prisma.interop":
          interopCall(msg.name || "", msg.arg || "");
          return;
        case "prisma.controlMap":
          prismaUi.controls.map = msg.map;
          prismaUi.controls.dispatchEvent(new CustomEvent("refreshcomplete", { detail: msg.map }));
          return;
        case "prisma.gamepad":
          prismaUi.controls.dispatchEvent(new CustomEvent(
            msg.down ? "gamepadbuttondown" : "gamepadbuttonup",
            {
              detail: {
                w3cButtonIndex: msg.w3cButtonIndex,
                skyrimIdCode: msg.skyrimIdCode,
                action: msg.action || "",
              },
            }));
          return;
        default:
          return;
      }
    }
    if (typeof userHandler === "function") {
      if (userHandler[acceptsEnvelope]) userHandler(json, msg);
      else userHandler(json);
    }
  }
  receive[acceptsEnvelope] = true;

  const desc = Object.getOwnPropertyDescriptor(bridge, "onMessage");
  const prevSetter = desc && desc.set;
  if (prevSetter) prevSetter(receive);
  else bridge.onMessage = receive;

  Object.defineProperty(bridge, "onMessage", {
    configurable: true,
    get: () => userHandler,
    set: (fn) => {
      userHandler = typeof fn === "function" ? fn : null;
      if (prevSetter) prevSetter(receive);
    },
  });

  post({ kind: "prisma.created" });

  let readySent = false;
  const sendReady = () => {
    if (readySent) return;
    readySent = true;
    post({ kind: "prisma.ready" });
  };
  if (document.readyState === "loading") {
    window.addEventListener("DOMContentLoaded", sendReady, { once: true });
  } else {
    queueMicrotask(sendReady);
  }
})();
