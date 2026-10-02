let state = {page: 0, tabs: [], activeTab: '', autoScroll: true};
const tabsElement = document.querySelector('.tabs');
const call = (command, args = {}) => window.overlayHostBridge?.request(command, args).catch(error => {
  document.querySelector('#error').textContent = error.message || String(error);
});
function render(next) {
  state = {...state, ...(next || {})};
  tabsElement.replaceChildren();
  for (const tab of state.tabs || []) {
    const button = document.createElement('button');
    button.textContent = tab.title || tab.id;
    button.title = tab.title || tab.id;
    button.className = tab.id === state.activeTab ? 'active' : '';
    button.addEventListener('click', () => call('markdown-container.tab.select', {tabId: tab.id}));
    tabsElement.append(button);
  }
  document.querySelector('[data-action="resume"]').classList.toggle('active', state.autoScroll !== false);
  document.querySelector('[data-action="resume"]').textContent = state.autoScroll ? 'Ⅱ' : '▶';
}
window.overlayHostBridge?.subscribe(event => {
  if (event.method === 'markdown-container.toolbar.update') render(event.payload);
});
document.querySelector('[data-action="back"]').addEventListener('click', () => call('overlay.page.back', {page: state.page}));
document.querySelector('[data-action="forward"]').addEventListener('click', () => call('overlay.page.forward', {page: state.page}));
document.querySelector('[data-action="reload"]').addEventListener('click', () => call('overlay.page.reload', {page: state.page}));
document.querySelector('[data-action="home"]').addEventListener('click', () => call('markdown-container.home'));
document.querySelector('[data-action="resume"]').addEventListener('click', () => call(state.autoScroll ? 'markdown-container.autoscroll' : 'markdown-container.resume', {autoScroll: false}));
document.querySelector('[data-action="hide"]').addEventListener('click', () => call('markdown-container.hide'));
void call('markdown-container.ready', {toolbar: true});
