import {fileURLToPath} from 'node:url';
import {selectTools,toolDescription} from './tools.mjs';
// Result contracts are declared by this plugin alongside its input contracts.
const commandResults = {
  "tools": {
    "type": "object",
    "properties": {
      "tools": {
        "type": "array",
        "description": "Explicitly selected MCP tools.",
        "items": {
          "type": "object",
          "properties": {
            "name": {
              "type": "string",
              "description": "Registered command name."
            },
            "description": {
              "type": "string",
              "description": "Owner-declared summary."
            },
            "inputSchema": {
              "type": "object",
              "description": "Owner-declared JSON Schema; schema keywords and definitions are preserved.",
              "additionalProperties": true
            },
            "outputSchema": {
              "type": "object",
              "description": "Owner-declared JSON Schema; schema keywords and definitions are preserved.",
              "additionalProperties": true
            }
          },
          "required": [
            "name",
            "description",
            "inputSchema"
          ],
          "additionalProperties": false
        }
      }
    },
    "required": [
      "tools"
    ],
    "additionalProperties": false
  },
  "config": {
    "type": "object",
    "properties": {
      "name": {
        "const": "overlay",
        "description": "MCP server name."
      },
      "command": {
        "type": "string",
        "description": "Node executable path."
      },
      "args": {
        "type": "array",
        "description": "Server launch arguments.",
        "items": {
          "type": "string",
          "description": "One process argument."
        }
      },
      "env": {
        "type": "array",
        "description": "No extra environment overrides.",
        "maxItems": 0,
        "items": {
          "type": "object",
          "properties": {
            "name": {
              "type": "string",
              "description": "Environment key."
            },
            "value": {
              "type": "string",
              "description": "Environment value."
            }
          },
          "required": [
            "name",
            "value"
          ],
          "additionalProperties": false
        }
      }
    },
    "required": [
      "name",
      "command",
      "args",
      "env"
    ],
    "additionalProperties": false
  },
  "status": {
    "type": "object",
    "properties": {
      "protocol": {
        "type": "string",
        "description": "MCP protocol version."
      },
      "transport": {
        "const": "stdio",
        "description": "JSON-RPC line transport."
      },
      "defaultTools": {
        "type": "array",
        "description": "No commands are exposed by default.",
        "maxItems": 0,
        "items": {
          "type": "string"
        }
      },
      "server": {
        "type": "string",
        "description": "Standalone MCP server module path."
      }
    },
    "required": [
      "protocol",
      "transport",
      "defaultTools",
      "server"
    ],
    "additionalProperties": false
  }
};

export async function activate(overlay) {
  const selected=async tools=>selectTools(await overlay.host.call('overlay.commands.list'),tools);
  overlay.commands.register('mcp.gateway.tools.list','Describe explicitly selected Overlay commands',async input=>({tools:(await selected(input.tools ?? [])).map(toolDescription)}),{
    toolVisible:false,outputSchema:commandResults.tools,inputSchema:{type:'object',properties:{tools:{description:"Explicit command-name allowlist for this MCP server/session; omitted or empty exposes no tools.",type:'array',items:{type:'string'}}},additionalProperties:false}
  });
  // Selection is bound to a launched server, never accepted from an Agent tool call.
  overlay.commands.register('mcp.gateway.server.config','Build an ACP-compatible stdio MCP server configuration',input=>({
    name:'overlay',command:process.execPath,args:[fileURLToPath(new URL('./server.mjs',import.meta.url)),'--tools',(input.tools ?? []).join(','),'--port',String(input.port ?? 43127),...(input.bindings?['--bindings',JSON.stringify(input.bindings)]:[])],env:[]
  }),{toolVisible:false,outputSchema:commandResults.config,inputSchema:{type:'object',properties:{tools:{description:"Explicit command-name allowlist for this MCP server/session; omitted or empty exposes no tools.",type:'array',items:{type:'string',pattern:'^[a-zA-Z0-9_.-]+$'}},bindings:{type:'object',description:'Immutable per-tool argument objects. Bound top-level fields are hidden from the Agent and cannot be overridden.',additionalProperties:{type:'object',description:'Fixed argument values for one selected command.',additionalProperties:true}},port:{description:"Overlay loopback control-server TCP port; defaults to 43127.",type:'integer',minimum:1,maximum:65535}},additionalProperties:false}});
  overlay.commands.register('mcp.gateway.status','Get MCP gateway availability',()=>({protocol:'2025-06-18',transport:'stdio',defaultTools:[],server:fileURLToPath(new URL('./server.mjs',import.meta.url))}),{toolVisible:false,outputSchema:commandResults.status,inputSchema:{type:'object',additionalProperties:false}});
}
