import { startWebpageToolbars } from './webpage_toolbars.mjs';
// Result contracts are declared by this plugin alongside its input contracts.
const commandResults = {
  "panel": {
    "type": "object",
    "properties": {
      "panel": {
        "type": "string",
        "description": "Selected workspace manager panel.",
        "enum": [
          "browser",
          "runtime",
          "scene",
          "plugins",
          "shortcuts",
          "settings",
          "history",
          "downloads",
          "archive"
        ]
      }
    },
    "required": [
      "panel"
    ],
    "additionalProperties": false
  },
  "opened": {
    "type": "object",
    "properties": {
      "window": {
        "type": "integer",
        "description": "Native manager window ID.",
        "minimum": 0
      },
      "panel": {
        "type": "string",
        "description": "Selected workspace manager panel.",
        "enum": [
          "browser",
          "runtime",
          "scene",
          "plugins",
          "shortcuts",
          "settings",
          "history",
          "downloads",
          "archive"
        ]
      }
    },
    "required": [
      "window",
      "panel"
    ],
    "additionalProperties": false
  }
};

export async function activate(overlay: any) {
  startWebpageToolbars(overlay);
  const existing = await overlay.host.call('overlay.workspace.list');
  if (!existing || existing.length === 0) {
    const created = await overlay.host.call('overlay.workspace.create', { name: 'Default' });
    await overlay.host.call('overlay.tab.create', { workspace: created.workspace, url: 'about:blank', width: 948, height: 672, title: 'New Tab' });
  }
  const size = { width: 1200, height: 760 };
  const createWindow = () => overlay.host.call('overlay.window.create', {
    title: 'Overlay Manager', x: 140, y: 100, ...size,
  });
  const createPage = (window: number) => overlay.host.call('overlay.page.create', {
    url: `ovl-plugin://workspace-manager/index.html?window=${window}`,
    ...size, x: 0, y: 0, z: 200, scaleX: size.width, scaleY: size.height,
  });
  const attach = (page: number, output: number) => overlay.host.call('overlay.page.attach', {
    page, output, x: 0, y: 0,
    width: size.width, height: size.height, z: 200, order: -1, interactive: true,
  });
  let output = await createWindow();
  let page = await createPage(output.window);
  await attach(page.page, output.output);
  let panel = 'browser';
  const panels = new Set(['browser', 'runtime', 'scene', 'plugins', 'shortcuts', 'settings', 'history', 'downloads', 'archive']);
  const setPanel = async (value: string) => {
    if (!panels.has(value)) throw new Error('unknown manager panel');
    panel = value;
    await overlay.host.call('overlay.page.event', {page: page.page, method: 'host.manager.changed', payload: {panel}});
    return {panel};
  };
  overlay.commands.register('overlay.manager.panel.get', 'Get the selected manager panel', () => ({panel}),
    {outputSchema:commandResults.panel,inputSchema:{type:'object',additionalProperties:false}});
  overlay.commands.register('overlay.manager.panel.set', 'Select the manager panel', (args: any) => setPanel(args.panel),
    {outputSchema:commandResults.panel,inputSchema:{type:'object',required:['panel'],properties:{panel:{description:"Manager panel ID from the supported panel enum.",type:'string',enum:[...panels]}},additionalProperties:false}});
  overlay.commands.register('overlay.manager.open', 'Open or restore the manager window', async (args: any) => {
    if (args?.panel) await setPanel(args.panel);
    const windows = await overlay.host.call('overlay.window.list');
    if (!windows.some((item: any) => item.window === output.window)) {
      output = await createWindow();
      page = await createPage(output.window);
      await attach(page.page, output.output);
    } else {
      try { await overlay.host.call('overlay.page.scene', {page: page.page}); }
      catch { page = await createPage(output.window); await attach(page.page, output.output); }
    }
    await overlay.host.call('overlay.window.show', {window: output.window});
    return {window: output.window, panel};
  }, {outputSchema:commandResults.opened,inputSchema:{type:'object',properties:{panel:{description:"Manager panel ID from the supported panel enum.",type:'string',enum:[...panels]}},additionalProperties:false}});
}
