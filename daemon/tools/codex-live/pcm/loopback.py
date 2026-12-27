"""Two independent localhost processes. No accounts, microphone, recording or external peers."""
import asyncio, json, os, sys, struct, math, base64, time
from pathlib import Path
bin_path = sys.argv[1] if len(sys.argv)>1 else 'bin/rt-pcm-darwin-arm64'
jitter = '--jitter' in sys.argv
frames = 240 if jitter else 100

class Client:
    def __init__(self):
        self.open = asyncio.Event()
        self.data = asyncio.Queue()
        self.samples = []
        self.lengths = []
        self.errors = []
        self.connected = False
    async def start(self):
        self.p = await asyncio.create_subprocess_exec(bin_path, stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, limit=1200000)
        self.reader = asyncio.create_task(self.read())
    async def read(self):
        while line := await self.p.stdout.readline():
            m = json.loads(line)
            t = m['type']
            if t=='pcm':
                audio = base64.b64decode(m['audio'],validate=True)
                self.lengths.append(len(audio)//2)
                self.samples.extend(struct.unpack(f'<{len(audio)//2}h', audio))
            elif t=='state':
                if m['state']=='connected': self.connected=True
            elif t=='open':
                assert m['label']=='oai-events'
                self.open.set()
            elif t=='error':
                self.errors.append(m['code'])
            elif t!='channel_closed':self.data.put_nowait(m)
    async def put(self,cmd,**extras):
        self.p.stdin.write((json.dumps(dict(cmd=cmd,**extras),ensure_ascii=False)+'\n').encode())
        await self.p.stdin.drain()
    async def expect(self,t):
        obj=await asyncio.wait_for(self.data.get(),5)
        assert obj['type']==t,(t,obj['type'])
        return obj
    async def close(self):
        if self.p.returncode is None:
            await self.put("close")
            try:await asyncio.wait_for(self.p.wait(),3)
            except asyncio.TimeoutError:
                self.p.kill()
                await self.p.wait()
                raise
        await self.reader
        assert self.p.returncode==0
        assert self.errors==[],self.errors

def inspect(sdp):
    lines=sdp.splitlines()
    addresses=[l.split()[4]for l in lines if l.startswith('a=candidate:')]
    assert addresses and set(addresses)=={'127.0.0.1'}
    assert any('opus/48000/2' in l for l in lines)
    assert sum(l.startswith('m=audio ') for l in lines)==1
    assert sum(l.startswith('m=application ') for l in lines)==1
    assert not any(l.startswith('m=video ') for l in lines)
def frame(i,hz):
    return base64.b64encode(struct.pack('<320h',*(int(9000*math.sin(2*math.pi*hz*(i*320+n)/16000)) for n in range(320)))).decode()
def magnitude(buf,hz):
    w=2*math.pi*hz/24000
    return 2*abs(sum(s*complex(math.cos(w*i),math.sin(w*i)) for i,s in enumerate(buf)))/len(buf)
async def test():
    a,b=Client(),Client()
    await asyncio.gather(a.start(),b.start())
    try:
        await a.put('offer')
        offer=(await a.expect('offer'))['sdp'];inspect(offer)
        await b.put('accept',sdp=offer)
        answer=(await b.expect('answer'))['sdp'];inspect(answer)
        await a.put('answer',sdp=answer)
        await asyncio.wait_for(asyncio.gather(a.open.wait(),b.open.wait()),8)
        print('PASS two UDP4 loopback SDP peers, only 127.0.0.1 candidates, oai-events open',flush=True)
        for sender,receiver in ((a,b),(b,a)):
            for idx in range(3):
                event={'type':'test.synthetic','item':{'text':'Замер №'+str(idx)},'seq':idx}
                await sender.put('event',event=event)
                assert (await receiver.expect('event'))['event']==event
        print('PASS ordered UTF-8 data both ways')
        await asyncio.sleep(.26)
        assert all(c.connected and len(c.lengths)>=6 and max(map(abs,c.samples))<100 for c in (a,b))
        starts=[len(c.samples) for c in (a,b)]
        start=time.monotonic()+.040
        for i in range(frames):
            j = [.012,-.012,.008,-.008,.000,-.010,.010][i%7] if jitter else 0
            await asyncio.sleep(max(0,start+i*.020+j-time.monotonic()))
            await a.put('pcm',audio=frame(i,650))
            await b.put('pcm',audio=frame(i,950))
        await asyncio.sleep(.55)
        for c,off,hz in ((a,starts[0],950),(b,starts[1],650)):
            assert set(c.lengths)=={480},set(c.lengths)
            buf=c.samples[off+4800:off+33600]
            assert len(buf)==28800
            powers={f:round(magnitude(buf,f)) for f in [650,950,1450,450]}
            assert powers[hz]>1200 and powers[hz]>4*max(v for k,v in powers.items()if k!=hz),powers
            assert max(map(abs,c.samples[-2400:]))<200
            await c.put("stats")
            stats=(await c.expect('stats'))['stats']
            assert stats['received']>frames and stats['sent']>frames and stats['silence']>20,stats
            assert stats['dropped']==stats['lost']==stats['late']==stats['queued']==0,stats
            assert stats['input']==stats['sent']-stats['silence']==frames and stats['bursts']==1,stats
            print('PASS PCM16k mono → Opus/48k RTP → PCM24k mono, expected',hz,'Hz, peak',powers[hz], '480 samples/packet',stats)
    finally:
        await asyncio.gather(a.close(),b.close())
asyncio.run(test())
