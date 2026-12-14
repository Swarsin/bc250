"""Repeatable localhost API measurements. Uses only synthetic prompts."""
from pathlib import Path
import json,time,sys,urllib.request,statistics
url='http://127.0.0.1:8000/v1/'
def req(messages,n=128,timeout=60,**extra):
    data=dict(model='qwen4-35b-a3b',messages=messages,temperature=0,max_tokens=n,stream=True,
              stream_options={'include_usage':True},chat_template_kwargs={'enable_thinking':False})
    data.update(extra)
    request=urllib.request.Request(url+'chat/completions',json.dumps(data).encode(),{'Content-Type':'application/json'})
    start=time.monotonic()
    first=None; last=None; answer=''; usage={}; reason=''
    with urllib.request.urlopen(request,timeout=timeout) as r:
        for line in r:
            if not line.startswith(b'data:'): continue
            payload=line[5:].strip()
            if payload==b'[DONE]': break
            msg=json.loads(payload)
            if msg.get('usage'):usage=msg['usage']
            if not msg.get('choices'): continue
            choice=msg['choices'][0]
            if choice.get('finish_reason'): reason=choice['finish_reason']
            text=choice.get('delta',{}).get('content')
            if text:
                last=time.monotonic()
                if first is None:first=last
                answer+=text
    end=time.monotonic()
    if not first or not usage: raise ValueError((answer,usage,reason))
    count=usage['completion_tokens']
    return dict(ttft=round(first-start,4),elapsed=round(end-start,4),rate=round((count-1)/(end-first),2) if count>1 else 0,
                count=count,usage=usage,answer=answer,finish=reason)
def user(s):return {'role':'user','content':s}
tests={
 'warm':'What is 19 times 23? Reply with only the number.',
 'code':'Write a Python function unique_in_order(items) that removes duplicate hashable elements while preserving order. Include a small example and briefly explain time complexity.',
 'email':'Write a friendly 90-word email to a colleague asking to move a meeting from Tuesday to Thursday, mention a project deadline and suggest two specific times.',
 'explain':'Explain what an SSD cache does to someone new to computing. Give an example where it helps and one where it does not. Use about 100 words.',
 'lookup':'Read these records. '+''.join(f'Box {i} stores {i*3+4} pens. ' for i in range(1,65))+'How many pens are in boxes 12 and 47 combined? Give both quantities, then add them.',
}
if __name__=='__main__':
    out=Path('runs')/(sys.argv[1]+'.jsonl')
    with out.open('x',buffering=1) as f:
        for i in range(2):
            for key,prompt in tests.items():
                if key=='warm' and i:continue
                r=req([user(prompt)])
                r.update(key=key,repeat=i)
                print(json.dumps(r),file=f)
                print(key,i,r['ttft'],r['elapsed'],r['rate'],r['count'],r['answer'][:60],flush=True)
                time.sleep(1)
