// Shared conversion for the plugin API and the standalone stdio server.
export function selectTools(commands, names = []) {
  const selected = new Set(names);
  return commands.filter(command => selected.has(command.name) && command.inputSchema
    && command.toolVisible !== false && command.userAction !== false
    && !isInputMethodCommand(command));
}
export function isInputMethodCommand(command) {
  return command.inputMethod === true;
}
export function objectSchema(schema) {
  if (schema?.type === 'object') return schema;
  // JSON pointers are rooted at the document until a resource $id establishes
  // a new base. Relocate only those pointers; anchors and references inside
  // independently identified resources keep their original resolution scope.
  function relocate(value, independent = false) {
    if (!value || typeof value !== 'object') return value;
    independent ||= typeof value.$id === 'string' && !value.$id.startsWith('#');
    // Traverse Draft 7 schema positions only: const/default/enum may contain
    // literal objects with $ref keys, which must never be rewritten.
    return Object.fromEntries(Object.entries(value).map(([key, child]) => {
      if (key === '$ref' && !independent && typeof child === 'string' && (child === '#' || child.startsWith('#/')))
        return [key, '#/properties/value' + child.slice(1)];
      if (['properties','patternProperties','definitions','dependencies'].includes(key) && child && typeof child === 'object')
        return [key, Object.fromEntries(Object.entries(child).map(([name, schema]) =>
          [name, Array.isArray(schema) ? schema : relocate(schema, independent)]))];
      if (['allOf','anyOf','oneOf'].includes(key) || (key === 'items' && Array.isArray(child)))
        return [key, child.map(schema => relocate(schema, independent))];
      if (['items','additionalItems','additionalProperties','contains','propertyNames','not','if','then','else'].includes(key))
        return [key, relocate(child, independent)];
      return [key, child];
    }));
  }
  return {type:'object',properties:{value:relocate(schema)},required:['value'],additionalProperties:false};
}
export function toolDescription(command) {
  // MCP tools take an object even when the host command also accepts a string,
  // boolean, array, or union. Preserve the exact host schema inside value.
  const inputSchema = objectSchema(command.inputSchema);
  const tool = {name: command.name, description: command.summary, inputSchema};
  if (command.outputSchema?.['x-overlay-content'] === true) {
    validateContentContract(command.outputSchema);
    // Content is the authoritative multimodal result. Publishing outputSchema
    // would require structuredContent; clients such as Codex 0.159.3 prefer it
    // over content and would silently discard images/audio and full text.
  } else if (command.outputSchema !== undefined && command.outputSchema !== null) tool.outputSchema = objectSchema(command.outputSchema);
  return tool;
}
export function commandArguments(command, argumentsValue = {}) {
  if (!argumentsValue || typeof argumentsValue !== 'object' || Array.isArray(argumentsValue))
    throw new Error('MCP arguments must be an object');
  if (command.inputSchema?.type === 'object') return argumentsValue;
  if (Object.keys(argumentsValue).length !== 1 || !Object.hasOwn(argumentsValue,'value'))
    throw new Error('This command requires exactly one typed value argument');
  return argumentsValue.value;
}
// Bind only top-level fields of ordinary object commands. The full owner
// contract is still validated by the host after merging immutable values.
export function bindTool(command, fixed = {}) {
  if (!fixed || typeof fixed !== 'object' || Array.isArray(fixed)) throw Error('Invalid tool binding');
  if (!Object.keys(fixed).length) return {command, merge: args => commandArguments(command,args)};
  const schema=command.inputSchema;
  if (schema?.type!=='object' || schema.oneOf || schema.anyOf || schema.allOf || schema.$ref || schema.dependencies || schema.if)
    throw Error('Fixed arguments require a plain object command contract');
  const exposed=structuredClone(command);
  for (const key of Object.keys(fixed)) {
    if (!Object.hasOwn(schema.properties??{},key)) throw Error('Unknown bound argument: '+key);
    delete exposed.inputSchema.properties[key];
  }
  if (exposed.inputSchema.required) exposed.inputSchema.required=exposed.inputSchema.required.filter(key=>!Object.hasOwn(fixed,key));
  return {command:exposed,merge(args={}) {
    const value=commandArguments(command,args);
    for(const key of Object.keys(fixed)) if(Object.hasOwn(value,key)) throw Error('Cannot override bound argument: '+key);
    return {...value,...structuredClone(fixed)};
  }};
}
export function toolResult(value, error, command) {
  if (error) return {content:[{type:'text',text:error}], isError:true};
  // The command owner opts into this neutral content+metadata envelope in its
  // output schema. No command-name table or clipboard-specific logic lives here.
  if (command?.outputSchema?.['x-overlay-content'] === true) {
    validateContentContract(command.outputSchema);
    if (!value || typeof value.metadata !== 'object' || value.metadata === null || Array.isArray(value.metadata)
        || !Array.isArray(value.content) || value.content.length > 32) throw new Error('Invalid multimodal command result');
    let bytes = 0;
    for (const block of value.content) {
      if (!block || typeof block !== 'object') throw new Error('Invalid content block');
      if (block.type === 'text') {
        if (typeof block.text !== 'string') throw new Error('Text content requires text');
        bytes += Buffer.byteLength(block.text);
      } else if (block.type === 'image' || block.type === 'audio') {
        if (typeof block.data !== 'string' || typeof block.mimeType !== 'string' || !block.mimeType.startsWith(block.type + '/'))
          throw new Error('Media content requires data and a matching MIME type');
        bytes += block.data.length;
        if (bytes > 16 * 1024 * 1024 || !block.data.length || block.data.length % 4 || !/^[A-Za-z0-9+/]*={0,2}$/.test(block.data))
          throw new Error('Media content is too large or is not base64');
      } else throw new Error('Unsupported multimodal content type: ' + block.type);
      if (bytes > 16 * 1024 * 1024) throw new Error('Multimodal result exceeds 16 MiB');
    }
    // Keep metadata alongside the actual content, without structuredContent:
    // some clients treat that field as a replacement for all content blocks.
    // The host still validates the command owner's complete output schema.
    return {content:[{type:'text',text:JSON.stringify(value.metadata)},...value.content],isError:false};
  }
  const wrapped = command?.outputSchema !== undefined && command?.outputSchema !== null
    ? command.outputSchema?.type !== 'object' : !value || typeof value !== 'object' || Array.isArray(value);
  const structuredContent = wrapped ? {value} : value;
  return {content:[{type:'text',text:JSON.stringify(value)}], structuredContent, isError:false};
}

function validateContentContract(schema) {
  if (schema.type !== 'object' || schema.properties?.metadata?.type !== 'object' || schema.properties?.content?.type !== 'array')
    throw new Error('x-overlay-content requires object metadata and a content array in the output schema');
}
