import {geometry, corners} from './geometry.mjs';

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
      "target": {
        "type": "integer",
        "description": "Edited View ID, zero if none.",
        "minimum": 0
      },
      "active": {
        "type": "boolean",
        "description": "Quick editing mode enabled."
      },
      "dragging": {
        "type": "boolean",
        "description": "Drag target is locked."
      },
      "error": {
        "type": "string",
        "description": "Latest asynchronous error, or empty."
      }
    },
    "required": [
      "page",
      "view",
      "target",
      "active",
      "dragging",
      "error"
    ],
    "additionalProperties": false
  },
  "snapshot": {
    "anyOf": [
      {
        "type": "object",
        "properties": {
          "target": {
            "type": "integer",
            "description": "Edited View ID.",
            "minimum": 0
          },
          "quick": {
            "type": "boolean",
            "description": "Quick editing mode enabled."
          },
          "page": {
            "type": "integer",
            "description": "Edited Page ID.",
            "minimum": 0
          },
          "geometry": {
            "type": "object",
            "properties": {
              "matrix": {
                "type": "array",
                "description": "Column-major 4 by 4 matrix.",
                "items": {
                  "type": "number"
                },
                "minItems": 16,
                "maxItems": 16
              },
              "output": {
                "type": "object",
                "properties": {
                  "id": {
                    "type": "integer",
                    "description": "Scene Output ID.",
                    "minimum": 0
                  },
                  "kind": {
                    "type": "string",
                    "description": "Output producer kind."
                  },
                  "camera": {
                    "type": "integer",
                    "description": "Bound Camera ID.",
                    "minimum": 0
                  },
                  "width": {
                    "type": "integer",
                    "description": "Output width in pixels.",
                    "minimum": 0
                  },
                  "height": {
                    "type": "integer",
                    "description": "Output height in pixels.",
                    "minimum": 0
                  },
                  "transparent": {
                    "type": "boolean",
                    "description": "Transparent output."
                  },
                  "clip": {
                    "type": "array",
                    "description": "Normalized clipping rectangle.",
                    "items": {
                      "type": "number"
                    },
                    "minItems": 4,
                    "maxItems": 4
                  }
                },
                "required": [
                  "id",
                  "kind",
                  "camera",
                  "width",
                  "height",
                  "transparent",
                  "clip"
                ],
                "additionalProperties": false
              },
              "camera": {
                "type": "object",
                "properties": {
                  "id": {
                    "type": "integer",
                    "description": "Camera ID.",
                    "minimum": 0
                  },
                  "node": {
                    "type": "integer",
                    "description": "Camera Node ID.",
                    "minimum": 0
                  },
                  "projection": {
                    "type": "string",
                    "description": "Projection kind.",
                    "enum": [
                      "orthographic",
                      "perspective"
                    ]
                  },
                  "verticalFovRadians": {
                    "type": "number",
                    "description": "Vertical field of view in radians."
                  },
                  "orthographicHeight": {
                    "type": "number",
                    "description": "Orthographic height in scene units."
                  },
                  "aspectRatio": {
                    "type": "number",
                    "description": "Camera width divided by height."
                  },
                  "nearPlane": {
                    "type": "number",
                    "description": "Near clipping plane."
                  },
                  "farPlane": {
                    "type": "number",
                    "description": "Far clipping plane."
                  },
                  "projectionMatrix": {
                    "type": "array",
                    "description": "Column-major 4 by 4 matrix.",
                    "items": {
                      "type": "number"
                    },
                    "minItems": 16,
                    "maxItems": 16
                  }
                },
                "required": [
                  "id",
                  "node",
                  "projection",
                  "verticalFovRadians",
                  "orthographicHeight",
                  "aspectRatio",
                  "nearPlane",
                  "farPlane",
                  "projectionMatrix"
                ],
                "additionalProperties": false
              },
              "parentProjection": {
                "type": "array",
                "description": "Column-major 4 by 4 matrix.",
                "items": {
                  "type": "number"
                },
                "minItems": 16,
                "maxItems": 16
              }
            },
            "required": [
              "matrix",
              "output",
              "camera",
              "parentProjection"
            ],
            "additionalProperties": false,
            "description": "Geometry needed to project the target and apply local edits."
          },
          "opacity": {
            "type": "number",
            "description": "View opacity, from zero to one."
          },
          "zoomLevel": {
            "type": "number",
            "description": "CEF zoom level."
          },
          "canSetOpacity": {
            "type": "boolean",
            "description": "Whether opacity is user-editable."
          }
        },
        "required": [
          "target",
          "quick",
          "page",
          "geometry",
          "opacity",
          "zoomLevel",
          "canSetOpacity"
        ],
        "additionalProperties": false
      },
      {
        "type": "null"
      }
    ],
    "description": "Current editor target, or null if absent or unbound."
  }
};

