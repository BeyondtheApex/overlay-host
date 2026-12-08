(function (global) {
  const output = Number(new URLSearchParams(location.search).get('window') || 0);
  const call = (name, args) => window.overlay.host.call(name, args ?? {});
  const browserSize = () => ({width: Math.max(1, global.innerWidth - 252), height: Math.max(1, global.innerHeight - 88)});

  function create() {
    let desiredPage = 0;
    let attachedNode = 0;
    let presentation = Promise.resolve();
    // Serialize async resize/detach/attach so a late result for the previous
    // workspace cannot put an old page on top of the newly selected panel.
    function showPage(page) {
      desiredPage = page || 0;
      presentation = presentation.catch(() => {}).then(async () => {
        if (attachedNode) {
          const oldNode = attachedNode;
          attachedNode = 0;
          await call('overlay.scene.destroy', {id: oldNode});
        }
        const target = desiredPage;
        if (!target || !output) return;
        const size = browserSize();
        // The manager's active consumer drives the Page's single viewport.
        // Resizing the Surface does not change any pinned scene transform.
        await call('overlay.page.resize', {page: target, ...size});
        if (desiredPage !== target) return;
        const created = await call('overlay.page.consumer.create', {page: target, output, x: 252, y: 88, ...size, z: 100, interactive: true});
        if (desiredPage !== target) {
          await call('overlay.scene.destroy', {id: created.node});
          return;
        }
        attachedNode = created.node;
      });
      return presentation;
    }
    return {
      output,
      showPage,
      runtimeInventory() { return call('overlay.runtime.inventory'); },
      async load() {
        const [workspaces, installed, scripts, settings, status, session, profiles, history, downloads, archive, inventory] = await Promise.all([
          call('overlay.workspace.list'), call('overlay.package.list'), call('overlay.script.list'),
          call('overlay.settings.get'), call('overlay.status'), call('overlay.browser.session'), call('overlay.profile.list'),
          call('overlay.history.list'), call('overlay.download.list'), call('overlay.archive.list'), call('overlay.runtime.inventory')
        ]);
        return {
          workspaces: workspaces || [],
          session, profiles,
          history: history || [], downloads: downloads || [],
          archive: archive || [],
          inventory: inventory || {pages: [], views: [], runtimes: []},
          packages: Array.isArray(installed) ? installed : (installed && installed.packages) || [],
          scripts: scripts || [],
          nativePlugins: (status && status.plugins) || [],
          settings: settings || {maxFrameRate: 60, globalOpacity: 1, excludeFromCapture: false, sharedInput: false, sharedMouseInput: false}
        };
      },
      selectTab(workspace, tab) { return call('overlay.tab.select', {workspace, tab, ...browserSize()}); },
      selectWorkspace(workspace) { return call('overlay.workspace.select', {workspace}); },
      selectProfile(id) { return call('overlay.profile.select', {id}); },
      createProfile(id, name) { return call('overlay.profile.create', {id, name}); },
      createWorkspace(name) { return call('overlay.workspace.create', {name}); },
      createTab(workspace, url) {
        return call('overlay.tab.create', {workspace, url, ...browserSize()});
      },
      navigate(tab, url) { return call('overlay.tab.navigate', {tab, url}); },
      clearHistory() { return call('overlay.history.clear'); },
      listDownloads() { return call('overlay.download.list'); },
      cancelDownload(id) { return call('overlay.download.cancel', {id}); },
      openDownload(id) { return call('overlay.download.open', {id}); },
      restoreArchived(tab) { return call('overlay.archive.restore', {tab}); },
      tabCommand(command, tab) { return call(command, {tab}); },
      pinTab(tab, pinned) { return call('overlay.tab.pin', {tab, pinned, ...browserSize()}); },
      updatePlacement(tab, transform) { return call('overlay.tab.placement.update', {tab, ...transform}); },
      updateView(view, values) { return call('overlay.view.update', {view, ...values}); },
      removeWorkspace(workspace) { return call('overlay.workspace.remove', {workspace}); },
      closeTab(tab) { return call('overlay.tab.close', {tab}); },
      togglePackage(item) {
        const command = item.enabled ? (item.active ? 'overlay.package.stop' : 'overlay.package.start') : 'overlay.package.enable';
        return call(command, {id: item.id, version: item.version, scope: item.scope || 'global'});
      },
      disablePackage(item) { return call('overlay.package.disable', {id: item.id, scope: item.scope || 'global'}); },
      openPluginSettings(id) { return call('overlay.plugin.settings.open', {id}); },
      updatePluginPage(page, values) { return call('overlay.plugin.page.view.update', {page, ...values}); },
      stopRuntime(item) { return call(item.stopCommand, {id: item.id}); },
      restartRuntime(item) { return call(item.startCommand, {id: item.id}); },
      closeIndependentPage(page) { return call('overlay.page.destroy', {page}); },
      closePluginSettings(id) { return call('overlay.plugin.settings.close', {id}); },
      updateResourceTransform(view, matrix) { return call('overlay.runtime.view.transform', {view, matrix}); },
      removePackage(item) { return call('overlay.package.remove', {id: item.id, version: item.version, scope: item.scope || 'global'}); },
      updatePackage(form) { return call('overlay.package.update', {...form}); },
      installPackage(form, link) {
        return call(link ? 'overlay.package.link' : 'overlay.package.install', {...form, enable: true});
      },
      updateSettings(values) { return call('overlay.settings.update', values); },
      hostCall: call
    };
  }

  global.OverlayManagerApi = {create};
})(window);
