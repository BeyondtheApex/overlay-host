// A disposable package for real-host scene and popup tests; never distributed.
import {mkdir, writeFile} from 'node:fs/promises';
import {join} from 'node:path';

export const fixtureId = 'runtime-page-fixture';
export const fixtureUrl = `ovl-plugin://${fixtureId}/fixture.html`;

export async function installPageFixture(command, root) {
  const source = join(root, fixtureId);
  await mkdir(source, {recursive: true});
  await writeFile(join(source, 'plugin.json'), JSON.stringify({
    id: fixtureId, version: '1', kind: 'script', entry: 'plugin.mjs',
  }));
  await writeFile(join(source, 'fixture.html'), `<!doctype html><html><head>
    <meta charset="utf-8"><title>Scene regression fixture</title><style>
    html,body{width:100%;height:100%;margin:0}body{display:grid;place-items:center;background:#263746;color:white;font:24px sans-serif}
    select{font:20px sans-serif}</style></head><body data-ovl-input="passthrough">
    <main>Scene regression fixture <select data-ovl-input="capture"><option>One</option><option>Two</option><option>Three</option></select></main>
    </body></html>`);
  await writeFile(join(source, 'plugin.mjs'), `export async function activate(overlay) {
    const call = (name, args = {}) => overlay.host.call(name, args);
    const output = (await call('overlay.scene.outputs.list')).find(item => item.kind === 'desktop.overlay');
    const {page, view} = await call('overlay.page.create', {url: ${JSON.stringify(fixtureUrl)}, width: 1280, height: 720});
    await call('overlay.page.attach', {page, output: output.id, x: (output.width - 1280) / 2, y: (output.height - 720) / 2, width: 1280, height: 720, interactive: true});
    await call('overlay.view.state.bind', {view, key: 'main'});
  }`);
  // A test may reach its first command before bundled startup finishes.
  for (let attempt = 0; ; ++attempt) {
    try {
      await command('overlay.package.link', {id: fixtureId, version: '1', kind: 'script', source, enable: true});
      return;
    } catch (error) {
      if (attempt >= 199 || !error.message.includes('plugin lifecycle transaction is busy')) throw error;
      await new Promise(resolve => setTimeout(resolve, 50));
    }
  }
}
