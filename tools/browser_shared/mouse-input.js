// Chromium normally uses the side buttons to traverse history on release.
// Keep the mouse events available to each menu's own bindings.
window.addEventListener('mouseup', event => {
  if (event.button === 3 || event.button === 4) event.preventDefault();
}, true);
