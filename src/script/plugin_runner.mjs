import { createInterface } from 'node:readline';
import { pathToFileURL } from 'node:url';
import { AsyncLocalStorage } from 'node:async_hooks';
const callerContext = new AsyncLocalStorage();

const [pluginPath, pluginId] = process.argv.slice(2);
if (!pluginPath) throw new Error('plugin entry path is required');

let nextId = 1;
const pending = new Map();
const commands = new Map();
const inputHandlers = new Map();
const registrations = new Map();
let activated = false;
let registrationError;

function trackRegistration(token) {
  let resolve;
  let reject;
  const promise = new Promise((yes, no) => { resolve = yes; reject = no; });
  // Synchronous register() remains compatible; activation also observes every
  // acknowledgement even when the plugin does not explicitly await it.
  promise.catch(error => {
    registrationError ??= error;
    if (activated) send({ type: 'fatal', error: error.message });
  });
  registrations.set(token, { promise, resolve, reject });
}

function send(message) {
  process.stdout.write(`${JSON.stringify(message)}\n`);
}

function hostCall(name, argumentsJson = {}) {
  const id = nextId++;
  if (closing) return Promise.reject(new Error('host disconnected'));
  send({ type: 'call', id, name, arguments: argumentsJson, context: callerContext.getStore()?.token });
  return new Promise((resolve, reject) => pending.set(id, { resolve, reject }));
}

function registerInput(type, options, handler) {
  const token = `input-${nextId++}`;
  inputHandlers.set(token, handler);
  trackRegistration(token);
  send({ type, token, ...options });
  return token;
}

const overlay = Object.freeze({
  plugin: Object.freeze({ id: pluginId }),
  host: Object.freeze({ call: hostCall, context: () => ({allowedCommands: callerContext.getStore()?.allowedCommands ?? null}) }),
  commands: Object.freeze({
    register(name, summary, handler, options = {}) {
      if (typeof name !== 'string' || typeof handler !== 'function') throw new TypeError('command name and handler are required');
      const token = `command-${nextId++}`;
      commands.set(token, handler);
      trackRegistration(token);
      send({ type: 'registerCommand', token, name, summary: String(summary ?? ''),
        flags: options.argumentType === 'boolean' ? 1 : 0,
        inputSchema: options.inputSchema ?? null,
        outputSchema: options.outputSchema ?? null,
        userAction: options.userAction ?? true, toolVisible: options.toolVisible ?? true,
        inputMethod: options.inputMethod, category: options.category ?? '' });
      return token;
    },
    whenRegistered(token) {
      const registration = registrations.get(token);
      if (!registration) return Promise.reject(new Error('unknown registration token'));
      return registration.promise;
    },
  }),
  input: Object.freeze({
    subscribe(options, handler) {
      if (typeof handler !== 'function') throw new TypeError('input handler is required');
      return registerInput('registerInput', options ?? {}, handler);
    },
    hotkey(options, handler) {
      throw new Error('Hotkeys are host-managed; register a command and a default binding.');
    },
  }),
});

let deactivate;
let closing = false;
const readline = createInterface({ input: process.stdin, crlfDelay: Infinity });
readline.on('line', async (line) => {
  let message;
  try { message = JSON.parse(line); } catch { return; }
  if (!message || typeof message !== 'object' || Array.isArray(message)) return;
  if (message.type === 'registrationResponse') {
    const registration = registrations.get(message.token);
    if (!registration) return;
    if (message.ok) registration.resolve(message.token);
    else {
      commands.delete(message.token);
      inputHandlers.delete(message.token);
      registration.reject(new Error(message.error || 'host rejected registration'));
    }
    return;
  }
  if (message.type === 'hostResponse') {
    const pendingCall = pending.get(message.id);
    if (!pendingCall) return;
    pending.delete(message.id);
    if (message.ok) pendingCall.resolve(message.result);
    else pendingCall.reject(new Error(message.error || 'host call failed'));
    return;
  }
  if (message.type === 'invokeCommand') {
    try {
      const handler = commands.get(message.token);
      if (!handler) throw new Error('command registration is no longer active');
      const context=Object.freeze({token:message.context,allowedCommands:Array.isArray(message.allowedCommands)?Object.freeze([...message.allowedCommands]):null});
      const result = await callerContext.run(context, () => handler(Object.hasOwn(message, 'arguments') ? message.arguments : {}));
      send({ type: 'response', id: message.id, ok: true, result });
    } catch (error) {
      send({ type: 'response', id: message.id, ok: false, error: String(error?.message ?? error) });
    }
    return;
  }
  if (message.type === 'input') {
    try {
      const handler = inputHandlers.get(message.token);
      const handled = handler ? await handler(message.event) : false;
      send({ type: 'response', id: message.id, ok: true, result: { handled: Boolean(handled) } });
    } catch (error) {
      send({ type: 'response', id: message.id, ok: false, error: String(error?.message ?? error) });
    }
  }
});

readline.on('close', async () => {
  closing = true;
  for (const item of pending.values()) item.reject(new Error('host disconnected'));
  pending.clear();
  for (const item of registrations.values()) item.reject(new Error('host disconnected'));
  try { await deactivate?.(); } catch (error) { process.stderr.write(String(error) + '\n'); }
});

try {
  const module = await import(pathToFileURL(pluginPath).href);
  const activate = module.activate ?? module.default;
  if (typeof activate !== 'function') throw new Error('script plugin must export activate(overlay) or a default function');
  const cleanup = await activate(overlay);
  deactivate = typeof cleanup === 'function' ? cleanup : undefined;
  await Promise.all([...registrations.values()].map(item => item.promise));
  if (registrationError) throw registrationError;
  activated = true;
  if (closing) await deactivate?.();
  send({ type: 'ready' });
} catch (error) {
  send({ type: 'fatal', error: String(error?.stack ?? error) });
  process.exitCode = 1;
}
