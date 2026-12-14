// Run 3: core 3 fails only with BOTH threads busy (cold boot, first reboot after unlock).
// Measure the failure rate, catch the faulting instruction, and try fixes in the same boot.
#define main diag1_main
#include "diag.c"
#undef main
#include <sys/resource.h>

typedef struct { int kind; u32 cpus,keep; int secs,ps,cpboff,opoff,stibp,trace; char title[72]; char argv[160]; } step_t; // kind 0 cmd, 2 info, 3 msr, 4 units+noise
static step_t S[64]; static int ns; static u8 verdict[64];
#define C3A (1u<<6)
#define C3B (1u<<7)
#define C7A (1u<<14)
#define C7B (1u<<15)
#define ALL 0xffffu
static const char*CPUALL="/usr/bin/stress-ng --cpu 1 --cpu-method all --verify --metrics-brief -t %ds";
static void cmdx(u32 cpus,u32 keep,int secs,int ps,int cpboff,int opoff,int stibp,int trace,const char*title,const char*argv){ step_t*s=&S[ns++]; *s=(step_t){0,cpus,keep,sim?(secs>3?3:secs):secs,ps,cpboff,opoff,stibp,trace}; snprintf(s->title,sizeof s->title,"%s",title); snprintf(s->argv,sizeof s->argv,"%s",argv); }
static void unoise(int cpu,int noise){ step_t*s=&S[ns++]; *s=(step_t){4,1u<<cpu,1u<<noise}; snprintf(s->title,sizeof s->title,"unit tests on cpu%d while cpu%d runs stress-ng",cpu,noise); }
static void plan(void){
  S[ns++]=(step_t){.kind=2,.title="info"}; S[ns++]=(step_t){.kind=3,.title="msr compare"};
  if(sim){ cmdx(C3A,0,3,-1,0,0,0,1,"SIM: forked child segfaults (traced)","/init segvfork %d"); cmdx(C3A,0,3,-1,0,0,0,0,"SIM: forked child segfaults (not traced)","/init segvfork %d"); }
  cmdx(C7A|C7B,0,60,-1,0,0,0,1,"control: core 7 both threads, stock",CPUALL);
  cmdx(C3A|C3B,0,120,-1,0,0,0,1,"CORE 3 both threads, stock",CPUALL);
  cmdx(C3A|C3B,0,60,-1,0,0,0,0,"CORE 3 both threads, stock, no tracer",CPUALL);
  cmdx(C3A,C3B,90,-1,0,0,0,1,"core 3: cpu6 busy, cpu7 online+idle",CPUALL);
  cmdx(C3B,C3A,60,-1,0,0,0,1,"core 3: cpu7 busy, cpu6 online+idle",CPUALL);
  cmdx(C3A|C3B,0,150,-1,1,0,0,1,"FIX? core 3 both threads, boost off 3200",CPUALL);
  cmdx(C3A|C3B,0,150,1,1,0,0,1,"FIX? core 3 both threads, P1 2550 MHz",CPUALL);
  cmdx(C3A|C3B,0,60,5,1,0,0,1,"FIX? core 3 both threads, P5 1600 MHz",CPUALL);
  cmdx(C3A|C3B,0,60,-1,0,0,0,1,"CORE 3 both threads, stock (mid check)",CPUALL);
  cmdx(C3A|C3B,0,120,-1,0,1,0,1,"FIX? core 3 both threads, op cache off",CPUALL);
  cmdx(C3A|C3B,0,120,-1,0,0,1,1,"FIX? core 3 both threads, STIBP on",CPUALL);
  unoise(6,7); unoise(7,6);
  cmdx(C3A|C3B,0,120,-1,0,0,0,1,"CORE 3 both threads, stock (end check)",CPUALL);
  cmdx(ALL,0,120,-1,0,0,0,1,"ALL 16 threads, stock",CPUALL);
}

