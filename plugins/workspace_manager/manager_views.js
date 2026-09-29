(function (global) {
  const h = React.createElement;

  function WindowBar({controller}) {
    return h('header', {'data-ovl-input': 'capture', className: 'window-bar'},
      h('div', {'data-window-action': 'move', className: 'window-drag'}),
      h('nav', {className: 'main-nav'},
        ['browser', 'plugins', 'settings', 'scene', 'history', 'downloads', 'archive'].map(panel => h('button', {
          key: panel, type: 'button', className: controller.panel === panel ? 'active' : '',
          onClick: () => controller.setPanel(panel)
        }, panel[0].toUpperCase() + panel.slice(1)))),
      h('div', {className: 'window-controls'},
        h('button', {type: 'button', className: 'window-minimize', 'data-window-action': 'minimize',
          title: 'Minimize window', 'aria-label': 'Minimize window'}, '\u2212'),
        h('button', {type: 'button', className: 'window-maximize', 'data-window-action': 'maximize',
          title: 'Maximize window', 'aria-label': 'Maximize window'}, '\u25a1')),
      h('button', {type: 'button', className: 'window-close', 'data-window-action': 'close',
        title: 'Close window', 'aria-label': 'Close window'}, '\u00d7'));
  }

  function BrowserToolbar({controller}) {
    return h('form', {'data-ovl-input': 'capture', className: 'browser-toolbar', onSubmit: controller.navigate},
      h('button', {type: 'button', title: 'Back', onClick: () => controller.tabCommand('overlay.tab.back')}, '\u2190'),
      h('button', {type: 'button', title: 'Forward', onClick: () => controller.tabCommand('overlay.tab.forward')}, '\u2192'),
      h('button', {type: 'button', title: 'Reload', onClick: () => controller.tabCommand('overlay.tab.reload')}, '\u21bb'),
      h('button', {type: 'button', title: 'New tab', onClick: controller.createTab}, '+'),
      h('input', {className: 'address', value: controller.address,
        onChange: event => controller.setAddress(event.target.value), 'aria-label': 'Address'}),
      h('button', {type: 'submit', title: 'Navigate'}, '\u21b5'));
  }

  function BrowserPage({controller}) {
    if (controller.panel !== 'browser') return null;
    return h(React.Fragment, null,
      h('div', {className: 'browser-canvas', 'aria-hidden': 'true'}),
      h(BrowserToolbar, {controller}),
      h('aside', {'data-ovl-input': 'capture', className: 'workspace-rail'},
        h('div', {className: 'section-label'}, 'Workspaces'),
        controller.workspaces.map(space => h('section', {className: 'workspace', key: space.id},
          h('div', {className: 'workspace-title'},
            h('button', {className: controller.active && controller.active.id === space.id ? 'active' : '',
              onClick: () => controller.selectWorkspace(space)}, space.name),
            h('button', {title: 'Remove workspace', onClick: () => controller.removeWorkspace(space.id)}, '\u00d7')),
          (space.tabs || []).map(tab => h('div', {className: 'tab-row', key: tab.id},
            h('button', {className: controller.selected.tab === tab.id ? 'tab active' : 'tab',
              onClick: () => controller.selectTab(space.id, tab.id)}, tab.title || tab.url || 'New Tab'),
            h('button', {className: tab.pinned ? 'active' : '', title: tab.pinned ? 'Unpin from scene' : 'Pin to scene',
              onClick: () => controller.pinTab(tab.id, !tab.pinned)}, '\u25c6'),
            h('button', {className: 'tab-close', title: 'Close tab', onClick: () => controller.closeTab(tab.id)}, '\u00d7'))))),
        h('form', {className: 'create-workspace', onSubmit: controller.createWorkspace},
          h('input', {placeholder: 'New workspace', value: controller.workspaceName,
            onChange: e => controller.setWorkspaceName(e.target.value)}),
          h('button', {type: 'submit', title: 'Create workspace'}, '+'))),
      !controller.activeTab && h('div', {className: 'empty-browser'},
        controller.active ? 'Create a tab to browse' : 'Create a workspace to browse'),
      controller.error && h('p', {className: 'error browser-error'}, controller.error));
  }

  function PluginRow({item, controller}) {
    return h('article', {className: 'plugin-row'},
      h('div', {className: 'plugin-name'}, item.id),
      h('div', {className: 'plugin-meta', title: item.path || ''}, `${item.version} · ${item.kind}`),
      h('div', {className: item.active ? 'status status-on' : 'status'},
        item.active ? 'Running' : (item.enabled ? 'Stopped' : 'Disabled')),
      h('div', {className: 'plugin-meta'}, `${item.scope === 'profile' ? 'Profile' : 'Global'} · ${item.shadowed ? 'Shadowed' : (item.linked ? 'Linked' : 'Installed')}`),
      h('div', {className: 'plugin-actions'},
        h('button', {disabled: item.shadowed, onClick: () => controller.togglePackage(item)}, item.enabled ? (item.active ? 'Stop' : 'Start') : 'Enable'),
        item.enabled && h('button', {onClick: () => controller.disablePackage(item)}, 'Disable'),
        h('button', {onClick: () => controller.removePackage(item), title: 'Remove plugin'}, '\u00d7')));
  }

  function PluginsPage({controller}) {
    if (controller.panel !== 'plugins') return null;
    const managedIds = new Set(controller.packages.filter(item => !item.shadowed).map(item => item.id));
    const runtimeOnly = [...controller.nativePlugins.map(id => ({id, kind: 'native'})),
      ...controller.scripts.map(id => ({id, kind: 'script'}))].filter(item => !managedIds.has(item.id));
    const form = controller.packageForm;
    const update = (key, value) => controller.setPackageForm({...form, [key]: value});
    return h('main', {'data-ovl-input': 'capture', className: 'page plugins-page'},
      h('header', {className: 'page-heading'}, h('h1', null, 'Plugins')),
      h('section', {className: 'plugin-table'},
        controller.packages.map(item => h(PluginRow, {item, controller, key: `${item.scope}:${item.id}:${item.version}`})),
        runtimeOnly.map(item => h('article', {className: 'plugin-row builtin', key: `${item.kind}:${item.id}`},
          h('div', {className: 'plugin-name'}, item.id), h('div', {className: 'plugin-meta'}, item.kind),
          h('div', {className: 'status status-on'}, 'Running'), h('div', {className: 'plugin-meta'}, 'Built-in')))),
      h('section', {className: 'install-section'},
        h('h2', null, 'Plugin pages'),
        h('div', {className: 'plugin-page-list'}, controller.pluginPages.map(item => h('article', {className: 'plugin-page-row', key: item.page},
          h('div', {className: 'plugin-name'}, item.owner),
          h('div', {className: 'plugin-meta', title: item.url}, item.url || 'about:blank'),
          h('div', {className: 'status'}, item.visible ? 'On scene' : 'Closed'),
          h('button', {disabled: item.owner === 'workspace-manager',
            onClick: () => controller.updatePluginPage(item.page, {visible: !item.visible})}, item.visible ? 'Close view' : 'Show on scene'))))),
      h('section', {className: 'install-section'},
        h('h2', null, 'Install or update'),
        h('div', {className: 'install-fields'},
          h('input', {placeholder: 'Source directory or ZIP', value: form.source, onChange: e => update('source', e.target.value)}),
          h('input', {placeholder: 'Plugin id', value: form.id, onChange: e => update('id', e.target.value)}),
          h('input', {placeholder: 'Version', value: form.version, onChange: e => update('version', e.target.value)}),
          h('select', {value: form.kind, onChange: e => update('kind', e.target.value)},
            h('option', {value: 'script'}, 'script'), h('option', {value: 'native'}, 'native')),
          h('select', {value: form.scope || 'global', 'aria-label': 'Plugin scope', onChange: e => update('scope', e.target.value)},
            h('option', {value: 'global'}, 'Global'),
            h('option', {value: 'profile'}, `Profile: ${controller.profiles.active || 'default'}`))),
        h('div', {className: 'install-actions'},
          h('button', {disabled: controller.busy, onClick: () => controller.installPackage(false)}, 'Install'),
          h('button', {disabled: controller.busy, onClick: () => controller.installPackage(true)}, 'Link'),
          h('button', {disabled: controller.busy, onClick: controller.updatePackage}, 'Update'))),
      controller.error && h('p', {className: 'error'}, controller.error));
  }

  function HistoryPage({controller}) {
    if (controller.panel !== 'history') return null;
    return h('main', {'data-ovl-input': 'capture', className: 'page history-page'},
      h('header', {className: 'page-heading'}, h('h1', null, 'History'),
        h('button', {onClick: controller.clearHistory}, 'Clear history')),
      h('section', {className: 'history-list'}, controller.history.map(item =>
        h('article', {className: 'history-row', key: item.id},
          h('div', {className: 'history-title'}, item.title || item.url),
          h('div', {className: 'history-url'}, item.url),
          h('time', null, new Date(item.visitedAt * 1000).toLocaleString())))));
  }

  function ArchivePage({controller}) {
    if (controller.panel !== 'archive') return null;
    return h('main', {'data-ovl-input': 'capture', className: 'page archive-page'},
      h('header', {className: 'page-heading'}, h('h1', null, 'Archived Tabs')),
      h('section', {className: 'history-list'}, controller.archive.map(item => h('article', {className: 'history-row', key: item.id},
        h('div', {className: 'history-title'}, item.title || item.url), h('div', {className: 'history-url'}, item.url),
        h('button', {onClick: () => controller.restoreArchived(item.id)}, 'Restore')))));
  }

  function DownloadsPage({controller}) {
    if (controller.panel !== 'downloads') return null;
    return h('main', {'data-ovl-input': 'capture', className: 'page downloads-page'},
      h('header', {className: 'page-heading'}, h('h1', null, 'Downloads')),
      h('section', {className: 'download-list'}, controller.downloads.map(item =>
        h('article', {className: 'download-row', key: item.id},
          h('div', {className: 'history-title'}, item.path.split(/[\\/]/).pop() || item.path),
          h('div', {className: 'history-url'}, item.url),
          h('div', {className: 'status'}, item.state === 'in-progress' && item.percent >= 0 ? `${item.percent}%` : item.state),
          h('div', {className: 'history-url'}, item.path),
          item.state === 'in-progress' ? h('button', {onClick: () => controller.cancelDownload(item.id)}, 'Cancel') :
            item.state === 'complete' ? h('button', {onClick: () => controller.openDownload(item.id)}, 'Open') : null))));
  }

  function PlacementRow({item, controller, kind}) {
    const pluginPage = kind === 'plugin';
    const id = pluginPage ? item.page : item.id;
    const m = item.transform || [1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1];
    const sx = Math.hypot(m[0], m[1], m[2]) || 1;
    const sy = Math.hypot(m[4], m[5], m[6]) || 1;
    const sz = Math.hypot(m[8], m[9], m[10]) || 1;
    const ry = Math.asin(Math.max(-1, Math.min(1, -m[2] / sx)));
    const rx = Math.atan2(m[6] / sy, m[10] / sz);
    const rz = Math.atan2(m[1] / sx, m[0] / sx);
    const values = [m[12], m[13], m[14], rx, ry, rz, sx, sy, sz];
    return h('article', {className: 'placement-row', key: id},
      h('div', {className: 'placement-name'}, (pluginPage ? item.owner : item.title) || item.url),
      ['X','Y','Z','RX','RY','RZ','W','H','D'].map((label, index) => h('label', {className: 'placement-field', key: label},
        h('span', null, label), h('input', {type: 'number', step: index < 3 ? 10 : index < 6 ? 5 : 20,
          defaultValue: index >= 3 && index < 6 ? (values[index] * 180 / Math.PI).toFixed(1) : values[index].toFixed(1)}))),
      h('button', {onClick: event => {
        const row = event.currentTarget.closest('.placement-row');
        const inputs = Array.from(row.querySelectorAll('input[type="number"]')).map(item => Number(item.value));
        if (inputs.some(value => !Number.isFinite(value))) return;
        const position = inputs.slice(0, 3);
        const [rx, ry, rz] = inputs.slice(3, 6).map(value => value * Math.PI / 180);
        const [sx, sy, sz] = inputs.slice(6, 9);
        const cx = Math.cos(rx), sinX = Math.sin(rx), cy = Math.cos(ry), sinY = Math.sin(ry);
        const cz = Math.cos(rz), sinZ = Math.sin(rz);
        const matrix = [cz*cy*sx, sinZ*cy*sx, -sinY*sx, 0,
          (cz*sinY*sinX-sinZ*cx)*sy, (sinZ*sinY*sinX+cz*cx)*sy, cy*sinX*sy, 0,
          (cz*sinY*cx+sinZ*sinX)*sz, (sinZ*sinY*cx-cz*sinX)*sz, cy*cx*sz, 0,
          position[0], position[1], position[2], 1];
        if (pluginPage) controller.updatePluginPage(id, {matrix, visible: item.visible,
          opacity: item.opacity, interactive: item.interactive});
        else controller.updatePlacement(id, {position, rotation: [rx, ry, rz], scale: [sx, sy, sz]});
      }}, 'Apply'),
      item.view && h('label', {className: 'placement-opacity'}, h('span', null, 'Opacity'),
        h('input', {type: 'range', min: 0, max: 1, step: 0.05, value: item.opacity ?? 1,
          onChange: event => pluginPage
            ? controller.updatePluginPage(id, {opacity: Number(event.target.value), visible: item.visible})
            : controller.updateView(item.view, {opacity: Number(event.target.value), interactive: item.interactive ?? true, visible: item.visible ?? true})})),
      item.view && h('label', {className: 'placement-interactive'}, h('span', null, 'Input'),
        h('input', {type: 'checkbox', checked: item.interactive ?? true,
          onChange: event => pluginPage
            ? controller.updatePluginPage(id, {interactive: event.target.checked, visible: item.visible})
            : controller.updateView(item.view, {opacity: item.opacity ?? 1, interactive: event.target.checked, visible: item.visible ?? true})})),
      pluginPage
        ? h('button', {title: item.visible ? 'Close this scene View' : 'Show this scene View',
            onClick: () => controller.updatePluginPage(id, {visible: !item.visible})}, item.visible ? '\u00d7' : '+')
        : h('button', {title: 'Close this scene View', onClick: () => controller.pinTab(id, false)}, '\u00d7'));
  }

  function ScenePage({controller}) {
    if (controller.panel !== 'scene') return null;
    const tabs = controller.workspaces.flatMap(space => (space.tabs || []).filter(tab => tab.pinned));
    const pluginPages = (controller.pluginPages || []).filter(item => item.owner !== 'workspace-manager');
    return h('main', {'data-ovl-input': 'capture', className: 'page scene-page'},
      h('header', {className: 'page-heading'}, h('h1', null, 'Scene Views')),
      h('section', {className: 'placement-list'}, [
        ...tabs.map(item => h(PlacementRow, {item, controller, kind: 'tab', key: `tab:${item.id}`})),
        ...pluginPages.map(item => h(PlacementRow, {item, controller, kind: 'plugin', key: `plugin:${item.page}`}))
      ]));
  }

  function SettingsPage({controller}) {
    if (controller.panel !== 'settings') return null;
    const settings = controller.settings || {maxFrameRate: 60, excludeFromCapture: false,
      searchUrl: 'https://www.google.com/search?q={query}', tabIdleMinutes: 30, tabArchiveDays: 30, pluginIdleMinutes: 30};
    return h('main', {'data-ovl-input': 'capture', className: 'page settings-page'},
      h('header', {className: 'page-heading'}, h('h1', null, 'Settings')),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', {htmlFor: 'browser-profile'}, 'Browser profile'),
          controller.profiles.restartRequired && h('p', null, 'Restart required')),
        h('div', {className: 'setting-control profile-control'},
          h('select', {id: 'browser-profile', value: controller.profiles.selected || 'default',
            onChange: e => controller.selectProfile(e.target.value)},
            controller.profiles.profiles.map(item => h('option', {key: item.id, value: item.id}, item.name))))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', null, 'New browser profile')),
        h('div', {className: 'setting-control profile-control'},
          h('input', {placeholder: 'Profile ID', 'aria-label': 'Profile ID', value: controller.profileForm.id,
            onChange: e => controller.setProfileForm({...controller.profileForm, id: e.target.value})}),
          h('input', {placeholder: 'Display name', 'aria-label': 'Profile display name', value: controller.profileForm.name,
            onChange: e => controller.setProfileForm({...controller.profileForm, name: e.target.value})}),
          h('button', {onClick: controller.createProfile}, 'Create'))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', {htmlFor: 'search-url'}, 'Default search engine'),
          h('p', null, 'Use {query} where the search terms should go.')),
        h('div', {className: 'setting-control settings-actions'},
          h('input', {id: 'search-url', className: 'search-url', value: settings.searchUrl || '',
            onChange: e => controller.setSettings({...settings, searchUrl: e.target.value})}),
          h('button', {onClick: controller.saveSettings}, 'Save'))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', {htmlFor: 'download-directory'}, 'Download directory'),
          h('p', null, 'Leave empty to use the profile Downloads folder.')),
        h('div', {className: 'setting-control settings-actions'},
          h('input', {id: 'download-directory', className: 'download-directory', value: settings.downloadDirectory || '',
            onChange: e => controller.setSettings({...settings, downloadDirectory: e.target.value})}),
          h('button', {onClick: controller.saveSettings}, 'Save'))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', null, 'Tab cleanup'), h('p', null, 'Release unused pages, then archive them from the workspace.')),
        h('div', {className: 'setting-control settings-actions'},
          h('input', {type: 'number', min: 1, max: 10080, 'aria-label': 'Idle unload minutes',
            value: settings.tabIdleMinutes, onChange: e => controller.setSettings({...settings, tabIdleMinutes: e.target.value})}),
          h('span', {className: 'setting-unit'}, 'min'),
          h('input', {type: 'number', min: 1, max: 3650, 'aria-label': 'Archive days',
            value: settings.tabArchiveDays, onChange: e => controller.setSettings({...settings, tabArchiveDays: e.target.value})}),
          h('span', {className: 'setting-unit'}, 'days'),
          h('button', {onClick: controller.saveSettings}, 'Save'))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', null, 'Plugin idle time'), h('p', null, 'Plugins without background services stop when none of their pages are viewed.')),
        h('div', {className: 'setting-control settings-actions'},
          h('input', {type: 'number', min: 1, max: 10080, 'aria-label': 'Plugin idle minutes',
            value: settings.pluginIdleMinutes, onChange: e => controller.setSettings({...settings, pluginIdleMinutes: e.target.value})}),
          h('span', {className: 'setting-unit'}, 'min'), h('button', {onClick: controller.saveSettings}, 'Save'))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', {htmlFor: 'max-frame-rate'}, 'Maximum frame rate'),
          h('p', null, 'Applies to the compositor and all CEF Pages immediately. Valid range: 1–240 FPS.')),
        h('div', {className: 'setting-control'},
          h('input', {id: 'max-frame-rate', type: 'number', min: 1, max: 240, step: 1,
            value: settings.maxFrameRate, onChange: e => controller.setSettings({...settings, maxFrameRate: e.target.value})}),
          h('button', {onClick: controller.saveSettings}, 'Save'))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', {htmlFor: 'exclude-from-capture'}, 'Exclude from capture'),
          h('p', null, 'Ask supported Windows capture paths to omit the overlay and its native windows.')),
        h('div', {className: 'setting-control'},
          h('input', {id: 'exclude-from-capture', type: 'checkbox',
            checked: Boolean(settings.excludeFromCapture),
            onChange: e => controller.setSettings({...settings, excludeFromCapture: e.target.checked})}))),
      controller.error && h('p', {className: 'error'}, controller.error));
  }

  function ResizeHandles() {
    return h(React.Fragment, null, ['n', 'ne', 'e', 'se', 's', 'sw', 'w', 'nw'].map(direction =>
      h('div', {key: direction, 'data-window-action': `resize-${direction}`, className: `resize-edge resize-${direction}`})));
  }

  function AppView({controller}) {
    return h('div', {'data-ovl-input': 'passthrough', className: 'chrome'},
      h(WindowBar, {controller}), h(BrowserPage, {controller}), h(ScenePage, {controller}), h(HistoryPage, {controller}), h(DownloadsPage, {controller}), h(ArchivePage, {controller}),
      h(PluginsPage, {controller}), h(SettingsPage, {controller}), h(ResizeHandles));
  }

  global.OverlayManagerViews = {AppView};
})(window);
