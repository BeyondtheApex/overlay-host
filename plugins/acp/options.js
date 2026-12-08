import {mountStartup,mountAskSettings} from './settings.js';
const call=(name,args={})=>window.overlay.host.call(name,args);
const report=text=>document.getElementById('status').textContent=text;
document.getElementById('open-page').onclick=()=>call('acp.page.show').catch(error=>report(error.message));
mountStartup(document.getElementById('startup-root'),call,report).catch(error=>report(error.message));

mountAskSettings(document.getElementById('ask-root'),call,report).catch(error=>report(error.message));