// ---------------------------------------------------------------- supervisor: runs stress-ng on one cpu
// restarts it after a failure until the time is up, and (traced) records the exact faulting state
static int flog=-1;
static void FP(const char*f,...){ char b[1024]; va_list a; va_start(a,f); int n=vsnprintf(b,sizeof b,f,a); va_end(a); if(n>(int)sizeof b-1)n=sizeof b-1; if(flog>=0&&n>0) (void)!write(flog,b,n); }
static void dumpfault(pid_t p,int sig,const siginfo_t*si,double t){
  struct user_regs_struct r; memset(&r,0,sizeof r); ptrace(PTRACE_GETREGS,p,0,&r);
  char f[64]; static char b[4096]; char comm[32]="?"; int oncpu=-1; snprintf(f,sizeof f,"/proc/%d/stat",p);
  if(rdfile(f,b,sizeof b)>0){ char*o=strchr(b,'('),*q=strrchr(b,')'); if(o&&q&&q>o){ snprintf(comm,sizeof comm,"%.*s",(int)(q-o-1),o+1); int k=0; for(char*s=strtok(q+2," ");s;s=strtok(0," ")) if(++k==37){ oncpu=atoi(s); break; } } }
  FP("  FAULT t=%.2fs pid=%d %s on cpu%d sig=%d(%s) si_code=%d si_addr=%p\n",t,p,comm,oncpu,sig,strsignal(sig),si->si_code,si->si_addr);
  FP("    rip=%016llx rsp=%016llx rbp=%016llx rfl=%08llx fs_base=%llx\n",r.rip,r.rsp,r.rbp,r.eflags,r.fs_base);
  FP("    rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx rsi=%016llx rdi=%016llx\n",r.rax,r.rbx,r.rcx,r.rdx,r.rsi,r.rdi);
  FP("    r8 =%016llx r9 =%016llx r10=%016llx r11=%016llx r12=%016llx r13=%016llx r14=%016llx r15=%016llx\n",r.r8,r.r9,r.r10,r.r11,r.r12,r.r13,r.r14,r.r15);
  FP("    code:"); for(int i=0;i<8;i++){ errno=0; long w=ptrace(PTRACE_PEEKTEXT,p,(void*)(r.rip-32+8*i),0); for(int k=0;k<8;k++) FP("%s%02x",i*8+k==32?" <":" ",errno?0xEE:(unsigned)((u64)w>>(8*k)&0xff)); } FP("\n");
  FP("    stack:"); for(int i=0;i<12;i++){ errno=0; long w=ptrace(PTRACE_PEEKDATA,p,(void*)(r.rsp+8*i),0); FP(" %lx",errno?0xEEEEl:w); } FP("\n");
  struct user_fpregs_struct fp; if(!ptrace(PTRACE_GETFPREGS,p,0,&fp)){ FP("    xmm0-3:"); for(int i=0;i<16;i++) FP("%s%08x",i%4?"":" ",fp.xmm_space[i^3]); FP(" mxcsr=%x\n",fp.mxcsr); }
  snprintf(f,sizeof f,"/proc/%d/maps",p); static char m[131072]; if(rdfile(f,m,sizeof m)>0){ int first=1; for(char*l=strtok(m,"\n");l;l=strtok(0,"\n")){ unsigned long lo,hi,off; if(sscanf(l,"%lx-%lx %*s %lx",&lo,&hi,&off)!=3)continue;
      int hit=(r.rip>=lo&&r.rip<hi)||((u64)si->si_addr>=lo&&(u64)si->si_addr<hi&&si->si_addr)||(r.rsp>=lo&&r.rsp<hi); if(hit||(first&&strstr(l,"stress-ng"))){ FP("    map: %s%s\n",l,(r.rip>=lo&&r.rip<hi)?"   <- rip":""); if(strstr(l,"stress-ng"))first=0; } } }
}
static int supervise(int cpu,const char*cmd,int secs,int trace){
  prctl(PR_SET_CHILD_SUBREAPER,1); signal(SIGPIPE,SIG_IGN);
  double t0=now(); int fails=0,runs=0,nrec=0;
  while(now()-t0<secs-0.5){
    int left=(int)(secs-(now()-t0)+0.5); if(left<1)left=1; char a[256]; snprintf(a,sizeof a,cmd,left); char*v[64]; int n=0; for(char*q=strtok(a," ");q&&n<63;q=strtok(0," "))v[n++]=q; v[n]=0;
    double ts=now(); pid_t gc=fork(); if(!gc){ if(trace) ptrace(PTRACE_TRACEME,0,0,0); pin(0,cpu); if(chdir("/tmp")){} char*env[]={"PATH=/usr/bin","HOME=/tmp","LC_ALL=C",0}; execve(v[0],v,env); _exit(127); }
    runs++; int opts=0,st,mainst=-1;
    for(;;){ pid_t w=waitpid(-1,&st,__WALL); if(w<0){ if(errno==EINTR)continue; break; }
      if(WIFEXITED(st)||WIFSIGNALED(st)){ if(w==gc)mainst=st; continue; }
      if(!WIFSTOPPED(st))continue; int sig=WSTOPSIG(st);
      if(st>>16){ ptrace(PTRACE_CONT,w,0,0); continue; }
      if(sig==SIGTRAP&&w==gc&&!opts){ ptrace(PTRACE_SETOPTIONS,w,0,PTRACE_O_TRACEFORK|PTRACE_O_TRACEVFORK|PTRACE_O_TRACECLONE|PTRACE_O_EXITKILL); opts=1; ptrace(PTRACE_CONT,w,0,0); continue; }
      if(sig==SIGSTOP){ ptrace(PTRACE_CONT,w,0,0); continue; }
      if(sig==SIGSEGV||sig==SIGBUS||sig==SIGILL||sig==SIGFPE||sig==SIGTRAP){ siginfo_t si; memset(&si,0,sizeof si); ptrace(PTRACE_GETSIGINFO,w,0,&si); if(si.si_code>0){ if(nrec++<6) dumpfault(w,sig,&si,now()-t0); else if(nrec<=40) FP("  FAULT t=%.2fs pid=%d sig=%d si_code=%d si_addr=%p (details skipped)\n",now()-t0,w,sig,si.si_code,si.si_addr); } }
      ptrace(PTRACE_CONT,w,0,sig); }
    int bad= mainst==-1||!WIFEXITED(mainst)||WEXITSTATUS(mainst)!=0;
    if(bad){ fails++; FP("  run %d FAILED at %.2fs (started %.2fs): %s %d\n",runs,now()-t0,ts-t0,mainst!=-1&&WIFSIGNALED(mainst)?"signal":"exit",mainst==-1?-1:WIFSIGNALED(mainst)?WTERMSIG(mainst):WEXITSTATUS(mainst)); }
    else break;
    if(fails>=40)break; if(now()-ts<0.5)usleep(200000);
  }
  FP("  SUMMARY cpu%d fails=%d runs=%d faults=%d over %.1fs\n",cpu,fails,runs,nrec,now()-t0);
  return fails>100?100:fails;
}
static pid_t spawn_sup(int c,const char*cmd,int secs,int trace){ pid_t p=fork(); if(p) return p;
  setpgid(0,0); char f[40]; snprintf(f,sizeof f,"/tmp/o%d",c); int o=open(f,O_CREAT|O_TRUNC|O_WRONLY|O_APPEND,0644); dup2(o,1); dup2(o,2); snprintf(f,sizeof f,"/tmp/f%d",c); flog=open(f,O_CREAT|O_TRUNC|O_WRONLY|O_APPEND,0644);
  pin(0,0); _exit(supervise(c,cmd,secs,trace)); }

