/** OSK UI 2.0 web-view contract for Skyrim SE / AE / GOG. */

import type {
  BridgeError,
  ErrorEnvelope,
  EventEnvelope,
  JsonObject,
  JsonPrimitive,
  JsonValue,
  OSFUIBridge,
  OSFUIState,
  OutboundEnvelope,
  PapyrusEndpointPayload,
  ReplyEnvelope,
  RequestEnvelope,
  RequestOptions,
  SendEnvelope,
  SessionResetEnvelope,
  StateEnvelope,
  ViewManifestV1,
} from "./osfui";

export type {
  BridgeError,
  ErrorEnvelope,
  EventEnvelope,
  JsonObject,
  JsonPrimitive,
  JsonValue,
  OutboundEnvelope,
  PapyrusEndpointPayload,
  ReplyEnvelope,
  RequestEnvelope,
  RequestOptions,
  SendEnvelope,
  SessionResetEnvelope,
  StateEnvelope,
  ViewManifestV1,
};

export type OSKUIState = OSFUIState;
export type OSKUIBridge = OSFUIBridge;

export interface SkyrimReadyEnvelope {
  kind: "ready";
  payload: {
    game: "Skyrim";
    plugin: "OSK UI";
    version: string;
    protocolVersion: 2;
    mod: string;
    view: string;
  };
}

declare global {
  interface Window {
    oskui?: OSKUIBridge;
    osfui?: OSFUIBridge;
  }
}

export {};
