from compare import req,user
import json,sys,time
with open('runs/'+sys.argv[1]+'-replay.jsonl','x') as f:
    records='\n'.join(f'project_{i}: branch=task-{i*7}, owner=team-{i%7}' for i in range(160))
    h=[user('Read this project list and reply ONLY with the branch name of project_36.\n'+records)]
    first=req(h,40)
    print(first,flush=True)
    print(json.dumps(first),file=f)
    time.sleep(1)
    h.extend([{'role':'assistant','content':first['answer']},user('Which team owns project_112? Reply with just the team name.')])
    second=req(h,40)
    print(second)
    print(json.dumps(second),file=f)
