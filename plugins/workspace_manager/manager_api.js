(function (global) {
  const output = Number(new URLSearchParams(location.search).get('window') || 0);
  const call = (name, args) => window.overlay.host.call(name, args || {});
  const cleanUrl = value => /^[a-zA-Z][a-zA-Z\d+.-]*:/.test(value) ? value : `https://${value}`;
  const browserSize = () => ({width: Math.max(1, global.innerWidth - 252), height: Math.max(1, global.innerHeight - 88)});

  function create() {
    let desiredPage = 0;
    let attachedPage = 0;
    let presentation = Promise.resolve();
    // Serialize async resize/detach/attach so a late result for the previous
    // workspace cannot put an old page on top of the newly selected panel.
    function showPage(page) {
      desiredPage = page || 0;
      presentation = presentation.catch(() => {}).then(async () => {
        if (attachedPage && attachedPage !== desiredPage) {
          const oldPage = attachedPage;
          attachedPage = 0;
          await call('overlay.page.detach', {page: oldPage});
        }
        const target = desiredPage;
        if (!target || !output) return;
        const size = browserSize();
        await call('overlay.page.resize', {page: target, ...size});
        if (desiredPage !== target) return;
        await call('overlay.page.attach', {page: target, output, x: 252, y: 88, ...size, z: 100, interactive: true});
        attachedPage = target;
      });
      return presentation;
    }
    return {
      output,
      showPage,
      async load() {
        const [workspaces, installed, scripts, settings, status, session, profiles] = await Promise.all([
          call('overlay.workspace.list'), call('overlay.package.list'), call('overlay.script.list'),
          call('overlay.settings.get'), call('overlay.status'), call('overlay.browser.session'), call('overlay.profile.list')
        ]);
        return {
          workspaces: workspaces || [],
          session, profiles,
          packages: Array.isArray(installed) ? installed : (installed && installed.packages) || [],
          scripts: scripts || [],
          nativePlugins: (status && status.plugins) || [],
          settings: settings || {maxFrameRate: 60, excludeFromCapture: false}
        };
      },
      selectTab(workspace, tab) { return call('overlay.tab.select', {workspace, tab, ...browserSize()}); },
      selectWorkspace(workspace) { return call('overlay.workspace.select', {workspace}); },
      selectProfile(id) { return call('overlay.profile.select', {id}); },
      createProfile(id, name) { return call('overlay.profile.create', {id, name}); },
      createWorkspace(name) { return call('overlay.workspace.create', {name}); },
      createTab(workspace, url) {
        return call('overlay.tab.create', {workspace, url: cleanUrl(url), ...browserSize()});
      },
      navigate(tab, url) { return call('overlay.tab.navigate', {tab, url: cleanUrl(url)}); },
      tabCommand(command, tab) { return call(command, {tab}); },
      removeWorkspace(workspace) { return call('overlay.workspace.remove', {workspace}); },
      closeTab(tab) { return call('overlay.tab.close', {tab}); },
      togglePackage(item) {
        const command = item.enabled ? 'overlay.package.disable' : 'overlay.package.enable';
        return call(command, {id: item.id, version: item.version});
      },
      removePackage(item) { return call('overlay.package.remove', {id: item.id, version: item.version}); },
      updatePackage(form) { return call('overlay.package.update', {...form}); },
      installPackage(form, link) {
        return call(link ? 'overlay.package.link' : 'overlay.package.install', {...form, enable: true});
      },
      updateSettings(values) { return call('overlay.settings.update', values); }
    };
  }

  global.OverlayManagerApi = {create};
})(window);