// ---------------------------------------------------------------- per-core settings for core 3, always restored
static u64 b_hwcr[16],b_ic[16],b_spec[16]; static int b_ok[16];
static void clk(step_t*s,int apply){ if(!(s->ps>=0||s->cpboff||s->opoff||s->stibp))return;
  for(int u=6;u<8;u++){ if(!is_online(u))continue; if(!b_ok[u]){ rdmsr(u,0xC0010015,&b_hwcr[u]); rdmsr(u,0xC0011021,&b_ic[u]); rdmsr(u,0x48,&b_spec[u]); b_ok[u]=1; }
    if(apply){ wrmsr(u,0xC0010015,s->cpboff?b_hwcr[u]|(1ull<<25):b_hwcr[u]); wrmsr(u,0xC0011021,s->opoff?b_ic[u]|(1ull<<5):b_ic[u]); if(s->stibp) wrmsr(u,0x48,b_spec[u]|2); wrmsr(u,0xC0010062,s->ps<0?0:s->ps);
      u64 h=0,i=0,sp=0,ps=0; rdmsr(u,0xC0010015,&h); rdmsr(u,0xC0011021,&i); rdmsr(u,0x48,&sp); rdmsr(u,0xC0010062,&ps); L("   cpu%d set: hwcr=%lx ic_cfg=%lx spec_ctrl=%lx pstate_ctl=%lu\n",u,h,i,sp,ps); }
    else { if(s->stibp){ u64 v=0; rdmsr(u,0x48,&v); L("   cpu%d spec_ctrl at end = %lx (STIBP %s)\n",u,v,v&2?"stayed on":"WAS CLEARED"); wrmsr(u,0x48,b_spec[u]); } wrmsr(u,0xC0010015,b_hwcr[u]); wrmsr(u,0xC0011021,b_ic[u]); wrmsr(u,0xC0010062,0); } } }
