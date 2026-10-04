let state = {page: 0, tabs: [], activeTab: '', autoScroll: true};
const tabsElement = document.querySelector('.tabs');
const tabElements = new Map();
const call = (command, args = {}) => window.overlayHostBridge?.request(command, args).catch(error => {
  document.querySelector('#error').textContent = error.message || String(error);
});
function render(next) {
  state = {...state, ...(next || {})};
  const remaining = new Set((state.tabs || []).map(tab => tab.id));
  for (const [id, element] of tabElements) {
    if (!remaining.has(id)) { element.remove(); tabElements.delete(id); }
  }
  for (const [index, tab] of (state.tabs || []).entries()) {
    let element = tabElements.get(tab.id);
    if (!element) {
      element = document.createElement('div');
      element.className = 'tab';
      element.dataset.tabId = tab.id;
      const select = document.createElement('button');
      select.className = 'tab-select';
      const close = document.createElement('button');
      close.className = 'tab-close';
      close.textContent = '×';
      element.append(select, close);
      tabElements.set(tab.id, element);
    }
    const [button, close] = element.children;
    button.textContent = tab.title || tab.id;
    button.title = tab.title || tab.id;
    button.setAttribute('aria-current', String(tab.id === state.activeTab));
    element.classList.toggle('active', tab.id === state.activeTab);
    close.title = `关闭 ${tab.title || tab.id}`;
    close.setAttribute('aria-label', close.title);
    // Keep existing nodes and focus during frequent streamed content updates.
    if (tabsElement.children[index] !== element) tabsElement.insertBefore(element, tabsElement.children[index] || null);
  }
  document.querySelector('[data-action="resume"]').classList.toggle('active', state.autoScroll !== false);
  document.querySelector('[data-action="resume"]').textContent = state.autoScroll ? 'Ⅱ' : '▶';
}
tabsElement.addEventListener('click', event => {
  const button = event.target.closest('button');
  const tab = button?.closest('.tab');
  if (!tab) return;
  const closing = button.classList.contains('tab-close');
  if (closing) {
    const next = tab.nextElementSibling || tab.previousElementSibling;
    (next?.querySelector('.tab-select') || document.querySelector('[data-action="home"]')).focus();
  }
  void call(closing ? 'markdown-container.tab.close' : 'markdown-container.tab.select', {tabId: tab.dataset.tabId});
});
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
