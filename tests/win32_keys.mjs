import {execFile} from 'node:child_process';
import {promisify} from 'node:util';
import {dirname,join,resolve} from 'node:path';

// Use the same native INPUT layout and SendInput API as the hook regression.
export async function injectKeys(keys) {
  const executable = join(dirname(resolve(process.argv[2] || 'build/overlay_host.exe')), 'overlay_input_injector.exe');
  await promisify(execFile)(executable, keys.flatMap(([vk,up]) => [String(vk), up ? '1' : '0']), {windowsHide:true});
}