static u64 last83[16];
static void watch83(void){ int cs[]={0,6,14}; for(int k=0;k<3;k++){ int c=cs[k]; u64 v=0; if(!is_online(c)||rdmsr(c,0xC0011083,&v))continue; if(v!=last83[c]){ L("   msr c0011083 cpu%d = %016lx%s\n",c,v,last83[c]?"  (CHANGED)":""); last83[c]=v; } } }

static void showfile(const char*f,int maxl){ static char b[65536]; if(rdfile(f,b,sizeof b)<=0)return; int n=0; for(char*q=strtok(b,"\n");q;q=strtok(0,"\n")) if(n++<maxl) Q("%s\n",q); if(n>maxl) Q("   (+%d more lines)\n",n-maxl); }
static void tail(const char*f,int lines){ static char b[65536]; int n=rdfile(f,b,sizeof b); if(n<=0)return; char*p=b+n; while(p>b&&lines){ if(*--p=='\n')lines--; } if(*p=='\n')p++; for(char*q=strtok(p,"\n");q;q=strtok(0,"\n")) Q("     | %s\n",q); }
static void reap(void){ int w; while(waitpid(-1,&w,WNOHANG)>0); }
static void online_only(u32 on){ for(int c=0;c<16;c++){ if(on>>c&1) set_online(c,1); else if(c>=1&&c!=2&&c!=4) set_online(c,0); } }
static int runcmd(int si){ step_t*s=&S[si]; pid_t pid[16]={0}; int st_[16]={0},left=0; pin(0,0);
  online_only(s->cpus|s->keep); for(int c=0;c<16;c++) if((s->cpus>>c&1)&&!is_online(c)){ L("   cpu%d could not be brought online\n",c); s->cpus&=~(1u<<c); }
  clk(s,1); watch83(); u64 a0[16]={0},m0[16]={0}; for(int c=0;c<16;c++) if(s->cpus>>c&1){ rdmsr(c,0xE8,&a0[c]); rdmsr(c,0xE7,&m0[c]); }
  for(int c=0;c<16;c++) if(s->cpus>>c&1){ pid[c]=spawn_sup(c,s->argv,s->secs,s->trace); left++; }
  double t0=now(),lim=s->secs+40;
  while(left&&now()-t0<lim){ int w; pid_t p=waitpid(-1,&w,WNOHANG); if(p>0){ for(int c=0;c<16;c++) if(pid[c]==p){ pid[c]=0; st_[c]=WIFEXITED(w)?WEXITSTATUS(w):200; left--; } } else usleep(5000); }
  if(left){ for(int c=0;c<16;c++) if(pid[c]){ L("   cpu%d supervisor TIMED OUT\n",c); st_[c]=200; kill(-pid[c],SIGKILL);} usleep(500000); reap(); }
  char mhz[96]=""; for(int c=6;c<16;c+=8) for(int k=0;k<2;k++){ int u=c+k; if(!(s->cpus>>u&1))continue; u64 a1=0,m1=0; rdmsr(u,0xE8,&a1); rdmsr(u,0xE7,&m1); char t[24]; snprintf(t,sizeof t," cpu%d %.0fMHz",u,m1>m0[u]?(double)(a1-a0[u])/(m1-m0[u])*tsc_hz/1e6:0); strcat(mhz,t); }
  clk(s,0); watch83(); for(int c=6;c<8;c++) if(is_online(c)) mca_scan(c,1,s->title);
  char fl[160]=""; int tot=0; for(int c=0;c<16;c++) if(s->cpus>>c&1){ char f[40]; snprintf(f,sizeof f,"/tmp/f%d",c); if(st_[c]){ tot+=st_[c]; char t[24]; snprintf(t,sizeof t," cpu%d:%d",c,st_[c]); if(strlen(fl)<140)strcat(fl,t); showfile(f,60); static char b[8]; (void)b; char o[40]; snprintf(o,sizeof o,"/tmp/o%d",c); static char ff[65536]; if(rdfile(f,ff,sizeof ff)>0&&!strstr(ff,"FAULT")) tail(o,15); } }
  L("%-46s %-4s %5.0fs fails=%d%s |%s %.0fC %ldmV\n",s->title,tot?"FAIL":"ok",now()-t0,tot,fl,mhz,tctl(),(long)smu_q3(0x36,0)); reap(); return tot?2:1; }
