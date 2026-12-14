"""Add/remove an optional Limine test entry without modifying normal entries."""
import hashlib, os, re, sys, tempfile
from pathlib import Path

start = b'# BEGIN BC250 Q36 trial\n'
end = b'# END BC250 Q36 trial\n'
options = b'amdgpu.gttsize=14750 ttm.pages_limit=3959290 ttm.page_pool_size=3959290'

def require(ok, reason):
    if not ok:
        raise SystemExit(reason)

def update(conf, running, action):
    if action == 'remove':
        require(conf.count(start)==conf.count(end)==1 and conf.endswith(end),
                'No unique trial at end of file. Leaving menu alone.')
        return conf.split(start)[0]
    require(start not in conf and end not in conf and b'/BC250 LLM test' not in conf,
            'Trial already present. Leaving menu alone.')
    require(conf.endswith(b'\n') and b'\r' not in conf, 'Unexpected menu format.')
    require(b'maxcpus=3' in running.split() and not re.search(rb'ttm\.|amdgpu.gttsize|bc250log=', running),
            'Unexpected current command line.')
    rejected=[]
    for block in re.split(rb'(?m)^(?=[ \t]*/)',conf):
        block=block.lstrip(b' \t')
        if not block or block.splitlines()[0].strip()!=b'//linux-cachyos':
            continue
        lines=block.splitlines(keepends=True)[1:]
        title=block.splitlines()[0].strip().decode(errors='replace')
        # Keep each nested entry separate even when Limine indents the title.
        body=b''.join(line for line in lines if line.strip() and not line.strip().startswith((b'#',b'comment:')))
        if re.search(rb'(?i)fallback|snapshot|diagnostic|bc250-diag',block.splitlines()[0]+b'\n'+body):
            continue
        if not re.search(rb'(?im)^[ \t]*protocol:[ \t]*linux[ \t]*$',body):
            continue
        reasons=[]
        if not re.search(rb'(?im)^[ \t]*(?:kernel_)?path:.*vmlinuz',body):
            reasons.append('unrecognised kernel path')
        if not re.search(rb'(?im)^[ \t]*module_path:.*initramfs',body):
            reasons.append('unrecognised initramfs path')
        matches=[i for i,line in enumerate(lines) if re.match(rb'(?i)^[ \t]*(?:kernel_)?cmdline:',line)]
        if len(matches)!=1:
            reasons.append(f'{len(matches)} command lines')
        else:
            i=matches[0]
            if lines[i].split(b':',1)[1].split()!=running.split():
                reasons.append('kernel arguments differ from running system')
        if reasons:
            rejected.append(title+' - '+', '.join(reasons))
            continue
        lines[i]=lines[i].rstrip()+b' '+options+b'\n'
        body=b''.join(line for line in lines if line.strip() and not line.strip().startswith((b'#',b'comment:')))
        keys=sorted(line.split(b':',1)[0].strip().lower() for line in body.splitlines())
        require(keys==[b'cmdline',b'module_path',b'path',b'protocol'], 'Unexpected directives in the selected entry.')
        kernel=Path('/usr/lib/modules')/os.uname().release/'vmlinuz'
        digest=hashlib.blake2b(kernel.read_bytes()).hexdigest().encode()
        require(b'/linux-cachyos/vmlinuz#'+digest+b'\n' in body, 'Running kernel file differs from menu.')
        require(not re.search(rb'(?im)^\s*(?:id|entry_id):',body), 'Unique entry identifier requires review.')
        return conf+start+b'/BC250 LLM test\n'+body+end
    raise SystemExit('No matching normal Linux entry. No changes made.\n'+
                     ('\n'.join(rejected[:5]) or 'No eligible Linux blocks found.'))

def main():
    require(len(sys.argv)==2 and sys.argv[1] in ('add','remove','preview'), 'Use preview, add or remove.')
    path=Path('/boot/limine.conf')
    require(os.path.ismount('/boot') and path.is_file() and not path.is_symlink(), 'Check /boot mount.')
    old=path.read_bytes()
    new=update(old,Path('/proc/cmdline').read_bytes().strip(),sys.argv[1])
    if sys.argv[1]!='remove':
        for name in (b'initramfs',b'vmlinuz'):
            pattern=rb'boot\(\):/([0-9a-f]{32}/linux-cachyos/'+name+rb')#([0-9a-f]{128})\n'
            match=re.search(pattern,new[len(old):])
            require(match,'Unexpected kernel or initramfs path.')
            target=path.parent/match[1].decode()
            with target.open('rb') as f:
                require(hashlib.file_digest(f,'blake2b').hexdigest().encode()==match[2],
                        'Boot image hash mismatch. No menu change.')
    if sys.argv[1]=='preview':
        print(new[len(old):].decode())
        return
    require(os.geteuid()==0, 'Run with sudo.')
    with tempfile.NamedTemporaryFile(dir='/boot',prefix='limine-backup-q36-',delete=False) as f:
        f.write(old)
        f.flush()
        os.fsync(f.fileno())
        print('Backup:',f.name)
    require(Path(f.name).read_bytes()==old,'Backup mismatch.')
    with tempfile.NamedTemporaryFile(dir='/boot',prefix='.q36-',delete=False) as t:
        t.write(new)
        t.flush()
        os.fsync(t.fileno())
    require(Path(t.name).read_bytes()==new and path.read_bytes()==old,'Menu changed during preparation. Aborting.')
    os.replace(t.name,path)
    os.sync()
    require(path.read_bytes()==new,'Readback mismatch. Check backup before rebooting.')
    print('Optional BC250 LLM test entry', 'added.' if sys.argv[1]=='add' else 'removed.')
if __name__=='__main__':
    main()
