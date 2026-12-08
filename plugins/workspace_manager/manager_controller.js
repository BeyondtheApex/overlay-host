(function (global) {
  const {useCallback, useEffect, useMemo, useState} = React;

  function message(error) { return String(error && (error.message || error) || error); }

  function useManagerController(api) {
    const [workspaces, setWorkspaces] = useState([]);
    const [packages, setPackages] = useState([]);
    const [scripts, setScripts] = useState([]);
    const [nativePlugins, setNativePlugins] = useState([]);
    const [settings, setSettings] = useState({maxFrameRate: 60, globalOpacity: 1, excludeFromCapture: false, sharedInput: false, sharedMouseInput: false,
      searchUrl: 'https://www.google.com/search?q={query}', tabIdleMinutes: 30, tabArchiveDays: 30, pluginIdleMinutes: 30,
      clipboardRetentionDays: 7, desktopViewBounds: [0, 0, 1, 1]});
    const [profiles, setProfiles] = useState({profiles: []});
    const [history, setHistory] = useState([]);
    const [downloads, setDownloads] = useState([]);
    const [archive, setArchive] = useState([]);
    const [inventory, setInventory] = useState({pages: [], views: [], runtimes: []});
    const [profileForm, setProfileForm] = useState({id: '', name: ''});
    const [panel, setPanelLocal] = useState('browser');
    const [selected, setSelected] = useState({workspace: 0, tab: 0});
    const [workspaceName, setWorkspaceName] = useState('');
    const [address, setAddress] = useState('');
    const [packageForm, setPackageForm] = useState({source: '', id: '', version: '', kind: 'script', scope: 'global'});
    const [error, setError] = useState('');
    const [busy, setBusy] = useState(false);
    const [settingsSaving, setSettingsSaving] = useState(false);
    const setPanel = useCallback(next => {
      setPanelLocal(next);
      api.hostCall('overlay.manager.panel.set', {panel: next}).catch(error => setError(message(error)));
    }, [api]);

    const refresh = useCallback(async () => {
      try {
        const next = await api.load();
        setWorkspaces(next.workspaces);
        setPackages(next.packages);
        setScripts(next.scripts);
        setNativePlugins(next.nativePlugins);
        setSettings(next.settings);
        setProfiles(next.profiles);
        setHistory(next.history || []);
        setDownloads(next.downloads || []);
        setArchive(next.archive || []);
        setInventory(next.inventory || {pages: [], views: [], runtimes: []});
        setSelected(current => {
          const workspace = next.workspaces.find(item => item.id === next.session.activeWorkspace) || next.workspaces[0];
          if (!workspace) return {workspace: 0, tab: 0};
          const tab = workspace.activeTab || (workspace.tabs || [])[0]?.id || 0;
          return {workspace: workspace.id, tab};
        });
        setError('');
      } catch (e) { setError(message(e)); }
    }, [api]);

    useEffect(() => { refresh(); }, [refresh]);
    useEffect(() => {
      let active = true;
      const sync = () => api.hostCall('overlay.manager.panel.get').then(result => {
        if (active && result && result.panel) setPanelLocal(result.panel);
      }).catch(() => {});
      sync();
      const unsubscribe = global.overlayHostBridge?.subscribe(event => {
        if (!active || !['host.manager.changed', 'host.workspace.changed'].includes(event.method)) return;
        if (event.payload?.panel) setPanelLocal(event.payload.panel);
        refresh();
      });
      return () => { active = false; unsubscribe?.(); };
    }, [api, refresh]);
    useEffect(() => {
      if (panel !== 'browser' && panel !== 'runtime' && panel !== 'scene') return undefined;
      let active = true;
      let timer;
      const update = async () => {
        try {
          const next = await api.runtimeInventory();
          if (active) setInventory(next);
        } catch (e) { if (active) setError(message(e)); }
        if (active) timer = setTimeout(update, 1500);
      };
      update();
      return () => { active = false; clearTimeout(timer); };
    }, [api, panel]);
    useEffect(() => {
      if (panel !== 'downloads') return undefined;
      const timer = setInterval(() => api.listDownloads().then(setDownloads).catch(e => setError(message(e))), 1000);
      return () => clearInterval(timer);
    }, [api, panel]);

    const active = useMemo(
      () => workspaces.find(item => item.id === selected.workspace) || workspaces[0],
      [workspaces, selected.workspace]
    );
    const activeTab = active && (active.tabs || []).find(item => item.id === selected.tab);
    useEffect(() => { setAddress(activeTab ? activeTab.url : ''); }, [activeTab && activeTab.id, activeTab && activeTab.url]);
    useEffect(() => {
      api.showPage(panel === 'browser' && activeTab ? activeTab.page : 0).catch(e => setError(message(e)));
      if (panel === 'browser' && activeTab && !activeTab.page)
        api.selectTab(active.id, activeTab.id).then(refresh).catch(e => setError(message(e)));
    }, [active && active.id, activeTab && activeTab.id, activeTab && activeTab.page, api, panel, refresh]);

    const run = useCallback(async action => {
      try { return await action(); }
      catch (e) { setError(message(e)); return undefined; }
    }, []);

    const selectTab = useCallback((workspace, tab) => run(async () => {
      await api.selectTab(workspace, tab);
      setSelected({workspace, tab});
      await refresh();
    }), [api, refresh, run]);

    const selectWorkspace = useCallback(space => {
      const tab = space.activeTab || (space.tabs || [])[0]?.id;
      return tab ? selectTab(space.id, tab) : run(async () => {
        await api.selectWorkspace(space.id);
        setSelected({workspace: space.id, tab: 0});
        await refresh();
      });
    }, [api, refresh, run, selectTab]);

    const selectProfile = useCallback(id => run(async () => {
      setProfiles(await api.selectProfile(id));
    }), [api, run]);
    const createProfile = useCallback(() => run(async () => {
      setProfiles(await api.createProfile(profileForm.id.trim(), profileForm.name.trim()));
      setProfileForm({id: '', name: ''});
    }), [api, profileForm, run]);

    const createWorkspace = useCallback(event => run(async () => {
      event && event.preventDefault();
      if (!workspaceName.trim()) return;
      await api.createWorkspace(workspaceName.trim());
      setWorkspaceName('');
      await refresh();
    }), [api, refresh, run, workspaceName]);

    const navigate = useCallback(event => run(async () => {
      event && event.preventDefault();
      if (!active || !address.trim()) return;
      if (!activeTab) {
        const result = await api.createTab(active.id, address.trim());
        setSelected({workspace: active.id, tab: result.tab});
      } else await api.navigate(activeTab.id, address.trim());
      await refresh();
    }), [active, activeTab, address, api, refresh, run]);

    const createTab = useCallback(() => run(async () => {
      if (!active) return;
      const result = await api.createTab(active.id, 'about:blank');
      setSelected({workspace: active.id, tab: result.tab});
      await refresh();
    }), [active, api, refresh, run]);

    const tabCommand = useCallback(command => {
      if (activeTab) return run(() => api.tabCommand(command, activeTab.id).then(refresh));
      return Promise.resolve();
    }, [activeTab, api, refresh, run]);

    const removeWorkspace = useCallback(id => run(() => api.removeWorkspace(id).then(refresh)), [api, refresh, run]);
    const closeTab = useCallback(id => run(() => api.closeTab(id).then(refresh)), [api, refresh, run]);
    const pinTab = useCallback((id, pinned) => run(() => api.pinTab(id, pinned).then(refresh)), [api, refresh, run]);
    const updatePlacement = useCallback((id, transform) => run(() => api.updatePlacement(id, transform).then(refresh)), [api, refresh, run]);
    const updateView = useCallback((id, values) => run(() => api.updateView(id, values).then(refresh)), [api, refresh, run]);
    const clearHistory = useCallback(() => run(() => api.clearHistory().then(refresh)), [api, refresh, run]);
    const restoreArchived = useCallback(id => run(() => api.restoreArchived(id).then(refresh)), [api, refresh, run]);
    const togglePackage = useCallback(item => run(() => api.togglePackage(item).then(refresh)), [api, refresh, run]);
    const disablePackage = useCallback(item => run(() => api.disablePackage(item).then(refresh)), [api, refresh, run]);
    const updatePluginPage = useCallback((id, values) => run(() => api.updatePluginPage(id, values).then(refresh)), [api, refresh, run]);
    const stopRuntime = useCallback(item => run(() => api.stopRuntime(item).then(refresh)), [api, refresh, run]);
    const restartRuntime = useCallback(item => run(() => api.restartRuntime(item).then(refresh)), [api, refresh, run]);
    const closeIndependentPage = useCallback(page => run(() => api.closeIndependentPage(page).then(refresh)), [api, refresh, run]);
    const closePluginSettings = useCallback(id => run(() => api.closePluginSettings(id).then(refresh)), [api, refresh, run]);
    const updateResourceTransform = useCallback((view, matrix) => run(() => api.updateResourceTransform(view, matrix).then(refresh)), [api, refresh, run]);
    const updateResourceOpacity = useCallback((view, value) => run(async () => {
      const page = inventory.pages.find(item => item.id === view.page);
      if (page?.presentation?.background) await api.updatePluginPage(page.id, {opacity: value});
      else await api.updateView(view.id, {opacity: value, interactive: view.interactive, visible: view.visible});
      await refresh();
    }), [api, inventory.pages, refresh, run]);
    const cancelDownload = useCallback(id => run(() => api.cancelDownload(id).then(refresh)), [api, refresh, run]);
    const openDownload = useCallback(id => run(() => api.openDownload(id)), [api, run]);
    const openPluginSettings = useCallback(id => run(() => api.openPluginSettings(id)), [api, run]);
    const removePackage = useCallback(item => run(() => api.removePackage(item).then(refresh)), [api, refresh, run]);

    const installPackage = useCallback(link => run(async () => {
      if (!packageForm.source || !packageForm.id || !packageForm.version) return;
      setBusy(true);
      try {
        await api.installPackage(packageForm, link);
        setPackageForm({source: '', id: '', version: '', kind: packageForm.kind, scope: packageForm.scope});
        await refresh();
      } finally { setBusy(false); }
    }), [api, packageForm, refresh, run]);

    const updatePackage = useCallback(() => run(async () => {
      if (!packageForm.source || !packageForm.id || !packageForm.version) return;
      setBusy(true);
      try {
        await api.updatePackage(packageForm);
        await refresh();
      } finally { setBusy(false); }
    }), [api, packageForm, refresh, run]);

    const saveSettings = useCallback(() => run(async () => {
      if (settingsSaving) return;
      setError('');
      const maxFrameRate = Number(settings.maxFrameRate);
      if (!Number.isInteger(maxFrameRate)) throw new Error('Maximum frame rate must be a whole number.');
      if (maxFrameRate < 1 || maxFrameRate > 240)
        throw new Error('Maximum frame rate must be between 1 and 240 FPS.');
      const globalOpacity = settings.globalOpacity ?? 1;
      if (!Number.isFinite(globalOpacity) || globalOpacity < 0 || globalOpacity > 1)
        throw new Error('Global render opacity must be between 0 and 100%.');
      const desktopViewBounds = settings.desktopViewBounds || [0, 0, 1, 1];
      if (!Array.isArray(desktopViewBounds) || desktopViewBounds.length !== 4 ||
          !desktopViewBounds.every(v => Number.isFinite(v) && v >= 0 && v <= 1) ||
          desktopViewBounds[0] >= desktopViewBounds[2] || desktopViewBounds[1] >= desktopViewBounds[3])
        throw new Error('Desktop bounds must be ordered left/top/right/bottom values between 0 and 1.');
      if (!/^https?:\/\//i.test(settings.searchUrl || '') || !settings.searchUrl.includes('{query}'))
        throw new Error('Search URL must use http or https and contain {query}.');
      const tabIdleMinutes = Number(settings.tabIdleMinutes);
      const tabArchiveDays = Number(settings.tabArchiveDays);
      const pluginIdleMinutes = Number(settings.pluginIdleMinutes);
      const clipboardRetentionDays = Number(settings.clipboardRetentionDays);
      if (!Number.isInteger(tabIdleMinutes) || tabIdleMinutes < 1 || tabIdleMinutes > 10080)
        throw new Error('Idle unload time must be between 1 and 10080 minutes.');
      if (!Number.isInteger(tabArchiveDays) || tabArchiveDays < 1 || tabArchiveDays > 3650)
        throw new Error('Archive time must be between 1 and 3650 days.');
      if (!Number.isInteger(pluginIdleMinutes) || pluginIdleMinutes < 1 || pluginIdleMinutes > 10080)
        throw new Error('Plugin idle time must be between 1 and 10080 minutes.');
      if (!Number.isInteger(clipboardRetentionDays) || clipboardRetentionDays < 1 || clipboardRetentionDays > 3650)
        throw new Error('Clipboard history must be retained for 1 to 3650 days.');
      const desired = {
        maxFrameRate, globalOpacity, desktopViewBounds,
        excludeFromCapture: Boolean(settings.excludeFromCapture),
        sharedInput: Boolean(settings.sharedInput),
        sharedMouseInput: Boolean(settings.sharedMouseInput),
        searchUrl: settings.searchUrl, tabIdleMinutes, tabArchiveDays, pluginIdleMinutes, clipboardRetentionDays,
        downloadDirectory: settings.downloadDirectory || ''
      };
      setSettingsSaving(true);
      try {
        const next = await api.updateSettings(desired);
        setSettings(current => current === settings ? (next || desired) : current);
      } finally { setSettingsSaving(false); }
    }), [api, run, settings, settingsSaving]);

    return {
      active, activeTab, address, archive, busy, closeTab, clearHistory, createWorkspace, downloads, error, history, installPackage,
      nativePlugins, navigate, packages, packageForm, panel, removePackage, removeWorkspace, saveSettings, settingsSaving, scripts, selectTab,
      selectWorkspace, selected, setAddress, setPackageForm, setWorkspaceName, tabCommand, createTab,
      cancelDownload, disablePackage, openDownload, inventory, pinTab, restoreArchived, updatePlacement, updateView, updatePluginPage,
      stopRuntime, restartRuntime, closeIndependentPage, closePluginSettings, updateResourceTransform, updateResourceOpacity,
      setPanel, setSettings, togglePackage, updatePackage, workspaceName, workspaces, settings,
      hostCall: api.hostCall,
      openPluginSettings, profiles, profileForm, setProfileForm, selectProfile, createProfile
    };
  }

  global.OverlayManagerController = {useManagerController};
})(window);
