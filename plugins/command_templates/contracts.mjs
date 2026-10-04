export const field=(type,description,extra={})=>({type,description,...extra});
export const object=(properties={},required=[])=>({type:'object',properties,required,additionalProperties:false});
const text=description=>field('string',description);
export const steps=field('array','Existing command-sequence steps. $input reads execution inputs, $result reads a preceding saveAs, $literal quotes a nested template.',{minItems:1,maxItems:64,items:object({command:text('Registered command name.'),args:{description:'Typed command arguments or input/result references, checked by the target command after binding.'},saveAs:text('Optional result name for later steps.'),repeat:field('integer','Repeat count.',{minimum:1,maximum:32})},['command'])});
export const formField=object({name:field('string','Form field key.',{pattern:'^[a-zA-Z][a-zA-Z0-9_]{0,63}$'}),label:text('User-visible field label.'),type:field('string','Value type.',{enum:['string','number','boolean']}),required:field('boolean','Require a nonempty value.'),placeholder:text('Hint shown in an empty text field.'),maxLength:field('integer','Maximum text length; default 4000.',{minimum:1,maximum:20000}),minimum:field('number','Minimum numeric value.'),maximum:field('number','Maximum numeric value.')},['name','label','type']);
export const choice=object({label:field('string','Link or submit-button label.',{minLength:1,maxLength:120}),values:field('object','Fixed form values supplied by this choice; declared editable fields may override only their own keys.',{additionalProperties:true}),fields:field('array','Editable form fields; omitted for a simple link.',{maxItems:8,items:formField})},['label']);
export const actionCreate=object({transient:field('boolean','Allow eviction of this open convenience action when the bounded store is full; defaults to false for required user decisions.'),question:field('string','Question or explanation displayed above the action links.',{maxLength:4000}),choices:field('array','Exclusive actions in this group. One successful submission consumes the group.',{minItems:1,maxItems:8,items:choice}),steps,allowedCommands:field('array','Saved execution scope, intersected with the current caller permissions.',{uniqueItems:true,items:field('string','Allowed command name.')}),context:field('object','Bound private input context. Form values cannot replace this object.',{additionalProperties:true}),expiresInMs:field('integer','Validity duration; defaults to seven days.',{minimum:1000,maximum:2592000000})},['question','choices','steps']);
export function validateForm(choice,values={}) {
  if(!values || typeof values!=='object' || Array.isArray(values))throw Error('Invalid form values');
  const fields=choice.fields??[],known=new Set(fields.map(f=>f.name));
  for(const key of Object.keys(values))if(!known.has(key))throw Error('Unknown form field: '+key);
  const result={...structuredClone(choice.values??{})};
  for(const f of fields){const v=values[f.name];if(v===undefined || (f.type==='string' && typeof v==='string' && !v.trim())){if(f.required)throw Error('请填写：'+f.label);continue;}
    if(typeof v!==f.type || (f.type==='number' && (!Number.isFinite(v) || (f.minimum!==undefined&&v<f.minimum) || (f.maximum!==undefined&&v>f.maximum))))throw Error('Invalid value: '+f.label);
    if(f.type==='string' && v.length>(f.maxLength??4000))throw Error('内容过长：'+f.label);result[f.name]=v;
  }
  return result;
}
export const publicAction=record=>({id:record.id,question:record.question,status:record.status,error:record.error??'',expiresAt:record.expiresAt,choices:record.choices.map((c,i)=>({id:String(i),label:c.label,fields:c.fields??[],href:`overlay-action://${record.id}/${i}`}))});
