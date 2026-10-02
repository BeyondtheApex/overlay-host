const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const {test} = require('node:test');

const source = fs.readFileSync(path.join(__dirname, '../src/host/cef_runtime.cpp'), 'utf8');
const bridge = source.match(/static constexpr char kBridgeScript\[\] = R"JS\(([\s\S]*?)\)JS";/);
assert(bridge, 'CEF DOM bridge script was not found');

test('scroll snapshots keep declared hit regions without expanding captured descendants', () => {
  const frames = [];
  const listeners = {};
  const queued = [];
  let geometryReads = 0;
  class Element {
    constructor(attributes = {}, children = []) {
      this.nodeType = 1;
      this.attributes = attributes;
      this.children = children;
      for (const child of children) child.parentElement = this;
    }
    getAttribute(name) { return this.attributes[name] || null; }
    getBoundingClientRect() {
      geometryReads++;
      return {left: 0, top: 0, width: 1200, height: 760};
    }
    querySelectorAll(selector) {
      const found = [];
      const visit = (node, captureChildren) => {
        for (const child of node.children || []) {
          const declared = child.getAttribute('data-ovl-input');
          if (selector === '*' ||
              declared || child.getAttribute('data-window-action') || captureChildren)
            found.push(child);
          visit(child, captureChildren || declared === 'capture-children');
        }
      };
      visit(this, false);
      return found;
    }
    attachShadow() { return null; }
  }
  const buttons = Array.from({length: 300}, () => new Element());
  const capture = new Element({'data-ovl-input': 'capture'}, buttons);
  const passthrough = new Element({'data-ovl-input': 'passthrough'});
  const drag = new Element({'data-window-action': 'move'});
  const captureChildren = new Element({'data-ovl-input': 'capture-children'}, [new Element()]);
  const root = new Element({}, [passthrough, drag, capture, captureChildren]);
  const document = {
    documentElement: root, readyState: 'complete',
    querySelectorAll: selector => root.querySelectorAll(selector),
    addEventListener() {},
  };
  class MutationObserver {
    constructor(callback) { this.callback = callback; }
    observe() {}
  }
  const window = {
    innerWidth: 1200, innerHeight: 760, devicePixelRatio: 1,
    overlay: {input: {__syncRegions: value => frames.push(JSON.parse(value))}, host: {__hostCall() {}}},
    requestAnimationFrame: callback => queued.push(callback),
    addEventListener: (name, callback) => { listeners[name] = callback; },
  };
  const context = {window, document, Element, MutationObserver,
    getComputedStyle: () => ({pointerEvents: 'auto'}), setTimeout: () => {},
    requestAnimationFrame: callback => queued.push(callback)};
  vm.runInNewContext(bridge[1], context);
  queued.shift()();
  assert.equal(frames[0].regions.length, 5);
  assert.equal(geometryReads, 5);
  listeners.scroll();
  queued.shift()();
  assert.equal(frames[1].regions.length, 5);
  assert.equal(geometryReads, 10);
  assert.deepEqual(frames[1].regions.map(region => region.mode),
    ['passthrough', 'inherit', 'capture', 'capture', 'capture']);
  assert.equal(frames[1].regions[1].windowAction, 'move');
});
