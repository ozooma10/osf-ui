ScriptName OSKUI Hidden

; OSK UI (Open Skyrim UI) Papyrus bridge.
; Mirrors OSF UI 2.0 semantics using JSON strings (Skyrim Papyrus has no Var[] type).
;
; Registrations and reply tokens are session-scoped: they are cleared on game load,
; New Game, and return to the Main Menu. Re-register from OnInit() and OnPlayerLoadGame().
;
; Receiver callbacks on your quest/alias/script:
;   Function OnOSKUISend(string asName, string asPayloadJson, string asSourceViewId)
;   Function OnOSKUIRequest(string asName, string asPayloadJson, string asSourceViewId, string asReplyToken)
;
; Registration return codes:
;    1  registered for this session
;   -1  invalid receiver/script or VM unavailable
;   -2  invalid mod ID
;   -3  reserved or malformed endpoint name
;   -4  endpoint already owned by another script or kind
;   -5  registration table full

bool Function IsAvailable() Global Native
int Function GetVersion() Global Native
string Function GetVersionString() Global Native

bool Function Open(string asViewId) Global Native
bool Function Close(string asViewId) Global Native

; Register an instance receiver (pass the owning Form, e.g. self on a Quest, and its script name,
; or "" to deliver via SendEvent to all scripts attached to akReceiver).
int Function RegisterSend(Form akReceiver, string asScriptName, string asModId, string asName) Global Native
int Function RegisterSendStatic(string asScript, string asModId, string asName) Global Native

int Function RegisterRequest(Form akReceiver, string asScriptName, string asModId, string asName) Global Native
int Function RegisterRequestStatic(string asScript, string asModId, string asName) Global Native

; Settle a pending OnOSKUIRequest token exactly once.
bool Function ReplyJson(string asReplyToken, string asJson) Global Native
bool Function ReplyString(string asReplyToken, string asValue) Global Native
bool Function ReplyInt(string asReplyToken, int aiValue) Global Native
bool Function ReplyFloat(string asReplyToken, float afValue) Global Native
bool Function ReplyBool(string asReplyToken, bool abValue) Global Native
bool Function ReplyForm(string asReplyToken, Form akForm) Global Native
bool Function Reject(string asReplyToken, string asCode, string asMessage = "") Global Native

; Transient event sent to all open views of asModId (event name is lowercased).
bool Function EmitEventJson(string asModId, string asEvent, string asPayloadJson) Global Native
bool Function EmitEventString(string asModId, string asEvent, string asText) Global Native

; Session-scoped retained state replayed to fresh or reloaded views of asModId.
bool Function SetStateJson(string asModId, string asKey, string asValueJson) Global Native
bool Function SetStateString(string asModId, string asKey, string asValue) Global Native
bool Function SetStateInt(string asModId, string asKey, int aiValue) Global Native
bool Function SetStateFloat(string asModId, string asKey, float afValue) Global Native
bool Function SetStateBool(string asModId, string asKey, bool abValue) Global Native
