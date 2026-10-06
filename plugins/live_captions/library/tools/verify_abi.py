"""Verify only mn_* symbols are exported and freeze the deployed ABI manifest."""
from pathlib import Path
import subprocess, re, json, hashlib, argparse
root=Path(__file__).resolve().parents[1]
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--binary',type=Path,default=root.parent/'build/bin/Release/meeting_native.dll')
parser.add_argument('--dumpbin',type=Path,default=Path('D:/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.51.36231/bin/Hostx64/x64/dumpbin.exe'))
args=parser.parse_args()
binary=args.binary
dumpbin=args.dumpbin
output=subprocess.check_output([str(dumpbin),'/exports',str(binary)],text=True)
exports=re.findall(r'^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]+\s+(\S+)',output,re.M)
assert exports and all(x.startswith('mn_') for x in exports),exports
header=(root/'include/meeting_native.h').read_text()
declared=re.findall(r'MN_CALL (mn_\w+)\(',header)
assert set(declared)==set(exports),(set(declared)-set(exports),set(exports)-set(declared))
manifest={'abi_version':'0x00010000','pointer_bits':64,'packing':8,'calling_convention':'cdecl','struct_sizes':{'mn_engine_config':56,'mn_stream_config':64,'mn_event_view':120,'mn_stats':216,'mn_token':40,'mn_activity':56},'exports':sorted(exports),'header_sha256':hashlib.sha256((root/'include/meeting_native.h').read_bytes()).hexdigest(),'dll_sha256':hashlib.sha256(binary.read_bytes()).hexdigest()}
(root/'results').mkdir(exist_ok=True)
(root/'results/abi-manifest.json').write_text(json.dumps(manifest,indent=2))
deps=subprocess.check_output([str(dumpbin),'/dependents',str(binary)],text=True)
(root/'results/package-dependencies.txt').write_text(deps)
print(f'PASS: {len(exports)} exported C functions; ABI manifest written')