export async function activate(overlay) {
  const call = (name, args = {}) => overlay.host.call(name, args);
  let page = 0, view = 0, target = 0, quick = false, quickTimer = 0, epoch = 0, dragging = false;
  let outputSize = '', lastError = '', work = Promise.resolve(), ready = false, targetGeometry;

  const serial = fn => {
    const result = work.then(fn);
    work = result.catch(error => { lastError = String(error.message || error); });
    return result;
  };
  const reset = () => {
    page = view = target = 0;
    outputSize = '';
    dragging = false;
    ready = false;
    targetGeometry = null;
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
    else if (target && !inventory.views.some(item => item.id === target)) {
      if (quick) await clearTarget(); else await close(inventory);
    }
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
    targetGeometry = g;
    const size = JSON.stringify([
      target, g.output.id, g.output.width, g.output.height,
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
      target, quick, page: item.page, geometry: g, opacity: targetView.opacity,
      zoomLevel: status.zoomLevel, canSetOpacity: item.canSetOpacity,
    };
  };

  const stopQuick = () => {
    quick = false; ++epoch;
    clearTimeout(quickTimer); quickTimer = 0;
  };
  const publish = state => page && ready && call('overlay.page.event', {page, method: 'view-editor.update', payload: {state}});
  const clearTarget = async () => {
    target = 0; dragging = false; outputSize = ''; targetGeometry = null;
    if (page) {
      await call('overlay.scene.view.update', {id: view, visible: false, topmost: true});
      await call('overlay.scene.view.overlay', {view, parent: 0});
      await publish(null);
    }
  };
  const quickPoll = generation => {
    if (!quick || generation !== epoch) return;
    void serial(async () => {
      if (!quick || generation !== epoch || dragging) return;
      const pointer = await call('overlay.input.pointer', {exclude: view ? [view] : []});
      // Physical press protects the target before CEF's pointerdown arrives;
      // the explicit drag lock then covers release through the final commit.
      if (!quick || generation !== epoch || dragging || (pointer.leftDown && target)) return;
      const id = pointer.view || 0;
      if (id === target) return;
      // Half of each resize handle lies outside the target's projected quad.
      // Keep those controls reachable without expanding the whole hover area.
      if (targetGeometry && pointer.output === targetGeometry.output.id) {
        const points = corners(targetGeometry);
        if (points.some((a, i) => {
          const b = points[(i + 1) % 4], dx = b[0]-a[0], dy = b[1]-a[1];
          const t = Math.max(0, Math.min(1, ((pointer.x-a[0])*dx+(pointer.y-a[1])*dy)/(dx*dx+dy*dy)));
          return Math.hypot(pointer.x-a[0]-t*dx, pointer.y-a[1]-t*dy) <= 8;
        })) return;
      }
      if (!id || !await open(id)) await clearTarget();
    }).catch(() => {}).finally(() => {
      if (quick && generation === epoch) quickTimer = setTimeout(() => quickPoll(generation), 32);
    });
  };
  const open = async id => {
    await reconcile();
    const inventory = await call('overlay.runtime.inventory');
    const item = inventory.views.find(item => item.id === id);
    if (!item?.canTransform || !item.bound) return false;
    const g = geometry(await call('overlay.scene.query'), id);
    if (g.camera.projection !== 'orthographic') return false;
    if (!page) {
      const created = await call('overlay.page.create', {
        url: 'ovl-plugin://view-editor/index.html', width: g.output.width, height: g.output.height, topmost: true,
      });
      page = created.page; view = created.view;
    }
    target = id; dragging = false; lastError = '';
    const state = await snapshot();
    await call('overlay.scene.view.update', {id: view, visible: true, topmost: true});
    await publish(state);
    return true;
  };

  overlay.commands.register('view-editor.open', '编辑指定或当前焦点 View', args => {
    stopQuick();
    // Keyboard dispatch must not wait for CEF page initialization.
    void serial(async () => {
      await reconcile();
      const id = args.view || (await call('overlay.focus.get'))?.view;
      if (!await open(id)) throw Error('当前 View 不支持编辑位置');
    }).catch(() => {});
    return true;
  }, {outputSchema:commandResults.action,inputSchema:{type:'object',properties:{view:{description:"Live View ID to edit; omitted uses the current focused View.",type:'integer',minimum:1}},additionalProperties:false}});
  overlay.commands.register('view-editor.active', '按住 Ctrl 快速编辑鼠标下的 View', value => {
    if (Boolean(value) === quick) return quick;
    stopQuick();
    quick = Boolean(value);
    void serial(() => close()).catch(() => {});
    if (quick) quickPoll(epoch);
    return quick;
  }, {argumentType:'boolean',outputSchema:commandResults.action,inputSchema:{type:'boolean'}});
  overlay.commands.register('view-editor.close', '关闭 View 编辑遮罩', () => {
    stopQuick(); return serial(() => close());
  }, {outputSchema:commandResults.action,inputSchema:{type:'object',properties:{},additionalProperties:false}});
  overlay.commands.register('view-editor.drag', '锁定或释放拖动目标', args => serial(() => {
    if (args.view !== target) throw Error('编辑目标已更换');
    dragging = Boolean(args.active); return dragging;
  }), {outputSchema:commandResults.action,inputSchema:{type:'object',required:['view','active'],properties:{view:{description:"Live View ID to edit; omitted uses the current focused View.",type:'integer',minimum:1},active:{description:"Whether a View drag is currently active; false releases the locked drag target.",type:'boolean'}},additionalProperties:false}});
  overlay.commands.register('view-editor.status', '查询 View 编辑器状态', () => serial(async () => {
    await reconcile();
    return {page, view, target, active: quick, dragging, error: lastError};
  }), {outputSchema:commandResults.status,inputSchema:{type:'object',properties:{},additionalProperties:false}});
  overlay.commands.register('view-editor.snapshot', '读取编辑目标和投影', () => serial(snapshot),
    {outputSchema:commandResults.snapshot,inputSchema:{type:'object',properties:{},additionalProperties:false}});
  overlay.commands.register('view-editor.ready', '初始化编辑遮罩', () => serial(() => {
    ready = true; return snapshot();
  }), {userAction:false,toolVisible:false,outputSchema:commandResults.snapshot,inputSchema:{type:'object',properties:{},additionalProperties:false}});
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
  }), {outputSchema:commandResults.snapshot,inputSchema:{type:'object',required:['view'],dependencies:{matrix:['expected']},properties:{view:{description:"Live View ID to edit; omitted uses the current focused View.",type:'integer',minimum:1},matrix:{description:"Column-major 4×4 local transform (16 numbers); translation is at indices 12, 13 and 14.",type:'array',items:{type:'number'},minItems:16,maxItems:16},expected:{description:"Previously observed column-major 4×4 matrix (16 numbers), required when matrix is submitted to detect concurrent edits.",type:'array',items:{type:'number'},minItems:16,maxItems:16},opacity:{description:"View opacity from 0 (transparent) to 1 (opaque).",type:'number',minimum:0,maximum:1},zoomLevel:{description:"CEF zoom level to persist, from -10 to 10; zero is default.",type:'number',minimum:-10,maximum:10}},additionalProperties:false}});
  await call('overlay.hotkey.default.register', {
    id: 'view-editor.open', name: '编辑当前 View', key: 82, modifiers: 3,
    context: 'focus', mode: 'press', steps: [{command: 'view-editor.open'}],
  });
  await call('overlay.hotkey.default.register', {
    id: 'view-editor.quick', name: '按住 Ctrl 快速调整鼠标下的 View', key: 17, modifiers: 0,
    context: 'global', mode: 'hold',
    command: 'view-editor.active', down: true, up: false,
  });
}
