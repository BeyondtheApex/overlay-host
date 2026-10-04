import {marked} from 'marked';
self.onmessage=({data})=>{try{self.postMessage({...data,html:marked.parse(data.source,{gfm:true,breaks:false})});}catch(error){self.postMessage({...data,error:error.message});}};