static int rununits(int si){ step_t*s=&S[si]; int cpu=__builtin_ctz(s->cpus),nz=__builtin_ctz(s->keep),bad=0; online_only(s->cpus|s->keep); watch83();
  pid_t np=spawn_sup(nz,CPUALL,sim?60:900,1); usleep(500000);
  for(int t=0;t<NT;t++){ res_t r=runtest(t,cpu,sim?0.1:1.5,0); int m=r.hung?0:mca_scan(cpu,1,T[t].name); int b=r.hung||r.exc||r.errors; bad+=b; L("  unit %-10s cpu%-2d %-10s blocks=%-8lu errs=%lu exc=%d mca=%d %.0fMHz\n",T[t].name,cpu,r.hung?"HUNG":r.exc?"EXCEPTION":r.errors?"WRONG":"ok",r.blocks,r.errors,r.exc,m,r.mhz); if(r.hung)break; }
  kill(-np,SIGKILL); int w; waitpid(np,&w,0); reap(); char f[40]; snprintf(f,sizeof f,"/tmp/f%d",nz); static char b[65536]; int nf=0; if(rdfile(f,b,sizeof b)>0) for(char*q=b;(q=strstr(q,"FAULT"));q++)nf++;
  if(nf) showfile(f,60); L("%-46s %-4s units bad=%d, stress-ng on cpu%d faults=%d\n",s->title,bad||nf?"FAIL":"ok",bad,nz,nf); return bad||nf?2:1; }

static int segvfork(void){ pid_t p=fork(); if(!p){ struct sigaction sa={0}; sa.sa_handler=(void(*)(int))_exit; sigaction(SIGSEGV,&sa,0); for(volatile int i=0;i<3000000;i++); __asm__ volatile("mov $0x8000123400000000,%%rbp; push 0x10(%%rbp)"::: "rbp","memory"); _exit(0); } int w; waitpid(p,&w,0); return 2; }

