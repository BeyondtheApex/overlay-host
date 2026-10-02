// Desktop browser chrome belongs to the workspace plugin. Its scene child
// follows the tab; the host continues to own placement and browser history.
const HEIGHT = 44;
export function startWebpageToolbars(overlay) {
  const call = (command, args = {}) => overlay.host.call(command, args);
  const bars = new Map();
  let pending = Promise.resolve(), lastError = '';
  const serial = task => {
    const result = pending.then(task);
    pending = result.catch(error => { lastError = String(error?.message || error); });
    return result;
  };
  const state = bar => ({tab: bar.tab.id, url: bar.tab.url, homeUrl: bar.tab.homeUrl, title: bar.tab.title});
  const publish = bar => call('overlay.page.event', {
    page: bar.page, method: 'webpage-toolbar.update', payload: state(bar),
  });
  async function remove(bar) {
    await call('overlay.page.destroy', {page: bar.page});
    // This child is separate from the Page's managed placement node.
    if (bar.node) await call('overlay.scene.destroy', {id: bar.node}).catch(() => {});
    bars.delete(bar.tab.id);
  }
  async function reconcile() {
    const workspaces = await call('overlay.workspace.list');
    const tabs = workspaces.flatMap(w => w.tabs).filter(t => t.pinned && t.page && t.view && t.visible);
    for (const bar of bars.values()) {
      if (!tabs.some(t => t.id === bar.tab.id && t.view === bar.parent)) await remove(bar);
    }
    if (!tabs.length) return;
    const output = (await call('overlay.scene.outputs.list')).find(o => o.kind === 'desktop.overlay');
    if (!output) return;
    for (const tab of tabs) {
      const width = Math.max(1, Math.round(Math.hypot(...tab.transform.slice(0, 3))));
      const height = Math.max(1, Math.hypot(...tab.transform.slice(4, 7)));
      let bar = bars.get(tab.id);
      if (!bar) {
        const created = await call('overlay.page.create', {
          url: `ovl-plugin://workspace-manager/webpage_toolbar.html?tab=${tab.id}`, width, height: HEIGHT,
        });
        bar = {...created, tab, parent: tab.view, node: 0, width: 0, height: 0};
        bars.set(tab.id, bar);
        try {
          await call('overlay.page.attach', {page: bar.page, output: output.id,
            x: 0, y: 0, width, height: HEIGHT, z: 101, order: 2147483001, interactive: true});
          await call('overlay.scene.view.overlay', {view: bar.view, parent: tab.view});
          bar.node = (await call('overlay.scene.node.create', {parent: tab.node, name: 'webpage-toolbar'})).id;
          await call('overlay.scene.view.bind', {view: bar.view, node: bar.node, surface: bar.surface});
        } catch (error) { await remove(bar); throw error; }
      }
      if (bar.width !== width || bar.height !== height) {
        await call('overlay.page.resize', {page: bar.page, width, height: HEIGHT});
        await call('overlay.scene.node.update', {id: bar.node,
          position: [0, .5 + HEIGHT / height / 2, 0], scale: [1, HEIGHT / height, 1]});
        bar.width = width; bar.height = height;
      }
      const changed = bar.tab.url !== tab.url || bar.tab.homeUrl !== tab.homeUrl || bar.tab.title !== tab.title;
      bar.tab = tab;
      if (changed) await publish(bar);
    }
    lastError = '';
  }
  overlay.commands.register('webpage-toolbar.ready', 'Get desktop browser toolbar state', args => {
    const bar = bars.get(Number(args.tab));
    if (!bar) throw new Error('browser toolbar is no longer available');
    return state(bar);
  });
  overlay.commands.register('webpage-toolbar.action', 'Navigate a desktop browser tab or close its View', args => serial(async () => {
    const bar = bars.get(Number(args.tab));
    if (!bar) throw new Error('browser toolbar is no longer available');
    const tab = bar.tab.id;
    if (args.action === 'home' || args.action === 'navigate') {
      await call('overlay.tab.navigate', {tab, url: args.action === 'home' ? bar.tab.homeUrl : String(args.url || '')});
    } else if (args.action === 'close') {
      await call('overlay.tab.pin', {tab, pinned: false});
    } else if (['back', 'forward', 'reload'].includes(args.action)) {
      await call(`overlay.tab.${args.action}`, {tab});
    } else throw new Error('unknown browser toolbar action');
    await reconcile();
    return {tab};
  }));
  overlay.commands.register('webpage-toolbar.status', 'Inspect desktop browser toolbars', () => ({
    error: lastError, toolbars: [...bars.values()].map(b => ({...state(b), page: b.page, view: b.view, parent: b.parent})),
  }));
  // Workspace selection events do not cover pin/unpin, close, navigation or
  // externally changed placement. One serialized poll reconciles these cases.
  const tick = async () => {
    await serial(reconcile).catch(() => {});
    setTimeout(tick, 750);
  };
  void tick();
}
