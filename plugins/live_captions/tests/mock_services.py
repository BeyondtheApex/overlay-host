"""Loopback-only protocol fixture. Never contacts commercial services."""
import base64, hashlib, json, struct, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

class Handler(BaseHTTPRequestHandler):
    protocol_version='HTTP/1.1'
    def log_message(self,*args): pass
    def reply(self,value,status=200):
        data=json.dumps(value,ensure_ascii=False).encode();self.send_response(status);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(data)));self.end_headers()
        try:self.wfile.write(data)
        except (BrokenPipeError,ConnectionResetError,ConnectionAbortedError):pass
    def do_POST(self):
        raw=self.rfile.read(int(self.headers.get('Content-Length','0')))
        if self.path=='/slow':time.sleep(3);return self.reply({})
        if self.path=='/fail':return self.reply({'error':'fixture'},503)
        if self.headers.get('Authorization')!='Bearer test-key':return self.reply({'error':'auth'},401)
        if self.path=='/asr':
            assert b'RIFF' in raw and b'verbose_json' in raw
            segment_requested=b'\r\n\r\nsegment\r\n' in raw
            assert segment_requested == (b'test-no-smoothing' not in raw)
            out={'text':'我们明天发布。','words':[{'word':'我们','start':0,'end':.3},{'word':'明天发布。','start':.3,'end':.8}]}
            if b'test-no-segments' not in raw:out['segments']=[{'start':0,'end':.8,'text':out['text']}]
            return self.reply(out)
        if self.path=='/llm':
            body=json.loads(raw);item=json.loads(body['messages'][-1]['content']);out={'formatted_text':item['base_text'].rstrip('。')+'。','edits':[]}
            if body['model']=='context-test':
                assert item['mode']=='context' and item['context'][0]['text']=='讨论 KWin、Wayland、Xorg 的 Linux 桌面发布'
                assert 'CONTEXTUAL CORRECTION' in body['messages'][0]['content']
                assert 'Only propose corrections directly supported' not in body['messages'][0]['content']
                out={'formatted_text':item['base_text'],'edits':[{'before':'KD plus ma','after':'KDE Plasma','evidence':'context','reason':'根据 Linux 桌面上下文和发音'}]}
            return self.reply({'choices':[{'message':{'content':json.dumps(out,ensure_ascii=False)}}]})
        self.reply({},404)
    def send_ws(self,obj):
        body=json.dumps(obj,ensure_ascii=False).encode();n=len(body)
        header=bytes([0x81,n]) if n<126 else bytes([0x81,126])+struct.pack('!H',n)
        self.wfile.write(header+body);self.wfile.flush()
    def recv_ws(self):
        header=self.rfile.read(2)
        if len(header)!=2:return None,None
        op=header[0]&15;n=header[1]&127
        if n==126:n=struct.unpack('!H',self.rfile.read(2))[0]
        elif n==127:n=struct.unpack('!Q',self.rfile.read(8))[0]
        mask=self.rfile.read(4) if header[1]&128 else b'';data=self.rfile.read(n)
        if mask:data=bytes(b^mask[i%4] for i,b in enumerate(data))
        return op,data
    def do_GET(self):
        if self.path!='/ws':return self.reply({},404)
        if self.headers.get('Authorization')!='Bearer test-key':return self.reply({},401)
        accept=base64.b64encode(hashlib.sha1((self.headers['Sec-WebSocket-Key']+'258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest()).decode()
        self.send_response(101);self.send_header('Upgrade','websocket');self.send_header('Connection','Upgrade');self.send_header('Sec-WebSocket-Accept',accept);self.end_headers()
        samples=0;task='';rate=0;emitted=False;self.host_fixture=False
        try:
            while True:
                op,data=self.recv_ws()
                if op is None or op==8:break
                if op==2:samples+=len(data)//2
                elif op==1:
                    j=json.loads(data);action=j['header']['action'];task=j['header']['task_id']
                    if action=='run-task':
                        rate=j['payload']['parameters']['sample_rate'];assert rate==16000;self.host_fixture=j['payload']['model']=='host-fixture';assert len(task)==32
                        if j['payload']['model']=='test':assert j['payload']['parameters']['semantic_punctuation_enabled'] is True
                        if j['payload']['model']=='test-vad':assert 'semantic_punctuation_enabled' not in j['payload']['parameters']
                        self.send_ws({'header':{'event':'task-started','task_id':task}})
                    elif action=='finish-task':
                        assert samples>0
                        if not emitted:self.result(task,samples,rate)
                        self.send_ws({'header':{'event':'task-finished','task_id':task}});break
                if samples>=16000 and not emitted and not self.host_fixture:self.result(task,samples,rate);emitted=True
        except (BrokenPipeError,ConnectionResetError,ConnectionAbortedError):pass
        self.close_connection=True
    def result(self,task,samples,rate):
        if self.host_fixture:
            text='欢迎大家来体验达摩院推出的语音识别模型。'
            tokens=['欢迎大家','来体验','达摩院推出的','语音识别模型。'];end=1000*samples/rate
            words=[{'text':w,'begin_time':end*i/4,'end_time':end*(i+1)/4} for i,w in enumerate(tokens)]
            self.send_ws({'header':{'event':'result-generated','task_id':task},'payload':{'output':{'sentence':{'begin_time':0,'end_time':end,'sentence_end':True,'text':text,'words':words}}}})
            return
        self.send_ws({'header':{'event':'result-generated','task_id':task},'payload':{'output':{'sentence':{'begin_time':0,'end_time':min(1800,1000*samples/rate),'sentence_end':True,'text':'我们明天发布。','words':[{'text':'我们','begin_time':0,'end_time':300},{'text':'明天发布','punctuation':'。','begin_time':300,'end_time':min(1800,1000*samples/rate)}]}}}})

if __name__=='__main__':
    import argparse
    parser=argparse.ArgumentParser();parser.add_argument('--port',type=int,default=43219);args=parser.parse_args()
    server=ThreadingHTTPServer(('127.0.0.1',args.port),Handler);print('READY',server.server_port,flush=True);server.serve_forever()
