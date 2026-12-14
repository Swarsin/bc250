"""Local synthetic coding integration tests. Never executes model output."""
import json,urllib.request,sys,time,ast
from pathlib import Path
from compare import req,user,url
# Usage: coding-test.py LABEL [bare|pi]. 'pi' adds the instruction the Mac Pi launcher appends (orca-mac/launch).
SYSTEMS={'bare':'You are a coding assistant. Read the given file before answering.',
         'pi':'You are a coding assistant. Read the given file before answering. Use the provided tools for repository questions. '
              'Call read with the requested path, then wait for a real tool response. Never invent file contents, tool output, or placeholders.'}
system=SYSTEMS[sys.argv[2] if len(sys.argv)>2 else 'bare']
out=(Path('runs')/(sys.argv[1]+'-coding.jsonl')).open('x',buffering=1)
def record(name,obj):
    print(json.dumps({'name':name,**obj}),file=out)
    print(name,str(obj)[:400],flush=True)
def post(msgs,tools=None):
    data=dict(model='qwen4-35b-a3b',messages=msgs,temperature=0,max_tokens=256,
              chat_template_kwargs={'enable_thinking':False})
    if tools:data['tools']=tools
    t=time.monotonic()
    with urllib.request.urlopen(urllib.request.Request(url+'chat/completions',json.dumps(data).encode(),
            {'Content-Type':'application/json'}),timeout=60) as response:
        result=json.load(response)
    result['elapsed']=round(time.monotonic()-t,3)
    return result
codeprompt='Return ONLY Python code, no fences. Define stable_unique(items) for a list of hashable elements. Preserve the first appearance of each item. Do not modify the input. Use O(n) average time. Include three assert statements for empty, repeated and mixed inputs.'
r=req([user(codeprompt)],384)
try: ast.parse(r['answer']);r['syntax_ok']=True
except SyntaxError:r['syntax_ok']=False
record('code',r)
time.sleep(1)
msgs=[user('For this conversation my test branch is birch-72. Reply only OK.')]
r=post(msgs)
record('conversation1',r)
msgs+=[dict(role='assistant',content=r['choices'][0]['message']['content']),user('Which test branch did I specify? Only give the branch name.')]
record('conversation2',post(msgs))
time.sleep(1)
tools=[dict(type='function',function=dict(name='read',description='Read a project file',parameters={'type':'object','properties':{'path':{'type':'string'}},'required':['path']}))]
CASES=[('tool','Use read to inspect pyproject.toml and tell me only the project version. Do not guess.',
        'pyproject.toml','[project]\nname = "example"\nversion = "2.7.13"'),
       ('tool2','Which version of requests is pinned in requirements.txt? Answer with the version only.',
        'requirements.txt','numpy==2.3.1\nrequests==2.32.4\nrich==14.0.0')]
for name,question,path,content in CASES:
    msgs=[dict(role='system',content=system),user(question)]
    r=post(msgs,tools)
    record(name,r)
    m=r['choices'][0]['message']
    calls=m.get('tool_calls') or []
    if len(calls)==1 and calls[0]['function']['name']=='read' and json.loads(calls[0]['function']['arguments']).get('path','').lstrip('./')==path:
        msgs.extend([m,dict(role='tool',tool_call_id=calls[0]['id'],content=content)])
        record(name+'-result',post(msgs,tools))
    time.sleep(1)
# Tools offered but not needed: the model should answer directly.
record('no-tool',post([dict(role='system',content=system),user('What is 17 times 23? Answer with the number only.')],tools))
