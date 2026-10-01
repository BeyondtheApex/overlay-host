(function (global) {
  const h = React.createElement;
  const groupNames = {plugin: 'Plugin Views', independent: 'Independent Views', browser: 'Browser Views',
    settings: 'Settings windows', host: 'Host Views', unassigned: 'Unassigned Views'};
  const runtimeKind = {'native-plugin': 'Native plugin', 'script-plugin': 'Script plugin',
    'local-process': 'Local process service'};

  function PageRow({page, controller}) {
    return h('div', {className: 'resource-page'},
      h('div', {className: 'resource-info'},
        h('strong', null, `Page #${page.id}`),
        h('span', {className: 'resource-type'}, page.category === 'settings' ? 'Settings' :
          page.presentation?.background ? 'Background' : 'Web'),
        h('div', {className: 'resource-url', title: page.url}, page.url || '(loading)'),
        h('small', null, `${page.runtime} · ${page.viewIds.length} actual View${page.viewIds.length === 1 ? '' : 's'}`,
          page.presentation?.background ? ` · ${page.presentation.policy === 'hidden' ? 'automatic display disabled' :
            page.viewIds.length ? 'automatic View active' : 'waiting; no View created'}` :
            page.presentation?.policy === 'hidden' ? ' · View hidden by user' : '')),
      h('div', {className: 'resource-actions'},
        page.presentation?.background && h('button', {
          onClick: () => controller.updatePluginPage(page.id, {
            policy: page.presentation.policy === 'hidden' ? 'auto' : 'hidden'
          })}, page.presentation.policy === 'hidden' ? 'Enable automatic View' : 'Disable automatic View'),
        page.presentation?.background && h('label', null, 'Opacity ',
          h('input', {type: 'range', min: 0, max: 1, step: 0.05,
            value: page.presentation.opacity ?? 1,
            onChange: event => controller.updatePluginPage(page.id, {opacity: Number(event.target.value)})})),
        page.category === 'settings' && h('button', {
          onClick: () => controller.closePluginSettings(page.owner)}, 'Close settings'),
        page.canClose && h('button', {onClick: () => controller.closeIndependentPage(page.id)}, 'Close Page')));
  }

  function RuntimePage({controller}) {
    if (controller.panel !== 'runtime') return null;
    const {pages = [], runtimes = []} = controller.inventory;
    const pageById = new Map(pages.map(page => [page.id, page]));
    const listed = new Set(runtimes.flatMap(item => item.pages || []));
    const independent = pages.filter(page => page.category === 'independent');
    const unassigned = pages.filter(page => page.category === 'unassigned' ||
      ((page.category === 'plugin' || page.category === 'settings') && !listed.has(page.id)));
    return h('main', {'data-ovl-input': 'capture', className: 'page runtime-page-panel'},
      h('header', {className: 'page-heading'}, h('h1', null, 'Running services and resources'),
        h('p', null, 'Each runtime owner shows its non-tab Pages. Browser tabs remain in Browser.')),
      h('section', {className: 'resource-list'},
        runtimes.filter(item => item.state === 'running').map(item => {
          const owned = (item.pages || []).map(id => pageById.get(id)).filter(Boolean);
          const ownedViews = item.views || [];
          return h('article', {className: 'resource-owner', key: `${item.kind}:${item.id}`},
            h('div', {className: 'resource-owner-head'},
              h('div', null, h('h2', null, item.name || item.id),
                h('small', null, `${runtimeKind[item.kind]} · running · ${owned.length} Page${owned.length === 1 ? '' : 's'} · ${ownedViews.length} View${ownedViews.length === 1 ? '' : 's'}`),
                item.inputMethod && h('small', null, ' · Input capability registered')),
              h('div', {className: 'resource-actions'},
                item.settingsUrl && h('button', {onClick: () => controller.openPluginSettings(item.id)}, 'Settings'),
                item.stopCommand && h('button', {onClick: () => controller.stopRuntime(item)},
                  item.kind === 'local-process' ? 'Stop service' : 'Stop plugin'))),
            (item.registeredInputs || item.registeredCommands) && h('div', {className: 'resource-meta'},
              `${item.registeredInputs || 0} input · ${item.registeredCommands || 0} command registrations`),
            owned.map(page => h(PageRow, {page, controller, key: page.id})));
        }),
        runtimes.some(item => item.state !== 'running') && h('details', {className: 'resource-history'},
          h('summary', null, 'Stopped service records'),
          runtimes.filter(item => item.state !== 'running').map(item =>
            h('div', {key: `${item.kind}:${item.id}`, className: 'resource-stopped'},
              h('span', null, `${item.name || item.id} · stopped · no live Page`),
              item.startCommand && h('button', {onClick: () => controller.restartRuntime(item)}, 'Restart service')))),
        h('h2', {className: 'resource-group-title'}, 'Independent resources'),
        independent.length ? independent.map(page => h(PageRow, {page, controller, key: page.id})) :
          h('p', {className: 'resource-empty'}, 'No independent Pages.'),
        unassigned.length > 0 && h(React.Fragment, null,
          h('h2', {className: 'resource-group-title'}, 'Unassigned or orphaned Pages'),
          h('p', {className: 'resource-warning'}, 'These Pages need a reliable owner before they can be closed safely.'),
          unassigned.map(page => h(PageRow, {page, controller, key: page.id})))),
      controller.error && h('p', {className: 'error'}, controller.error));
  }

  function ViewRow({view, page, controller}) {
    const m = view.transform;
    const editable = view.canTransform && Array.isArray(m) && m.length === 16;
    const dimensions = editable ? [0, 4, 8].map(start => Math.hypot(m[start], m[start + 1], m[start + 2])) : [];
    const values = editable ? [m[12], m[13], m[14], ...dimensions] : [];
    const name = page?.category === 'browser' ? page.url || `Browser tab #${page.tab}` :
      view.owner || page?.owner || page?.url || 'Unknown owner';
    return h('article', {className: 'resource-view'},
      h('div', {className: 'resource-view-head'},
        h('div', null, h('strong', null, `${name} · View #${view.id}`),
          h('small', null, `${view.outputKind || 'No output'} · ${view.drawable ? 'drawable in output' : view.bound ? 'hidden' : 'unbound'} · ${view.automatic ? 'owner-managed' :
            view.canHide || view.canTransform || view.canSetOpacity ? 'editable' : 'managed by owner'}`)),
        h('div', {className: 'resource-actions'},
          view.canHide && h('button', {onClick: () => page?.category === 'plugin'
            ? controller.updatePluginPage(page.id, {policy: view.visible ? 'hidden' : 'shown'})
            : controller.updateView(view.id, {opacity: view.opacity, interactive: view.interactive, visible: !view.visible})},
            view.visible ? 'Hide View' : 'Show View'),
          view.canUnpin && h('button', {onClick: () => controller.pinTab(page.tab, false)}, 'Unpin from scene'),
          view.category === 'browser' && h('span', {className: 'resource-type'}, `Browser tab #${page?.tab || '?'}`))),
      h('div', {className: 'resource-meta'}, `Page ${view.page || 'none'} · Surface #${view.surface} · Node #${view.node}`),
      view.canSetOpacity && h('label', {className: 'resource-opacity'}, 'Opacity ',
        h('input', {type: 'range', min: 0, max: 1, step: 0.05, value: view.opacity,
          onChange: event => controller.updateResourceOpacity(view, Number(event.target.value))})),
      editable && h('details', {className: 'resource-placement'},
        h('summary', null, 'Position and size'),
        h('div', {className: 'resource-placement-fields'},
          ['X', 'Y', 'Z', 'W', 'H', 'D'].map((label, index) => h('label', {key: label}, label,
            h('input', {type: 'number', defaultValue: values[index].toFixed(1)})))),
        h('button', {onClick: event => {
          const fields = event.currentTarget.closest('.resource-placement').querySelectorAll('input');
          const next = Array.from(fields, field => Number(field.value));
          if (next.some(value => !Number.isFinite(value)) || next.slice(3).some(value => value <= 0)) return;
          const matrix = [...m];
          for (let axis = 0; axis < 3; ++axis) {
            const ratio = next[axis + 3] / dimensions[axis];
            for (let coordinate = 0; coordinate < 3; ++coordinate) matrix[axis * 4 + coordinate] *= ratio;
          }
          matrix[12] = next[0]; matrix[13] = next[1]; matrix[14] = next[2];
          if (page?.category === 'browser') controller.updatePlacement(page.tab, {matrix});
          else controller.updateResourceTransform(view.id, matrix);
        }}, 'Apply position')));
  }

  function ScenePage({controller}) {
    if (controller.panel !== 'scene') return null;
    const {pages = [], views = []} = controller.inventory;
    const pageById = new Map(pages.map(page => [page.id, page]));
    return h('main', {'data-ovl-input': 'capture', className: 'page scene-page'},
      h('header', {className: 'page-heading'}, h('h1', null, 'Scene Views'),
        h('p', null, 'Only real View instances appear here. Background Pages without a View remain in Runtime.')),
      Object.entries(groupNames).map(([kind, label]) => {
        const group = views.filter(view => view.category === kind);
        return group.length > 0 && h('section', {className: 'resource-view-group', key: kind},
          h('h2', null, `${label} · ${group.length}`),
          group.map(view => h(ViewRow, {view, page: pageById.get(view.page), controller, key: view.id})));
      }),
      controller.error && h('p', {className: 'error'}, controller.error));
  }

  global.OverlayManagerResources = {RuntimePage, ScenePage};
})(window);
