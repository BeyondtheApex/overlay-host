(function (global) {
  const h = React.createElement;
  const {useCallback, useEffect, useRef, useState} = React;
  const fresh = () => ({id: `user-${Date.now()}-${Math.random().toString(36).slice(2, 8)}`,
    name: '', key: 0, modifiers: 0, context: 'global', mode: 'press', enabled: true,
    steps: [{command: '', args: {}, repeat: 1}], command: '', stateCommand: '', down: true, up: false});
  const keyName = binding => {
    if (!binding || !binding.key) return 'Record key';
    return `${binding.modifiers & 2 ? 'Ctrl+' : ''}${binding.modifiers & 1 ? 'Shift+' : ''}` +
      `${binding.modifiers & 4 ? 'Alt+' : ''}${binding.modifiers & 8 ? 'Win+' : ''}` +
      (binding.key >= 65 && binding.key <= 90 ? String.fromCharCode(binding.key) :
        ({9: 'Tab', 13: 'Enter', 16: 'Shift', 17: 'Ctrl', 18: 'Alt', 20: 'Caps Lock',
          27: 'Esc', 32: 'Space', 33: 'Page Up', 34: 'Page Down', 35: 'End', 36: 'Home',
          37: 'Left', 38: 'Up', 39: 'Right', 40: 'Down', 45: 'Insert', 46: 'Delete',
          91: 'Left Win', 92: 'Right Win', 160: 'Left Shift', 161: 'Right Shift',
          162: 'Left Ctrl', 163: 'Right Ctrl', 164: 'Left Alt', 165: 'Right Alt',
          192: '`'}[binding.key] || `VK ${binding.key}`));
  };

  function ShortcutsPage({controller}) {
    const [data, setData] = useState({revision: 0, bindings: []});
    const [commands, setCommands] = useState([]);
    const [targets, setTargets] = useState([]);
    const [targetView, setTargetView] = useState('');
    const [operation, setOperation] = useState(null);
    const [draft, setDraft] = useState(null);
    const [query, setQuery] = useState('');
    const [filter, setFilter] = useState('all');
    const [status, setStatus] = useState('');
    const [capturing, setCapturing] = useState(false);
    const [draftRevision, setDraftRevision] = useState(0);
    const [conflict, setConflict] = useState('');
    const [transfer, setTransfer] = useState('');
    const captureRef = useRef(0);
    const captureActive = useRef(false);
    const operationActive = useRef(false);
    const call = controller.hostCall;
    const refresh = useCallback(async () => {
      const [bindings, catalog, inventory] = await Promise.all([
        call('overlay.hotkey.list'), call('overlay.commands.list'), call('overlay.runtime.inventory')]);
      setData(bindings);
      setCommands(catalog);
      setTargets(inventory.views.filter(view => view.canFocus));
    }, [call]);
    useEffect(() => {
      if (controller.panel !== 'shortcuts') return undefined;
      let active = true;
      refresh().catch(error => { if (active) setStatus(String(error)); });
      const unsubscribe = global.overlayHostBridge?.subscribe(event => {
        if (event.method === 'host.catalog.changed')
          refresh().catch(error => { if (active) setStatus(String(error)); });
      });
      return () => {
        active = false; unsubscribe?.(); captureActive.current = false;
        operationActive.current = false;
        if (captureRef.current) call('overlay.hotkey.capture.end', {capture: captureRef.current}).catch(() => {});
      };
    }, [controller.panel, refresh]);
    if (controller.panel !== 'shortcuts') return null;

    const change = patch => setDraft(current => ({...current, ...patch}));
    const prepare = () => ({...draft, steps: (draft.steps || []).map(step => {
      const {argsText, ...rest} = step;
      return {...rest, args: JSON.parse(argsText ?? JSON.stringify(step.args ?? {}))};
    })});
    const save = async () => {
      try {
        const binding = prepare();
        await call('overlay.hotkey.validate', binding);
        const result = await call('overlay.hotkey.put', {id: draft.id, binding, expectedRevision: draftRevision});
        setData(result); setDraft(null); setConflict(''); setStatus(`Saved revision ${result.revision}`);
      } catch (error) {
        const reason = String(error);
        setConflict((reason.match(/hotkey conflicts with binding: ([^\s]+)/) || [])[1] || '');
        setStatus(reason);
      }
    };
    const replaceConflict = async () => {
      try {
        const binding = prepare();
        const result = await call('overlay.hotkey.apply', {expectedRevision: draftRevision, changes: [
          {action: 'enable', id: conflict, enabled: false},
          {action: 'put', id: binding.id, binding},
        ]});
        setData(result); setDraft(null); setConflict(''); setStatus(`Saved revision ${result.revision}`);
      } catch (error) { setStatus(String(error)); }
    };
    const action = async (command, argumentsJson) => {
      try { const result = await call(command, {...argumentsJson, expectedRevision: data.revision});
        setData(result); setStatus('Updated'); setDraft(null);
      } catch (error) { setStatus(String(error)); }
    };
    const record = async () => {
      setCapturing(true); captureActive.current = true; setStatus('Press the desired key or combination.');
      let capture;
      try {
        capture = (await call('overlay.hotkey.capture.begin')).capture;
        captureRef.current = capture;
        const started = Date.now();
        while (captureActive.current && Date.now() - started < 15000) {
          await new Promise(resolve => setTimeout(resolve, 120));
          const result = await call('overlay.hotkey.capture.get', {capture});
          if (result.key) { change(result.key); setStatus(keyName(result.key)); break; }
        }
        if (captureActive.current && Date.now() - started >= 15000) setStatus('Recording timed out.');
      } catch (error) { setStatus(String(error)); }
      finally { captureActive.current = false; captureRef.current = 0;
        if (capture) await call('overlay.hotkey.capture.end', {capture}).catch(() => {}); setCapturing(false); }
    };
    const commandOptions = (selected, boolOnly = false) => h('select', {value: selected || '',
      onChange: event => boolOnly ? change({command: event.target.value}) : null},
      h('option', {value: ''}, 'Choose command'),
      commands.filter(command => !boolOnly || command.argumentType === 'boolean').map(command =>
        h('option', {key: command.name, value: command.name}, `${command.name} · ${command.owner}`)));
    const updateStep = (index, patch) => change({steps: draft.steps.map((step, position) =>
      position === index ? {...step, ...patch} : step)});
    const list = data.bindings.filter(item => {
      const search = `${item.name || ''} ${item.id} ${item.command || ''} ${(item.steps || []).map(step => step.command).join(' ')} ${item.owner || ''} ${keyName(item)}`;
      return search.toLowerCase().includes(query.toLowerCase()) &&
        (filter === 'all' || filter === 'conflict' && item.conflictWith ||
          filter === 'disabled' && !item.enabled || filter === 'unavailable' && item.enabled && !item.effective ||
          filter === 'custom' && item.source !== 'default');
    });
    const select = item => {setDraft({...item, steps: (item.steps || []).map(step =>
      ({...step, argsText: JSON.stringify(step.args ?? {}, null, 2)}))});
      setDraftRevision(data.revision); setConflict(''); setStatus('');};
    const exportConfig = async () => { try { setTransfer(JSON.stringify(await call('overlay.hotkey.export'), null, 2));
      setStatus('Configuration exported below.'); } catch (error) { setStatus(String(error)); } };
    const importConfig = async () => { try { const parsed = JSON.parse(transfer);
      const result = await call('overlay.hotkey.import', {...parsed, expectedRevision: data.revision});
      setData(result); setStatus(`Imported revision ${result.revision}`);
    } catch (error) { setStatus(String(error)); } };
    const runNow = async () => {
      operationActive.current = true;
      try {
        const result = await call('overlay.hotkey.run', {id: draft.id,
          ...(targetView ? {targetView: Number(targetView)} : {})});
        if (!result?.operation) { setStatus(JSON.stringify(result)); return; }
        setOperation(result);
        while (operationActive.current) {
          const state = await call('overlay.operation.query', {id: result.operation});
          setOperation(state);
          if (!['pending', 'running'].includes(state.state)) {
            setStatus(`${state.state}: ${state.error || state.result || 'Completed'}`);
            break;
          }
          await new Promise(resolve => setTimeout(resolve, 120));
        }
      } catch (error) { setStatus(String(error)); }
      finally { operationActive.current = false; }
    };
    return h('main', {'data-ovl-input': 'capture', className: 'page shortcuts-page'},
      h('header', {className: 'page-heading'}, h('h1', null, 'Shortcuts'),
        h('button', {onClick: () => select(fresh())}, 'Add binding')),
      h('p', null, `Host configuration · revision ${data.revision} · ${data.bindings.length} bindings`),
      h('input', {placeholder: 'Search bindings', value: query, onChange: event => setQuery(event.target.value)}),
      h('div', {className: 'shortcut-actions'},
        h('select', {value: filter, onChange: event => setFilter(event.target.value)},
          [['all', 'All'], ['conflict', 'Conflicts'], ['disabled', 'Disabled'],
            ['unavailable', 'Unavailable'], ['custom', 'Customized']].map(([value, label]) =>
            h('option', {key: value, value}, label))),
        h('button', {onClick: exportConfig}, 'Export'),
        h('button', {onClick: () => action('overlay.hotkey.reset', {all: true})}, 'Restore all defaults')),
      h('div', {className: 'shortcut-layout'},
        h('section', {className: 'shortcut-list'}, list.map(item =>
          h('article', {key: item.id, className: `shortcut-item ${draft && draft.id === item.id ? 'active' : ''}`},
            h('button', {onClick: () => select(item)},
              `${item.name || item.id} · ${keyName(item)}`),
            h('small', null, `${item.context || 'global'} · ${item.mode || 'press'} · ${item.source} · ` +
              (item.effective ? 'Active' : item.conflictWith ? `Conflicts with ${item.conflictWith}` :
                item.unavailableReason || (item.available ? 'Disabled' : 'Command unavailable'))),
            h('button', {onClick: () => action('overlay.hotkey.enable', {id: item.id, enabled: !item.enabled})},
              item.enabled ? 'Disable' : 'Enable')))),
        draft && h('section', {className: 'shortcut-editor'},
          h('h2', null, draft.id),
          draftRevision !== data.revision && h('p', {role: 'alert'},
            `Configuration changed since editing began (${draftRevision} → ${data.revision}); reload before saving.`),
          h('label', null, 'Name', h('input', {value: draft.name || '', onChange: event => change({name: event.target.value})})),
          h('label', null, 'Key', h('div', {className: 'shortcut-actions'},
            h('button', {disabled: capturing, onClick: record}, keyName(draft)),
            h('button', {onClick: () => change({key: 0, modifiers: 0})}, 'Clear'),
            capturing && h('button', {onClick: () => {captureActive.current = false;}}, 'Cancel recording'))),
          h('label', null, 'Context', h('select', {value: draft.context || 'global', onChange: event => change({context: event.target.value})},
            ['global', 'overlay', 'focus', 'text', 'composing', 'candidates'].map(item => h('option', {key: item, value: item}, item)))),
          h('label', null, 'Mode', h('select', {value: draft.mode || 'press', onChange: event => change({mode: event.target.value, holdModifiers: 0})},
            [['press', 'Run sequence'], ['toggle', 'Click to toggle bool'], ['hold', 'Press/release bool']]
              .map(([value, label]) => h('option', {key: value, value}, label)))),
          draft.mode === 'hold' && h('label', null, 'Hold until release of',
            h('select', {value: draft.holdModifiers || 0, onChange: event => change({holdModifiers: Number(event.target.value)})},
              h('option', {value: 0}, 'Trigger key'),
              [[1, 'Shift'], [2, 'Ctrl'], [4, 'Alt'], [8, 'Win']].filter(([mask]) => draft.modifiers & mask)
                .map(([mask, name]) => h('option', {key: mask, value: mask}, name))),
            h('small', null, 'A modifier hold repeats the down action when the trigger key is pressed again.')),
          draft.mode !== 'press' ? h(React.Fragment, null,
            h('label', null, 'Boolean set command', commandOptions(draft.command, true)),
            commands.find(command => command.name === draft.command) &&
              h('small', null, commands.find(command => command.name === draft.command).summary),
            draft.mode === 'toggle' ? h('label', null, 'State query command',
              h('select', {value: draft.stateCommand || '', onChange: event => change({stateCommand: event.target.value})},
                h('option', {value: ''}, 'Choose state command'), commands.map(command =>
                  h('option', {key: command.name, value: command.name}, command.name)))) :
              h('label', null, 'On key down', h('select', {value: String(draft.down),
                onChange: event => change({down: event.target.value === 'true', up: event.target.value !== 'true'})},
                h('option', {value: 'true'}, 'true; release false'),
                h('option', {value: 'false'}, 'false; release true')))) :
            h('div', {className: 'shortcut-steps'},
              (draft.steps || []).map((step, index) => h('div', {key: index, className: 'shortcut-step'},
                h('label', null, `Step ${index + 1}`, h('select', {value: step.command,
                  onChange: event => updateStep(index, {command: event.target.value})},
                  h('option', {value: ''}, 'Choose command'), commands.map(command =>
                    h('option', {key: command.name, value: command.name}, command.name)))),
                commands.find(command => command.name === step.command) &&
                  h('small', null, `${commands.find(command => command.name === step.command).summary} · ` +
                    commands.find(command => command.name === step.command).parameters),
                commands.find(command => command.name === step.command)?.argumentType === 'boolean' ?
                  h('label', null, 'Boolean argument', h('select', {
                    value: step.argsText === 'false' ? 'false' : 'true',
                    onChange: event => updateStep(index, {argsText: event.target.value})},
                    h('option', {value: 'true'}, 'true'), h('option', {value: 'false'}, 'false'))) :
                  h('label', null, 'JSON arguments', h('textarea', {value: step.argsText ?? JSON.stringify(step.args ?? {}, null, 2),
                    onChange: event => updateStep(index, {argsText: event.target.value})})),
                h('small', null, 'Use {"$result":"savedName.field"} to pass a previous JSON result.'),
                h('label', null, 'Repeat', h('input', {type: 'number', min: 1, max: 32, value: step.repeat || 1,
                  onChange: event => updateStep(index, {repeat: Number(event.target.value)})})),
                h('label', null, 'Save result as', h('input', {value: step.saveAs || '',
                  onChange: event => updateStep(index, {saveAs: event.target.value})})),
                h('button', {onClick: () => change({steps: draft.steps.filter((_, i) => i !== index)})}, 'Remove step'),
                h('button', {onClick: () => change({steps: draft.steps.flatMap((item, i) =>
                  i === index ? [item, {...item}] : [item])})}, 'Copy step'),
                h('button', {disabled: index === 0, onClick: () => {const steps = [...draft.steps];
                  [steps[index - 1], steps[index]] = [steps[index], steps[index - 1]]; change({steps});}}, 'Move up'),
                h('button', {disabled: index === draft.steps.length - 1, onClick: () => {const steps = [...draft.steps];
                  [steps[index + 1], steps[index]] = [steps[index], steps[index + 1]]; change({steps});}}, 'Move down'))),
              h('button', {onClick: () => change({steps: [...draft.steps, {command: '', argsText: '{}', repeat: 1}]})}, 'Add step')),
          h('div', {className: 'shortcut-actions'},
            h('label', null, 'Trial target', h('select', {value: targetView,
              onChange: event => setTargetView(event.target.value)},
              h('option', {value: ''}, 'Use current focus'), targets.map(view =>
                h('option', {key: view.id, value: view.id},
                  `${view.category} · ${view.owner || 'host'} · View ${view.id}`)))),
            h('button', {onClick: save}, 'Save'),
            conflict && h('button', {onClick: replaceConflict}, `Disable ${conflict} and save`),
            h('button', {onClick: runNow, disabled: operationActive.current}, 'Run now (changes state)'),
            operation && ['pending', 'running'].includes(operation.state) &&
              h('button', {onClick: () => call('overlay.operation.cancel', {id: operation.id})}, 'Cancel run'),
            h('button', {onClick: () => {const copy = {...draft, id: fresh().id, name: `${draft.name || draft.id} copy`};
              setDraft(copy); setDraftRevision(data.revision);}}, 'Duplicate'),
            h('button', {onClick: () => action('overlay.hotkey.remove', {id: draft.id})}, 'Delete'),
            h('button', {onClick: () => action('overlay.hotkey.reset', {id: draft.id})}, 'Restore default')))),
      h('details', null, h('summary', null, 'Import / export JSON'),
        h('textarea', {className: 'shortcut-transfer', value: transfer, onChange: event => setTransfer(event.target.value),
          placeholder: 'Paste exported hotkey configuration'}),
        h('button', {onClick: importConfig}, 'Validate and import')),
      h('details', null, h('summary', null, `Commands without default keys (${commands.length})`),
        h('div', {className: 'shortcut-command-list'}, commands.filter(command =>
          `${command.name} ${command.owner} ${command.summary}`.toLowerCase().includes(query.toLowerCase())).map(command =>
          h('button', {key: command.name, onClick: () => {const binding = fresh();
            binding.name = command.summary; binding.steps[0].command = command.name; select(binding);}},
            `${command.name} · ${command.owner} · ${command.summary}`)))),
      operation && h('pre', {className: 'shortcut-status'}, JSON.stringify(operation.progress || operation, null, 2)),
      status && h('p', {className: 'shortcut-status', role: 'status'}, status));
  }

  global.OverlayManagerHotkeys = {ShortcutsPage};
})(window);
