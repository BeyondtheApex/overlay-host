import {geometry} from './geometry.mjs';

export async function activate(overlay) {
  const call = (name, args = {}) => overlay.host.call(name, args);
  let page = 0, view = 0, target = 0;
  let outputSize = '', lastError = '', work = Promise.resolve();

  const serial = fn => {
    const result = work.then(fn);
    work = result.catch(error => { lastError = String(error.message || error); });
    return result;
  };
  const reset = () => {
    page = view = target = 0;
    outputSize = '';
  };
  const close = async (inventory) => {
    if (page) {
      inventory ??= await call('overlay.runtime.inventory');
      // Closing a native Output may already have destroyed the attached Page.
      if (inventory.pages.some(item => item.id === page))
        await call('overlay.page.destroy', {page});
    }
    reset();
    return true;
  };
  const reconcile = async () => {
    if (!page) return null;
    const inventory = await call('overlay.runtime.inventory');
    if (!inventory.pages.some(item => item.id === page)) reset();
    else if (!inventory.views.some(item => item.id === target)) await close(inventory);
    return inventory;
  };
  const snapshot = async () => {
    const inventory = await reconcile();
    if (!target) return null;
    const scene = await call('overlay.scene.query');
    const targetView = scene.views.find(item => item.id === target);
    if (!targetView) { await close(); return null; }
    // Hiding/unbinding the target also hides its auxiliary View. Keep the
    // editing session so showing the target again restores its controls.
    if (!targetView.output) return null;
    const g = geometry(scene, target);
    const size = JSON.stringify([
      g.output.id, g.output.width, g.output.height,
      g.camera.id, g.camera.orthographicHeight, g.camera.aspectRatio,
    ]);
    if (size !== outputSize) {
      await call('overlay.page.attach', {
        page, output: g.output.id, x: 0, y: 0,
        width: g.output.width, height: g.output.height, z: 1, order: 2147483646,
      });
      // Pixel-sized UI remains aligned when camera units differ from pixels.
      await call('overlay.scene.node.update', {
        id: (await call('overlay.page.scene', {page})).node,
        position: [0, 0, 1],
        scale: [g.camera.orthographicHeight * g.camera.aspectRatio, g.camera.orthographicHeight, 1],
        order: 2147483646,
      });
      await call('overlay.scene.view.overlay', {view, parent: target});
      outputSize = size;
    }
    const item = inventory.views.find(item => item.id === target);
    const status = await call('overlay.page.status', {page: item.page});
    return {
      target, page: item.page, geometry: g, opacity: targetView.opacity,
      zoomLevel: status.zoomLevel, canSetOpacity: item.canSetOpacity,
    };
  };

  overlay.commands.register('view-editor.open', '编辑指定或当前焦点 View', args => {
    // Keyboard dispatch must not wait for CEF page initialization.
    void serial(async () => {
      await reconcile();
      const id = args.view || (await call('overlay.focus.get'))?.view;
      const inventory = await call('overlay.runtime.inventory');
      const item = inventory.views.find(item => item.id === id);
      if (!item?.canTransform || !item.bound) throw Error('当前 View 不支持编辑位置');
      const g = geometry(await call('overlay.scene.query'), id);
      if (g.camera.projection !== 'orthographic')
        throw Error('二维编辑遮罩目前需要正交相机；完整三维变换可通过 overlay.view.transform 设置');
      if (target !== id) await close(inventory);
      if (!page) {
        const created = await call('overlay.page.create', {
          url: 'ovl-plugin://view-editor/index.html',
          width: g.output.width, height: g.output.height, topmost: true,
        });
        page = created.page;
        view = created.view;
      }
      target = id;
      lastError = '';
      await snapshot();
    }).catch(() => {});
    return true;
  });
  overlay.commands.register('view-editor.close', '关闭 View 编辑遮罩', () => serial(() => close()));
  overlay.commands.register('view-editor.status', '查询 View 编辑器状态', () => serial(async () => {
    await reconcile();
    return {page, view, target, error: lastError};
  }));
  overlay.commands.register('view-editor.snapshot', '读取编辑目标和投影', () => serial(snapshot));
  overlay.commands.register('view-editor.apply', '提交一次编辑并保持遮罩打开', args => serial(async () => {
    if (!target || args.view !== target) throw Error('编辑目标已更换');
    const before = await snapshot();
    if (!before) throw Error('编辑目标已关闭或隐藏');
    if (args.matrix) {
      if (!Array.isArray(args.expected) || args.expected.length !== 16 ||
          args.expected.some((value, i) => !Number.isFinite(value) || Math.abs(value - before.geometry.matrix[i]) > 1e-4))
        throw Error('View 已被其他操作改变，请重新拖动');
      await call('overlay.view.transform', {view: target, matrix: args.matrix});
    }
    if (args.opacity !== undefined) await call('overlay.view.update', {view: target, opacity: args.opacity});
    if (args.zoomLevel !== undefined) await call('overlay.page.zoom.set', {page: before.page, level: args.zoomLevel});
    return snapshot();
  }));
  await call('overlay.hotkey.default.register', {
    id: 'view-editor.open', name: '编辑当前 View', key: 82, modifiers: 3,
    context: 'focus', mode: 'press', steps: [{command: 'view-editor.open'}],
  });
}
