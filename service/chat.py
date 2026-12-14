"""A streaming CLI for Qwen4. Keeps history in this process only."""
import json,sys,urllib.request,urllib.error,time,os
from pathlib import Path
root=os.getenv('BC250_URL','http://127.0.0.1:8000/v1').rstrip('/')
if root not in ('http://127.0.0.1:8000/v1','http://127.0.0.1:18081/v1'):
    sys.exit('Use the local server or its SSH tunnel.')
history=[]
think=False
def chat(prompt):
    msgs=history+[{'role':'user','content':prompt}]
    body={'model':'qwen4-35b-a3b','messages':msgs,'max_tokens':2048,'temperature':0,
          'stream':True,'stream_options':{'include_usage':True},'chat_template_kwargs':{'enable_thinking':think}}
    if think: body['reasoning_effort']='low'
    req=urllib.request.Request(root+'/chat/completions',json.dumps(body).encode(),{'Content-Type':'application/json'})
    start=time.monotonic()
    pieces=[]; usage={}; first=None; reason=None
    with urllib.request.urlopen(req, timeout=180) as r:
        for line in r:
            if not line.startswith(b'data:'):continue
            data=line[5:].strip()
            if data==b'[DONE]': break
            entry=json.loads(data)
            if 'error' in entry: raise ValueError(str(entry['error']))
            usage=entry.get('usage') or usage
            if not entry.get('choices'):continue
            choice=entry['choices'][0]
            reason=choice.get('finish_reason') or reason
            part=choice.get('delta',{}).get('content') or ''
            if part:
                if first is None:first=time.monotonic()
                # Keep shell control sequences out of the user's terminal.
                print(''.join(c for c in part if c.isprintable() or c in '\n\t'),end='',flush=True)
                pieces.append(part)
    print()
    if pieces: history[:]=msgs+[{'role':'assistant','content':''.join(pieces)}]
    if reason=='length':print('Output limit reached. Ask to continue or use /new.',file=sys.stderr)
    if not pieces: print('No visible answer. Try /think to change reasoning mode or /new.',file=sys.stderr)
    if sys.stdin.isatty() and first and usage:
        print(f"  {usage.get('total_tokens','?')} tokens used · first text {first-start:.2f}s · total {time.monotonic()-start:.2f}s",file=sys.stderr)
def main():
    global think
    if len(sys.argv)>1:
        chat(' '.join(sys.argv[1:]))
        return
    print('Qwen4 on BC-250    /new clears history    /think toggles reasoning    /quit exits')
    while True:
        try: s=input('You > ').strip()
        except EOFError: break
        if not s:continue
        if s=='/quit':break
        if s=='/new': history.clear(); continue
        if s=='/think':
            think=not think
            print('Reasoning', 'on' if think else 'off')
            continue
        try:chat(s)
        except urllib.error.HTTPError as e:print(e.read().decode(errors='replace')[:400],file=sys.stderr)
if __name__=='__main__':
    try: main()
    except urllib.error.HTTPError as e:sys.exit(e.read().decode(errors='replace')[:400])
    except (OSError,ValueError) as e:sys.exit(f'{e}. Check the model server or SSH tunnel.')
    except KeyboardInterrupt: print()