int main(int argc,char**argv){
  if(argc>1&&!strcmp(argv[1],"segvfork")) return segvfork();
  if(getpid()!=1){ if(argc>5&&!strcmp(argv[1],"sup")){ flog=1; double a=now(); u64 x=__rdtsc(); usleep(100000); tsc_hz=(__rdtsc()-x)/(now()-a); return supervise(atoi(argv[2]),argv[5],atoi(argv[3]),atoi(argv[4])); } return argc>1? selftest(atoi(argv[1])):1; }
  mkdir("/dev",0755); mkdir("/proc",0555); mkdir("/sys",0555); mkdir("/tmp",01777); mount("devtmpfs","/dev","devtmpfs",0,0); mkdir("/dev/shm",01777); mount("proc","/proc","proc",0,0); mount("sysfs","/sys","sysfs",0,0); mount("tmpfs","/dev/shm","tmpfs",0,0); mount("tmpfs","/tmp","tmpfs",0,0);
  int c=open("/dev/console",O_RDWR); if(c>=0){dup2(c,0);dup2(c,1);dup2(c,2);} setvbuf(stdout,0,_IONBF,0); rdfile("/proc/cmdline",cmdline,sizeof cmdline); sim=strstr(cmdline,"diagsim=1")!=0;
  wrfile("/proc/sys/kernel/printk","3"); wrfile("/proc/sys/kernel/print-fatal-signals","1"); wrfile("/proc/sys/kernel/printk_ratelimit","0"); wrfile("/proc/sys/kernel/hung_task_timeout_secs","0");
  { double a=now(); u64 x=__rdtsc(); usleep(200000); tsc_hz=(__rdtsc()-x)/(now()-a); }
  posix_memalign((void**)&iob,4096,BLK); kmsg=open("/dev/kmsg",O_RDONLY|O_NONBLOCK|O_CLOEXEC); pcifd=open("/sys/bus/pci/devices/0000:00:00.0/config",O_RDWR|O_CLOEXEC);
  printf("\n\nBC-250 core 3 diagnostic, part 3 -- nothing on your disk is mounted\n\n");
  const char*mods[]={"nvme-keyring","nvme-auth","nvme-core","nvme",0}; for(int i=0;mods[i];i++){ char p[64]; snprintf(p,sizeof p,"/m/%s.ko",mods[i]); loadmod(p,""); }
  char a[256]; if(arg("bc250log=",a,sizeof a)){ char dev[64]; unsigned long long o,t; unsigned n; if(sscanf(a,"%63[^,],%llu,%u,%llx",dev,&o,&n,&t)==4){ for(int i=0;i<100&&access(dev,R_OK|W_OK);i++)usleep(100000); logfd=open(dev,O_RDWR|O_DIRECT|O_CLOEXEC); logoff=o; nblk=n; token=t; if(logfd<0)printf("cannot open %s: %s\n",dev,strerror(errno)); else for(u32 i=0;i<nblk;i++) if(!tagged(i)){ printf("log area check FAILED at block %u: logging to disk disabled\n",i); close(logfd); logfd=-1; break; } } }
  if(logfd>=0&&rblk(0)==0&&iob->kind==1) memcpy(&st,iob->pay,sizeof st);
  if(st.next_blk==0) st.next_blk=1; if(st.complete){ st.next_step=0; st.complete=0; st.running=0; st.crashes=0; }
  plan(); st.boots++; time_t tt=time(0); printf("log area: %s\n",logfd>=0?"ok":"NOT AVAILABLE (screen only)"); L("\n##### part3 boot %u, RTC %s##### resuming at step %u/%d\n",st.boots,ctime(&tt),st.next_step,ns);
  if(st.running){ int i=st.running-1; st.crashes++; L("!!!!! previous boot DIED during step %d: %s\n",i,i<ns?S[i].title:"?"); st.next_step=i+1; st.running=0; }
  if(st.next_blk+150>nblk) L("log area nearly full (%u of %u blocks)\n",st.next_blk,nblk);
  drain_kmsg(40,1); flushlog();
  if(access("/sys/devices/system/cpu/cpu15",F_OK)) finish("Core 3 is not visible: the 8-core mask is not active (cold boot). Start CachyOS, reboot once, then choose this entry again.",30);
  if(st.crashes>10) finish("Too many crashes, stopping here.",30);
  setup(); struct pollfd pf={0,POLLIN,0}; struct termios tio; if(!tcgetattr(0,&tio)){ tio.c_lflag&=~(ICANON|ECHO); tcsetattr(0,TCSANOW,&tio); }
  printf("press q to stop early\n\n");
  for(int i=st.next_step;i<ns;i++){ if(poll(&pf,1,0)>0){ char k=0; if(read(0,&k,1)==1&&k=='q'){ st.running=0; finish("stopped by user",5);} }
    st.next_step=i; st.running=i+1; save_state(); if(sim&&strstr(cmdline,"simcrash")&&i==5&&!st.crashes) wrfile("/proc/sysrq-trigger","c");
    switch(S[i].kind){ case 0: verdict[i]=runcmd(i); break; case 4: verdict[i]=rununits(i); break; case 2: step_info(); break; case 3: step_msr(); set_online(6,0); set_online(14,0); break; }
    drain_kmsg(verdict[i]==2?60:12,0); st.next_step=i+1; st.running=0; flushlog(); }
  int nf=0; for(int i=0;i<ns;i++) nf+=verdict[i]==2; L("\nSUMMARY part 3 (this boot): %d steps failed\n",nf); for(int i=0;i<ns;i++) if(verdict[i]==2) L("  FAIL step %d: %s\n",i,S[i].title);
  st.complete=1; finish("ALL STEPS COMPLETE",60);
}
