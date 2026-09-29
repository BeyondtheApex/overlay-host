import { pathToFileURL } from 'node:url';
import { join } from 'node:path';

export async function activate(overlay: any) {
  const existing = await overlay.host.call('overlay.workspace.list');
  if (!existing || existing.length === 0) {
    const created = await overlay.host.call('overlay.workspace.create', { name: 'Default' });
    await overlay.host.call('overlay.tab.create', { workspace: created.workspace, url: 'about:blank', width: 948, height: 672, title: 'New Tab' });
  }
  const size = { width: 1200, height: 760 };
  const output = await overlay.host.call('overlay.window.create', {
    title: 'Overlay Manager', x: 140, y: 100, ...size,
  });
  const url = pathToFileURL(join(process.cwd(), 'index.html')).href + `?window=${output.window}`;
  const page = await overlay.host.call('overlay.page.create', {
    url, ...size, x: 0, y: 0, z: 200, scaleX: size.width, scaleY: size.height,
  });
  await overlay.host.call('overlay.page.attach', {
    page: page.page, output: output.output, x: 0, y: 0,
    width: size.width, height: size.height, z: 200, order: -1, interactive: true,
  });
}
