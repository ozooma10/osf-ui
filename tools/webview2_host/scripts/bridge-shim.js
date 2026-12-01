// WebView2 transport: the call arguments for tools/browser_shared/bridge-core.js.
(json => chrome.webview.postMessage(json), receive => {
  if (!window.chrome || !chrome.webview) return;
  chrome.webview.addEventListener('message', event =>
    receive(typeof event.data === 'string' ? event.data : JSON.stringify(event.data)));
});
