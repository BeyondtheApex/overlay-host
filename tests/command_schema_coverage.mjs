import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
const expected=JSON.parse(await readFile(new URL('./expected_non_ime_commands.json',import.meta.url),'utf8'));
export function assertCommandCoverage(commands) {
  const byName=new Map(commands.map(command=>[command.name,command]));
  // The denominator is the expected product API, not just registrations that
  // happened to survive startup. A dropped registration must fail the suite.
  for(const name of expected) {
    assert(byName.has(name),`missing expected registration: ${name}`);
    assert(!byName.get(name).inputMethod,`non-IME command misclassified as input method: ${name}`);
  }
  let fields=0,outputs=0;
  function visit(schema,path) {
    if(!schema || typeof schema!=='object')return;
    for(const [name,field] of Object.entries(schema.properties ?? {})) {
      ++fields;assert(field.description || field.title,`missing field description: ${path}.${name}`);
    }
    if(schema.type==='array')assert(schema.items,`missing array items: ${path}`);
    for(const [key,child] of Object.entries(schema)) {
      if(Array.isArray(child))child.forEach((value,i)=>visit(value,`${path}.${key}[${i}]`));
      else if(child && typeof child==='object')visit(child,`${path}.${key}`);
    }
  }
  const covered=commands.filter(command=>!command.inputMethod);
  for(const command of covered) {
    assert(command.inputSchema && Object.keys(command.inputSchema).length,`missing schema: ${command.name}`);
    visit(command.inputSchema,command.name);
    if(command.outputSchema)++outputs;
  }
  return {commands:covered.length,expectedCommands:expected.length,documentedInputFields:fields,missingInputDescriptions:0,outputSchemas:outputs};
}
