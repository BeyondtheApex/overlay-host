import {readFile} from 'node:fs/promises';
import {join} from 'node:path';

export const isCodex=config=>/codex-acp/i.test([config.command,...config.args].join(' '));
export function codexOverrides(config){
  let value;
  try{value=JSON.parse(config.env.CODEX_CONFIG || '{}');}catch{throw new Error('CODEX_CONFIG 不是有效的 JSON 对象，请先修正启动设置');}
  if(!value || Array.isArray(value) || typeof value!=='object')throw new Error('CODEX_CONFIG 必须是 JSON 对象');
  return value;
}
export async function providerSettings(config){
  const codex=isCodex(config);
  if(!codex)return {kind:'generic'};
  const overrides=codexOverrides(config),home=config.env.CODEX_HOME || process.env.CODEX_HOME;
  let fileSearch=null;
  // Inspect only the top-level search setting, never return credential files or
  // the whole TOML. Unrecognised TOML stays "unknown", never pretend to parse it.
  if(home)try{
    const source=await readFile(join(home,'config.toml'),'utf8');
    const root=source.split(/^\s*\[/m)[0];
    fileSearch=root.match(/^\s*web_search\s*=\s*["']([^"']+)["']/m)?.[1] ?? null;
  }catch(error){if(error.code!=='ENOENT')throw error;}
  return {kind:'codex',home:home ?? '',webSearch:overrides.web_search ?? 'inherit',fileWebSearch:fileSearch,initialMode:config.env.INITIAL_AGENT_MODE || 'inherit'};
}
export function configureProvider(config,input){
  if(!isCodex(config))throw new Error('此设置仅适用于 codex-acp adapter');
  const overrides=codexOverrides(config),env={...config.env};
  if(input.webSearch==='inherit')delete overrides.web_search;
  else if(input.webSearch!==undefined)overrides.web_search=input.webSearch;
  if(input.initialMode==='inherit')delete env.INITIAL_AGENT_MODE;
  else if(input.initialMode!==undefined)env.INITIAL_AGENT_MODE=input.initialMode;
  env.CODEX_CONFIG=JSON.stringify(overrides);
  return {...config,env};
}
