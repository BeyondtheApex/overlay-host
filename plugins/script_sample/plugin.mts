export async function activate(overlay: any) {
  const status = await overlay.host.call('overlay.status', {});
  overlay.commands.register('script.sample.status', 'Return JS/TS script plugin status', () => ({
    plugin: 'script-sample',
    hostReady: Boolean(status.ok),
  }), {inputSchema:{type:'object',additionalProperties:false}});
}
