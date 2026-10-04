import { pathToFileURL } from 'node:url';
import { join } from 'node:path';

// Result contracts are declared by this plugin alongside its input contracts.
const commandResults = {
  "action": {
    "type": "boolean",
    "description": "Boolean result of the requested action; inspect status for asynchronous errors."
  },
  "status": {
    "type": "object",
    "properties": {
      "page": {
        "type": "integer",
        "description": "page host identifier; zero means the resource has not been created.",
        "minimum": 0
      },
      "view": {
        "type": "integer",
        "description": "view host identifier; zero means the resource has not been created.",
        "minimum": 0
      },
      "active": {
        "type": "boolean",
        "description": "Whether a switching session is open."
      },
      "error": {
        "type": "string",
        "description": "Latest asynchronous failure, or empty."
      }
    },
    "required": [
      "page",
      "view",
      "active",
      "error"
    ],
    "additionalProperties": false
  }
};

export async function activate(overlay) {
  const call = (name, args) => overlay.host.call(name, args);
  const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
  let page = 0, view = 0, session, work = Promise.resolve(), lastError = '';
  const enqueue = task => {
    work = work.then(task).catch(error => {
      lastError = String(error?.message || error);
      console.error('view-switcher:', lastError);
    });
  };
  const send = (method, payload) => call('overlay.page.event', {page, method, payload});
  const update = state => send('view-switcher.update', {items: state.items, selected: state.selected});
  const next = () => {
    const state = session;
    if (!state) return false;
    enqueue(async () => {
      if (state.items.length) state.selected = (state.selected + 1) % state.items.length;
      if (session === state) await update(state);
    });
    return true;
  };

  const ensure = async () => {
    if (page) return;
    const outputs = await call('overlay.scene.outputs.list');
    const output = outputs.find(item => item.kind === 'desktop.overlay');
    if (!output) throw new Error('desktop output is unavailable');
    const width = Math.max(1, Math.min(950, output.width - 16)), height = 160;
    const created = await call('overlay.page.create', {
      url: pathToFileURL(join(process.cwd(), 'index.html')).href, width, height, topmost: true});
    page = created.page; view = created.view;
    try {
      await call('overlay.page.attach', {page, output: output.id, x: (output.width-width)/2,
        y: 8, width, height, order: 2147483647, interactive: false});
      await call('overlay.view.update', {view, visible: false, topmost: true, interactive: false});
      for (let attempt = 0; attempt < 100; ++attempt) {
        const status = await call('overlay.page.status', {page});
        if (status.browserCreated && !status.loading) return;
        await delay(20);
      }
      throw new Error('switcher page did not load');
    } catch (error) {
      await call('overlay.page.destroy', {page}); page = view = 0;
      throw error;
    }
  };
  const capture = async state => {
    const captured = new Map();
    const captureItem = async ({item, stamp}) => {
      if (session !== state) return;
      let request;
      try {
        ({request} = await call('overlay.view.frame.request', {view:item.view,maxWidth:320,maxHeight:180}));
        for (let attempt=0; attempt<60 && session===state; ++attempt) {
          const frame = await call('overlay.view.frame.poll', {request});
          if (frame.ready) {
            request = undefined;
            if (session===state) {
              await send('view-switcher.frame', {view:item.view,frame});
              captured.set(item.view, stamp);
            }
            break;
          }
          await delay(16);
        }
      } catch (error) {
        // A View may disappear while the switcher is visible.
        lastError = String(error?.message || error);
      } finally {
        if (request) await call('overlay.view.frame.cancel', {request}).catch(error => {
          lastError = String(error?.message || error);
        });
      }
    };
    // A document can paint or change after the first capture. Refresh only
    // changed producer frames while open; an unpainted View must not hold up
    // the other thumbnails. Closing the session cancels outstanding requests.
    while (session === state) {
      try {
        const scene = await call('overlay.scene.query');
        const views = new Map(scene.views.map(v => [v.id, v]));
        const surfaces = new Map(scene.surfaces.map(s => [s.id, s]));
        const pending = state.items.flatMap(item => {
          const surface = surfaces.get(views.get(item.view)?.surface);
          if (!surface?.generation) return [];
          const stamp = `${surface.id}:${surface.generation}`;
          return captured.get(item.view) === stamp ? [] : [{item, stamp}];
        });
        const selected = state.items[state.selected]?.view;
        pending.sort((a, b) => Number(b.item.view === selected) - Number(a.item.view === selected));
        // Keep large frame responses sequential on the plugin's stdio channel.
        for (const candidate of pending) await captureItem(candidate);
      } catch (error) {
        lastError = String(error?.message || error);
      }
      if (session === state) await delay(250);
    }
  };
  overlay.commands.register('view-switcher.active', 'Show or commit the Alt View switcher', value => {
    if (value) {
      if (session) return next();
      const state = {items:[],selected:0}; session = state;
      enqueue(async () => {
        await ensure();
        const inventory = await call('overlay.runtime.inventory');
        const focus = await call('overlay.focus.get');
        state.items = (inventory.views || []).filter(v => v.owner!=='view-switcher' && !v.automatic &&
          (v.canFocus || v.canHide || (v.category==='browser' && v.tab))).map(v => ({
            view:v.id,title:inventory.pages.find(p=>p.id===v.page)?.url || v.owner || v.category,
            hidden:!v.visible || !v.bound}));
        state.selected = Math.max(0,state.items.findIndex(v=>v.view===focus?.view));
        await update(state);
        if (session===state) {
          await call('overlay.view.update', {view,visible:true,topmost:true,interactive:false});
          void capture(state);
        }
      });
    } else {
      const state = session; session = undefined;
      if (!state) return false;
      enqueue(async () => {
        if (page) await call('overlay.view.update', {view,visible:false});
        if (state.items[state.selected]) await call('overlay.focus.set', {view:state.items[state.selected].view});
      });
    }
    return Boolean(value);
  }, {argumentType:'boolean',outputSchema:commandResults.action,inputSchema:{type:'boolean'}});
  overlay.commands.register('view-switcher.next', 'Select the next View', next,
    {outputSchema:commandResults.action,inputSchema:{type:'object',additionalProperties:false}});
  overlay.commands.register('view-switcher.status', 'Inspect switcher readiness and last error', () =>
    ({active:!!session,page,view,error:lastError}), {outputSchema:commandResults.status,inputSchema:{type:'object',additionalProperties:false}});
  // Register through the same owner-checked host API as every script plugin.
  await call('overlay.hotkey.default.register', {id:'view-switcher.alt',name:'Alt+S View switcher',
    key:83,modifiers:4,holdModifiers:4,context:'global',mode:'hold',
    command:'view-switcher.active',down:true,up:false});
  // Warm the document without delaying command responses or the CEF message loop.
  enqueue(ensure);
}
