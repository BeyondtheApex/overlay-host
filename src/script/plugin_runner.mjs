import { createInterface } from 'node:readline';
import { pathToFileURL } from 'node:url';

const [pluginPath, pluginId] = process.argv.slice(2);
if (!pluginPath) throw new Error('plugin entry path is required');

let nextId = 1;
const pending = new Map();
const commands = new Map();
const inputHandlers = new Map();

function send(message) {
  process.stdout.write(`${JSON.stringify(message)}\n`);
}

function hostCall(name, argumentsJson = {}) {
  const id = nextId++;
  send({ type: 'call', id, name, arguments: argumentsJson });
  return new Promise((resolve, reject) => pending.set(id, { resolve, reject }));
}

function registerInput(type, options, handler) {
  const token = `input-${nextId++}`;
  inputHandlers.set(token, handler);
  send({ type, token, ...options });
  return token;
}

const overlay = Object.freeze({
  plugin: Object.freeze({ id: pluginId }),
  host: Object.freeze({ call: hostCall }),
  commands: Object.freeze({
    register(name, summary, handler, options = {}) {
      if (typeof name !== 'string' || typeof handler !== 'function') throw new TypeError('command name and handler are required');
      const token = `command-${nextId++}`;
      commands.set(token, handler);
      send({ type: 'registerCommand', token, name, summary: String(summary ?? ''),
        flags: options.argumentType === 'boolean' ? 1 : 0 });
      return token;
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

const readline = createInterface({ input: process.stdin, crlfDelay: Infinity });
readline.on('line', async (line) => {
  let message;
  try { message = JSON.parse(line); } catch { return; }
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
      send({ type: 'response', id: message.id, ok: true, result: await handler(message.arguments ?? {}) });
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

try {
  const module = await import(pathToFileURL(pluginPath).href);
  const activate = module.activate ?? module.default;
  if (typeof activate !== 'function') throw new Error('script plugin must export activate(overlay) or a default function');
  await activate(overlay);
  send({ type: 'ready' });
} catch (error) {
  send({ type: 'fatal', error: String(error?.stack ?? error) });
  process.exitCode = 1;
}
