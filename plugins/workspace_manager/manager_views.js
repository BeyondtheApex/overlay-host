(function (global) {
  const h = React.createElement;

  function WindowBar({controller}) {
    return h('header', {'data-ovl-input': 'capture', className: 'window-bar'},
      h('div', {'data-window-action': 'move', className: 'window-drag'}),
      h('nav', {className: 'main-nav'},
        ['browser', 'runtime', 'scene', 'plugins', 'shortcuts', 'settings', 'history', 'downloads', 'archive'].map(panel => h('button', {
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
    const pageById = new Map((controller.inventory.pages || []).map(page => [page.id, page]));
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
              title: tab.page ? `Page #${tab.page} · ${pageById.get(tab.page)?.runtime || 'starting'}` : 'Page not loaded',
              onClick: () => controller.selectTab(space.id, tab.id)},
              `${tab.title || tab.url || 'New Tab'} · ${tab.page ? pageById.get(tab.page)?.runtime || 'starting' : 'unloaded'}`),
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

  function DesktopBounds({controller, settings}) {
    const bounds = settings.desktopViewBounds || [0, 0, 1, 1];
    const percentage = value => (value * 100).toFixed(1).replace(/\.0$/, '') + '%';
    const change = (index, value) => {
      const next = [...bounds], edge = Number(value) / 100;
      next[index] = index < 2 ? Math.max(0, Math.min(edge, next[index + 2] - .01)) :
        Math.min(1, Math.max(edge, next[index - 2] + .01));
      controller.setSettings({...settings, desktopViewBounds: next});
    };
    const axis = (label, first, last, leading, trailing) => h('div', {className: 'bounds-axis'},
      h('div', {className: 'bounds-label'}, h('strong', null, label),
        h('output', null, `${leading} ${percentage(bounds[first])} · ${trailing} ${percentage(1 - bounds[last])}`)),
      h('div', {className: 'bounds-range', style: {'--start': percentage(bounds[first]), '--end': percentage(bounds[last])}},
        h('div', {className: 'bounds-track'}),
        [first, last].map(index => h('input', {key: index, id: `desktop-bound-${index}`, type: 'range', min: 0, max: 100, step: .1,
          'aria-label': `${label} ${index === first ? leading : trailing}边界`, value: Math.round(bounds[index] * 1000) / 10,
          onChange: e => change(index, e.target.value)}))),
      h('div', {className: 'bounds-scale'}, h('span', null, `${leading}边 0%`), h('span', null, `${trailing}边 100%`)));
    return h('section', {className: 'setting-row desktop-bounds', id: 'desktop-view-bounds'},
      h('div', {className: 'bounds-heading'}, h('label', null, '桌面 View 显示范围'),
        h('p', null, '拖动每条滑块的两个端点设置四边留白。范围外完全透明，鼠标穿透；包括置顶 View、工具栏和辅助层。'),
        h('p', null, '调整后点击顶部“保存设置”应用。百分比以整个桌面输出为基准。')),
      h('div', {className: 'bounds-controls'},
        axis('横向', 0, 2, '左', '右'), axis('纵向', 1, 3, '上', '下'),
        h('button', {id: 'desktop-bounds-reset', onClick: () => controller.setSettings({...settings, desktopViewBounds: [0, 0, 1, 1]})}, '恢复全屏范围')));
  }

  function SettingsPage({controller}) {
    if (controller.panel !== 'settings') return null;
    const settings = controller.settings || {maxFrameRate: 60, globalOpacity: 1, excludeFromCapture: false, sharedInput: false, sharedMouseInput: false,
      searchUrl: 'https://www.google.com/search?q={query}', tabIdleMinutes: 30, tabArchiveDays: 30,
      pluginIdleMinutes: 30, clipboardRetentionDays: 7};
    return h('main', {'data-ovl-input': 'capture', className: 'page settings-page'},
      h('header', {className: 'page-heading settings-heading'},
        h('div', {className: 'settings-heading-row'},
          h('div', null, h('h1', null, 'Settings'), h('p', null, '修改后点击保存，统一应用设置参数。')),
          h('button', {id: 'settings-save', disabled: controller.settingsSaving, onClick: controller.saveSettings},
            controller.settingsSaving ? '保存中…' : '保存设置')),
        controller.error && h('p', {className: 'error', role: 'alert'}, controller.error)),
      h(DesktopBounds, {controller, settings}),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', {htmlFor: 'shared-mouse-input'}, '鼠标同时交互'),
          h('p', null, 'Overlay 与下层窗口同时响应悬浮、点击、拖动和滚轮。保存后生效，下次启动恢复已保存的状态。')),
        h('div', {className: 'setting-control'},
          h('input', {id: 'shared-mouse-input', type: 'checkbox',
            checked: Boolean(settings.sharedMouseInput),
            onChange: e => controller.setSettings({...settings, sharedMouseInput: e.target.checked})}))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', {htmlFor: 'shared-keyboard-input'}, '键盘同时输入'),
          h('p', null, 'Overlay 与前台系统窗口同时接收键盘输入。与鼠标选项独立，保存后生效，下次启动恢复已保存的状态。')),
        h('div', {className: 'setting-control'},
          h('input', {id: 'shared-keyboard-input', type: 'checkbox',
            checked: Boolean(settings.sharedInput),
            onChange: e => controller.setSettings({...settings, sharedInput: e.target.checked})}))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', {htmlFor: 'global-opacity'}, '全局渲染不透明度'),
          h('p', null, '统一调整 Slang 最终输出（桌面及独立窗口）。100% 不透明，0% 完全隐藏，包括管理窗口。保存后立即生效。')),
        h('div', {className: 'setting-control'},
          h('input', {id: 'global-opacity', type: 'range', min: 0, max: 100, step: 1,
            value: Math.round((settings.globalOpacity ?? 1) * 100),
            onChange: e => controller.setSettings({...settings, globalOpacity: Number(e.target.value) / 100})}),
          h('output', {htmlFor: 'global-opacity'}, `${Math.round((settings.globalOpacity ?? 1) * 100)}%`),
          h('button', {id: 'global-opacity-reset', onClick: () => controller.setSettings({...settings, globalOpacity: 1})}, '恢复 100%'))),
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
            onChange: e => controller.setSettings({...settings, searchUrl: e.target.value})}))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', {htmlFor: 'download-directory'}, 'Download directory'),
          h('p', null, 'Leave empty to use the profile Downloads folder.')),
        h('div', {className: 'setting-control settings-actions'},
          h('input', {id: 'download-directory', className: 'download-directory', value: settings.downloadDirectory || '',
            onChange: e => controller.setSettings({...settings, downloadDirectory: e.target.value})}))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', null, 'Tab cleanup'), h('p', null, 'Release unused pages, then archive them from the workspace.')),
        h('div', {className: 'setting-control settings-actions'},
          h('input', {type: 'number', min: 1, max: 10080, 'aria-label': 'Idle unload minutes',
            value: settings.tabIdleMinutes, onChange: e => controller.setSettings({...settings, tabIdleMinutes: e.target.value})}),
          h('span', {className: 'setting-unit'}, 'min'),
          h('input', {type: 'number', min: 1, max: 3650, 'aria-label': 'Archive days',
            value: settings.tabArchiveDays, onChange: e => controller.setSettings({...settings, tabArchiveDays: e.target.value})}),
          h('span', {className: 'setting-unit'}, 'days'))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', null, 'Plugin idle time'), h('p', null, 'Plugins without background services stop when none of their pages are viewed.')),
        h('div', {className: 'setting-control settings-actions'},
          h('input', {type: 'number', min: 1, max: 10080, 'aria-label': 'Plugin idle minutes',
            value: settings.pluginIdleMinutes, onChange: e => controller.setSettings({...settings, pluginIdleMinutes: e.target.value})}),
          h('span', {className: 'setting-unit'}, 'min'))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', null, 'Clipboard history'), h('p', null, 'Remove copied items after this many days.')),
        h('div', {className: 'setting-control settings-actions'},
          h('input', {type: 'number', min: 1, max: 3650, 'aria-label': 'Clipboard history retention days',
            value: settings.clipboardRetentionDays, onChange: e => controller.setSettings({...settings, clipboardRetentionDays: e.target.value})}),
          h('span', {className: 'setting-unit'}, 'days'))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', {htmlFor: 'max-frame-rate'}, 'Maximum frame rate'),
          h('p', null, 'Applies to the compositor and all CEF Pages after saving. Valid range: 1–240 FPS.')),
        h('div', {className: 'setting-control'},
          h('input', {id: 'max-frame-rate', type: 'number', min: 1, max: 240, step: 1,
            value: settings.maxFrameRate, onChange: e => controller.setSettings({...settings, maxFrameRate: e.target.value})}))),
      h('section', {className: 'setting-row'},
        h('div', null, h('label', {htmlFor: 'exclude-from-capture'}, 'Exclude from capture'),
          h('p', null, 'Ask supported Windows capture paths to omit the overlay and its native windows.')),
        h('div', {className: 'setting-control'},
          h('input', {id: 'exclude-from-capture', type: 'checkbox',
            checked: Boolean(settings.excludeFromCapture),
            onChange: e => controller.setSettings({...settings, excludeFromCapture: e.target.checked})}))));
  }

  function ResizeHandles() {
    return h(React.Fragment, null, ['n', 'ne', 'e', 'se', 's', 'sw', 'w', 'nw'].map(direction =>
      h('div', {key: direction, 'data-window-action': `resize-${direction}`, className: `resize-edge resize-${direction}`})));
  }

  function AppView({controller}) {
    return h('div', {'data-ovl-input': 'passthrough', className: 'chrome'},
      h(WindowBar, {controller}), h(BrowserPage, {controller}), h(global.OverlayManagerResources.RuntimePage, {controller}), h(global.OverlayManagerResources.ScenePage, {controller}), h(HistoryPage, {controller}), h(DownloadsPage, {controller}), h(ArchivePage, {controller}),
      h(PluginsPage, {controller}), h(global.OverlayManagerHotkeys.ShortcutsPage, {controller}),
      h(SettingsPage, {controller}), h(ResizeHandles));
  }

  global.OverlayManagerViews = {AppView};
})(window);
