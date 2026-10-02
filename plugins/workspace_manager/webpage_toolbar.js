const bridge = window.overlayHostBridge;
const tab = Number(new URLSearchParams(location.search).get('tab'));
const address = document.querySelector('#address');
const error = document.querySelector('#error');
let state = {}, errorTimer;
function render(next) {
  state = {...state, ...next};
  if (document.activeElement !== address) address.value = state.url || '';
  document.querySelector('[data-action="home"]').title = `主页：${state.homeUrl || ''}`;
}
function report(reason) {
  error.textContent = reason.message || String(reason);
  clearTimeout(errorTimer); errorTimer = setTimeout(() => { error.textContent = ''; }, 4000);
}
async function action(name, url) {
  error.textContent = '';
  address.blur();
  try { await bridge.request('webpage-toolbar.action', {tab, action: name, url}); }
  catch (reason) { report(reason); }
}
bridge.subscribe(event => { if (event.method === 'webpage-toolbar.update') render(event.payload); });
document.querySelector('form').addEventListener('submit', event => {
  event.preventDefault();
  const url = address.value.trim();
  if (url) void action('navigate', url);
});
for (const button of document.querySelectorAll('[data-action]'))
  button.addEventListener('click', () => void action(button.dataset.action));
address.addEventListener('focus', () => address.select());
address.addEventListener('keydown', event => {
  if (event.key === 'Enter' && !event.isComposing) {
    event.preventDefault();
    const url = address.value.trim();
    if (url) void action('navigate', url);
  }
  if (event.key === 'Escape') { event.preventDefault(); address.value = state.url || ''; address.blur(); }
});
bridge.request('webpage-toolbar.ready', {tab}).then(render).catch(report);
