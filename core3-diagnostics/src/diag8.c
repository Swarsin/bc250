// Run 8 (approved by the user 2026-12-13): is core 3 voltage-limited? One-time +50 mV CPU VID offset (SMU q3 0x4D, float volts,
// shared rail). Interleaved ladders on the core 3 pair, stock vs +50 mV, plus the full-load cap that failed in run 7 with +50 mV.
// Guard: SMU voltage (q3 0x36) or SVI2 plane telemetry (SMN 0x5A010) above 1300 mV -> offset reset to 0 at once, step aborted.
// The offset is reset to 0 at every boot of this image and at the end of every step.
#define main diag1_main
#include "diag.c"
#undef main
#include <sys/resource.h>
#include <elf.h>
#include <dirent.h>
#include <math.h>

typedef struct { int kind; u32 cpus,keep; int secs,ps,cpboff,opoff,stibp,trace; char title[72]; char argv[160]; int grp,dep,occore,ocmhz,voff; } step_t;
// st.cfg_id = bitmask of failed groups, st.cfg_crashes = bitmask of passed steps // kind 0 cmd, 2 info, 3 msr, 4 units+noise
static step_t S[64]; static int ns; static u8 verdict[64];
#define C3A (1u<<6)
#define C3B (1u<<7)
#define C7A (1u<<14)
#define C7B (1u<<15)
#define ALL 0xffffu
static const char*CPUALL="/usr/bin/stress-ng --cpu 1 --cpu-method all --verify --metrics-brief -t %ds";
static void cmdx(u32 cpus,u32 keep,int secs,int ps,int cpboff,int opoff,int stibp,int trace,const char*title,const char*argv){ step_t*s=&S[ns++]; *s=(step_t){0,cpus,keep,sim?(secs>3?3:secs):secs,ps,cpboff,opoff,stibp,trace}; snprintf(s->title,sizeof s->title,"%s",title); snprintf(s->argv,sizeof s->argv,"%s",argv); }
static void unoise(int cpu,int noise){ step_t*s=&S[ns++]; *s=(step_t){4,1u<<cpu,1u<<noise}; snprintf(s->title,sizeof s->title,"unit tests on cpu%d while cpu%d runs stress-ng",cpu,noise); }
static const char*MIX="/usr/bin/stress-ng --cpu 1 --cpu-method all --matrix 1 --vecmath 1 --verify --metrics-brief -t %ds";
static int FULLCAP=800;    // run 7: capped 800 failed with all 16 threads loaded (it actually ran 1552 = 3492/2.25)
static void plan(void){
  S[ns++]=(step_t){.kind=2,.title="info"};
  if(sim) cmdx(C3A,0,3,-1,0,0,0,1,"SIM: forked child segfaults (traced)","/init segvfork %d");
  cmdx(C7A|C7B,0,20,-1,0,0,0,1,"core 7 both threads, +50 mV (offset check)",CPUALL); S[ns-1].voff=50;
  // which load breaks capped core 3: the other CCX (cores 4-7, separate clock/L3) or its own CCX neighbours (cores 0-2)?
  cmdx(C3A|C3B|0xff00,0,180,-1,0,0,0,1,"core 3 capped 1600 + other CCX (cores 4-7) busy",MIX); S[ns-1].occore=3; S[ns-1].ocmhz=1600;
  cmdx(C3A|C3B|0x003f,0,180,-1,0,0,0,1,"core 3 capped 1600 + own CCX (cores 0-2) busy",MIX); S[ns-1].occore=3; S[ns-1].ocmhz=1600;
  int lad0=ns; static const int ps[]={4,3,2,1}, mhz[]={1820,1960,2325,2550};
  for(int k=0;k<4;k++) for(int v=0;v<2;v++){ char t[72]; snprintf(t,sizeof t,"core 3 pair %d, %s",mhz[k],v?"+50 mV":"stock voltage");
    cmdx(C3A|C3B,0,k==3?120:180,ps[k],1,0,0,1,t,CPUALL); S[ns-1].grp=1+v; S[ns-1].voff=v?50:0; }
  if(sim&&strstr(cmdline,"simlad1")) strcpy(S[lad0].argv,"/init segvfork %d");      // SIM: stock 1820 fails
  if(sim&&strstr(cmdline,"simlad2")) strcpy(S[lad0+3].argv,"/init sleep %d");       // SIM: +50 mV 1960 panics
  if(sim&&strstr(cmdline,"simhot")) S[lad0+1].voff=400;                             // SIM: guard must trip
  { char t[72]; snprintf(t,sizeof t,"ALL 16 threads, core 3 capped %d, +50 mV",FULLCAP); cmdx(ALL,0,180,-1,0,0,0,1,t,MIX); S[ns-1].occore=3; S[ns-1].ocmhz=FULLCAP; S[ns-1].voff=50; }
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
static long shown[17]; // bytes of /tmp/f<cpu> already copied to the log (16 = noise file)
static int pump(int c,const char*f){ static char b[65536]; int n=rdfile(f,b,sizeof b); if(n<=0)return 0; if(n<shown[c]) shown[c]=0; if(n>(int)sizeof b-2) n=sizeof b-2; b[n]='\n'; b[n+1]=0; char*p=b+shown[c]; int k=0;
  while(*p){ char*e=strchr(p,'\n'); if(!e)break; *e=0; if(k<200) Q("%s\n",p); k++; p=e+1; } shown[c]=n; return k; }
static void online_only(u32 on){ for(int c=0;c<16;c++){ if(on>>c&1) set_online(c,1); else if(c>=1&&c!=2&&c!=4) set_online(c,0); } }
static long svimv(void){ if(sim) return -1; u32 v=smn_rd(0x5A010); return lround((1.55-((v>>16)&0xff)*0.00625)*1000); }
static s64 setoff(int mv){ union{ float f; u32 u; } x; x.f=mv/1000.0f; return smu_q3(0x4D,x.u); }
static int simhot;
static int vguard(step_t*s,const char*where){ if(!s->voff) return 0; long a=smu_q3(0x36,0), b=svimv(); if(sim&&simhot) a=1400;
  if(a>1300||b>1300){ s64 r=setoff(0); L("   VOLTAGE GUARD (%s): SMU %ld mV, SVI2 %ld mV > 1300 -> offset reset to 0 (reply %ld), step aborted\n",where,a,b,(long)r); return 1; } return 0; }
static double effmhz(u64 a,u64 m){ return m?(double)a/m*tsc_hz/1e6:0; }
static void capcheck(step_t*s){ int c0=s->occore*2; pid_t k[2]; for(int j=0;j<2;j++){ k[j]=fork(); if(!k[j]){ pin(0,c0+j); double e=now()+0.35; volatile u64 x=0; while(now()<e) x++; _exit(0);} }
  char o[2][160]={"",""}; int bad=0,seen=0; u64 a0[2],m0[2]; for(int j=0;j<2;j++){ rdmsr(c0+j,0xE8,&a0[j]); rdmsr(c0+j,0xE7,&m0[j]); }
  for(int w=0;w<6;w++){ usleep(w?50000:15000); for(int j=0;j<2;j++){ u64 a=0,m=0; rdmsr(c0+j,0xE8,&a); rdmsr(c0+j,0xE7,&m); double f=effmhz(a-a0[j],m-m0[j]); a0[j]=a; m0[j]=m;
      char t[16]; snprintf(t,sizeof t," %.0f",f); strcat(o[j],t); if(f>s->ocmhz*1.08+60) bad++; if(f>0) seen++; } }
  for(int j=0;j<2;j++) waitpid(k[j],0,0);
  L("   cap check, first 0.3 s after switching on (MHz per window): cpu%d%s | cpu%d%s -> %s\n",c0,o[0],c0+1,o[1],bad?"CAP NOT HELD":seen?"cap held":"no clock reading");
  if(bad){ s64 a=smu_q3(0x25,((u32)s->occore<<16)|s->ocmhz); L("   re-sent SMU 0x25 after switching on -> reply %ld\n",(long)a); usleep(100000); } }
static u64 ta[16],tm[16];
static void telem(step_t*s,double t0){ char o[200]; int n=snprintf(o,sizeof o,"  tel %4.0fs",now()-t0); static const int cs[]={6,7,0,2,8,14};
  for(int k=0;k<6;k++){ int c=cs[k]; if(!(s->cpus>>c&1)) continue; u64 a=0,m=0; rdmsr(c,0xE8,&a); rdmsr(c,0xE7,&m); if(tm[c]&&m>tm[c]) n+=snprintf(o+n,sizeof o-n," cpu%d %.0f",c,effmhz(a-ta[c],m-tm[c])); ta[c]=a; tm[c]=m; }
  snprintf(o+n,sizeof o-n," | %ld mV svi %ld mV %.1f C\n",(long)smu_q3(0x36,0),svimv(),tctl()); Q("%s",o); flushlog(); }
static int runcmd(int si){ step_t*s=&S[si]; pid_t pid[16]={0}; int st_[16]={0},left=0; pin(0,0);
  int c0=s->occore*2;
  if(s->ocmhz>0){ set_online(c0,0); set_online(c0+1,0); s64 a=smu_q3(0x25,((u32)s->occore<<16)|s->ocmhz); L("   SMU 0x25 cap core %d = %d MHz while cpu%d/%d OFFLINE -> reply %ld\n",s->occore,s->ocmhz,c0,c0+1,(long)a); }
  online_only(s->cpus|s->keep); for(int c=0;c<16;c++) if((s->cpus>>c&1)&&!is_online(c)){ L("   cpu%d could not be brought online\n",c); s->cpus&=~(1u<<c); }
  if(s->ocmhz>0) capcheck(s);
  int aborted=0; simhot=sim&&s->voff>100;
  if(s->voff){ long b0=smu_q3(0x36,0),v0=svimv(); s64 r=setoff(s->voff>50?50:s->voff);   /* hardware never gets more than +50 mV */ L("   CPU voltage offset +%d mV (SMU 0x4D) -> reply %ld; before: SMU %ld mV, SVI2 %ld mV\n",s->voff,(long)r,b0,v0);
    for(int k=0;k<10&&!aborted;k++){ usleep(100000); aborted=vguard(s,"after setting"); } if(!aborted) L("   after 1 s: SMU %ld mV, SVI2 %ld mV\n",(long)smu_q3(0x36,0),svimv()); }
  if(aborted) s->cpus=0;
  clk(s,1); watch83(); memset(tm,0,sizeof tm); u64 a0[16]={0},m0[16]={0}; for(int c=0;c<16;c++) if(s->cpus>>c&1){ rdmsr(c,0xE8,&a0[c]); rdmsr(c,0xE7,&m0[c]); }
  for(int c=0;c<16;c++) if(s->cpus>>c&1){ pid[c]=spawn_sup(c,s->argv,s->secs,s->trace); left++; }
  double t0=now(),lim=s->secs+40,tp=t0; memset(shown,0,sizeof shown);
  while(left&&now()-t0<lim){ int w; pid_t p=waitpid(-1,&w,WNOHANG); if(p>0){ for(int c=0;c<16;c++) if(pid[c]==p){ pid[c]=0; st_[c]=WIFEXITED(w)?WEXITSTATUS(w):200; left--; } } else usleep(5000);
    if(now()-tp>3){ tp=now(); telem(s,t0); if(!aborted&&vguard(s,"under load")){ aborted=1; for(int c=0;c<16;c++) if(pid[c]) kill(-pid[c],SIGKILL); } int got=0; for(int c=0;c<16;c++) if(s->cpus>>c&1){ char f[40]; snprintf(f,sizeof f,"/tmp/f%d",c); got+=pump(c,f); } if(got) flushlog(); } }
  if(left){ for(int c=0;c<16;c++) if(pid[c]){ L("   cpu%d supervisor TIMED OUT\n",c); st_[c]=200; kill(-pid[c],SIGKILL);} usleep(500000); reap(); }
  char mhz[96]=""; for(int c=6;c<16;c+=8) for(int k=0;k<2;k++){ int u=c+k; if(!(s->cpus>>u&1))continue; u64 a1=0,m1=0; rdmsr(u,0xE8,&a1); rdmsr(u,0xE7,&m1); char t[24]; snprintf(t,sizeof t," cpu%d %.0fMHz",u,m1>m0[u]?(double)(a1-a0[u])/(m1-m0[u])*tsc_hz/1e6:0); strcat(mhz,t); }
  if(s->voff){ long b1=smu_q3(0x36,0),v1=svimv(); s64 r=setoff(0); usleep(300000); L("   offset reset to 0 -> reply %ld; under load it read SMU %ld / SVI2 %ld mV, now SMU %ld / SVI2 %ld mV\n",(long)r,b1,v1,(long)smu_q3(0x36,0),svimv()); }
  clk(s,0); watch83(); for(int c=6;c<8;c++) if(is_online(c)) mca_scan(c,1,s->title);
  if(s->ocmhz>0){ set_online(c0,0); set_online(c0+1,0); s64 a=smu_q3(0x26,(u32)s->occore<<16); L("   cpu%d/%d offline, SMU 0x26 release core %d -> reply %ld\n",c0,c0+1,s->occore,(long)a); }
  char fl[160]=""; int tot=0; for(int c=0;c<16;c++) if(s->cpus>>c&1){ char f[40]; snprintf(f,sizeof f,"/tmp/f%d",c); if(st_[c]){ tot+=st_[c]; char t[24]; snprintf(t,sizeof t," cpu%d:%d",c,st_[c]); if(strlen(fl)<140)strcat(fl,t); pump(c,f); char o[40]; snprintf(o,sizeof o,"/tmp/o%d",c); static char ff[65536]; if(rdfile(f,ff,sizeof ff)>0&&!strstr(ff,"FAULT")) tail(o,15); } }
  if(aborted){ L("%-46s ABORTED by the voltage guard\n",s->title); reap(); return 3; }
  L("%-46s %-4s %5.0fs fails=%d%s |%s %.0fC %ldmV\n",s->title,tot?"FAIL":"ok",now()-t0,tot,fl,mhz,tctl(),(long)smu_q3(0x36,0)); reap(); return tot?2:1; }
static int rununits(int si){ step_t*s=&S[si]; int cpu=__builtin_ctz(s->cpus),nz=__builtin_ctz(s->keep),bad=0; online_only(s->cpus|s->keep); watch83();
  pid_t np=spawn_sup(nz,CPUALL,sim?60:900,1); usleep(500000); shown[16]=0; char nf_[40]; snprintf(nf_,sizeof nf_,"/tmp/f%d",nz);
  for(int t=0;t<NT;t++){ res_t r=runtest(t,cpu,sim?0.1:1.5,0); int m=r.hung?0:mca_scan(cpu,1,T[t].name); int b=r.hung||r.exc||r.errors; bad+=b; L("  unit %-10s cpu%-2d %-10s blocks=%-8lu errs=%lu exc=%d mca=%d %.0fMHz\n",T[t].name,cpu,r.hung?"HUNG":r.exc?"EXCEPTION":r.errors?"WRONG":"ok",r.blocks,r.errors,r.exc,m,r.mhz); pump(16,nf_); flushlog(); if(r.hung)break; }
  kill(-np,SIGKILL); int w; waitpid(np,&w,0); reap(); char f[40]; snprintf(f,sizeof f,"/tmp/f%d",nz); static char b[65536]; int nf=0; if(rdfile(f,b,sizeof b)>0) for(char*q=b;(q=strstr(q,"FAULT"));q++)nf++; L("%-46s %-4s units bad=%d, stress-ng on cpu%d faults=%d\n",s->title,bad||nf?"FAIL":"ok",bad,nz,nf); return bad||nf?2:1; }

// ---------------------------------------------------------------- crash capture (kdump without kexec-tools)
static void arm_kdump(void){ int k=open("/vmlinuz",O_RDONLY|O_CLOEXEC),i=open("/crash.img",O_RDONLY|O_CLOEXEC); if(k<0||i<0){ L("crash capture: files missing\n"); return; }
  char a[256]="",cl[1024]; arg("bc250log=",a,sizeof a);
  snprintf(cl,sizeof cl,"bc250crash=1 bc250log=%s nr_cpus=1 reset_devices irqpoll mce=off numa=off cma=0 hugetlb_cma=0 acpi_no_memhotplug panic=10 msr.allow_writes=on loglevel=4%s",a,sim?" console=ttyS0 diagsim=1":"");
  long r=syscall(SYS_kexec_file_load,k,i,strlen(cl)+1,cl,2ul); char b[8]=""; rdfile("/sys/kernel/kexec_crash_loaded",b,sizeof b); L("crash capture: %s (kexec_crash_loaded=%s)\n",r?strerror(errno):"armed",b); close(k); close(i); }
static int vfd=-1,nph; static Elf64_Phdr ph[512]; static char vmci[32768];
static int vread(u64 va,void*b,size_t n){ u8*o=b; while(n){ size_t c=4096-(va&4095); if(c>n)c=n; int ok=0; for(int i=0;i<nph;i++) if(ph[i].p_type==PT_LOAD&&va>=ph[i].p_vaddr&&va+c<=ph[i].p_vaddr+ph[i].p_filesz){ ok=pread(vfd,o,c,ph[i].p_offset+(va-ph[i].p_vaddr))==(ssize_t)c; break; } if(!ok)return -1; va+=c; o+=c; n-=c; } return 0; }
static u64 vk(const char*key){ char k[96]; snprintf(k,sizeof k,"\n%s=",key); char*p=strstr(vmci,k); if(!p)return ~0ull; p+=strlen(k); return strtoull(p,0,!strncmp(key,"SYMBOL(",7)?16:10); }
static int dump_dmesg(int keep){
  vfd=open("/proc/vmcore",O_RDONLY); if(vfd<0){ L("no /proc/vmcore: %s\n",strerror(errno)); return -1; }
  Elf64_Ehdr eh; if(pread(vfd,&eh,sizeof eh,0)!=sizeof eh||memcmp(eh.e_ident,ELFMAG,4)){ L("vmcore: bad ELF header\n"); return -1; }
  nph=eh.e_phnum<512?eh.e_phnum:512; pread(vfd,ph,nph*sizeof*ph,eh.e_phoff); vmci[0]='\n';
  for(int i=0;i<nph;i++) if(ph[i].p_type==PT_NOTE&&ph[i].p_filesz<(1<<20)){ u8*nb=malloc(ph[i].p_filesz); pread(vfd,nb,ph[i].p_filesz,ph[i].p_offset); for(u64 o=0;o+12<=ph[i].p_filesz;){ Elf64_Nhdr*nh=(void*)(nb+o); u64 nm=o+12,ds=nm+((nh->n_namesz+3)&~3u); if(ds+nh->n_descsz>ph[i].p_filesz)break;
      if(nh->n_namesz>=10&&!memcmp(nb+nm,"VMCOREINFO",10)){ u32 n=nh->n_descsz<sizeof vmci-2?nh->n_descsz:sizeof vmci-2; memcpy(vmci+1,nb+ds,n); vmci[n+1]=0; } o=ds+((nh->n_descsz+3)&~3u); } free(nb); }
  if(!vmci[1]){ L("vmcore: no VMCOREINFO\n"); return -1; }
  { char*c=strstr(vmci,"\nCRASHTIME="); if(c){ time_t t=strtoll(c+11,0,10); L("crash time (RTC): %s",ctime(&t)); } }
  u64 pp=vk("SYMBOL(prb)"),prb=0; if(pp==~0ull||vread(pp,&prb,8)){ L("vmcore: cannot read prb\n"); return -1; }
  u64 dr=prb+vk("OFFSET(printk_ringbuffer.desc_ring)"),tr=prb+vk("OFFSET(printk_ringbuffer.text_data_ring)");
  u32 cb=0,sb=0; u64 descs=0,infos=0,head=0,tail=0,data=0;
  vread(dr+vk("OFFSET(prb_desc_ring.count_bits)"),&cb,4); vread(dr+vk("OFFSET(prb_desc_ring.descs)"),&descs,8); vread(dr+vk("OFFSET(prb_desc_ring.infos)"),&infos,8);
  vread(dr+vk("OFFSET(prb_desc_ring.head_id)"),&head,8); vread(dr+vk("OFFSET(prb_desc_ring.tail_id)"),&tail,8);
  vread(tr+vk("OFFSET(prb_data_ring.size_bits)"),&sb,4); vread(tr+vk("OFFSET(prb_data_ring.data)"),&data,8);
  u64 dsz=vk("SIZE(prb_desc)"),isz=vk("SIZE(printk_info)"),osv=vk("OFFSET(prb_desc.state_var)"),olp=vk("OFFSET(prb_desc.text_blk_lpos)"),ob=vk("OFFSET(prb_data_blk_lpos.begin)"),on=vk("OFFSET(prb_data_blk_lpos.next)"),ots=vk("OFFSET(printk_info.ts_nsec)"),otl=vk("OFFSET(printk_info.text_len)");
  if(cb<4||cb>22||sb<10||sb>28||dsz>256||isz>1024){ L("vmcore: implausible ring (count_bits=%u size_bits=%u)\n",cb,sb); return -1; }
  u64 cnt=1ull<<cb,dsize=1ull<<sb,mask=~(3ull<<62); u8*D=malloc(cnt*dsz),*I=malloc(cnt*isz),*X=malloc(dsize);
  if(vread(descs,D,cnt*dsz)||vread(infos,I,cnt*isz)||vread(data,X,dsize)){ L("vmcore: cannot read the ring arrays\n"); return -1; }
  typedef struct { u64 ts; u32 off,len; } rec_t; rec_t*R=malloc(cnt*sizeof*R); u64 nr=0;
  for(u64 id=tail&mask,g=0;g<=cnt+2;g++,id=(id+1)&mask){ u8*d=D+(id%cnt)*dsz; u64 sv=*(u64*)(d+osv),stt=(sv>>62)&3;
    if((stt==1||stt==2)&&(sv&mask)==id){ u64 b=*(u64*)(d+olp+ob),n=*(u64*)(d+olp+on); u8*inf=I+(id%cnt)*isz; u32 tl=*(uint16_t*)(inf+otl);
      if(!(b&1)&&!(n&1)){ u64 st0,sz; if((b>>sb)==(n>>sb)){ st0=b%dsize; sz=n-b; } else if((b>>sb)+1==(n>>sb)){ st0=0; sz=n%dsize; } else sz=0,st0=0;
        if(sz>8){ if(tl>sz-8)tl=sz-8; if(st0+8+tl<=dsize) R[nr++]=(rec_t){*(u64*)(inf+ots),(u32)(st0+8),tl}; } } }
    if(id==(head&mask))break; }
  L("kernel log of the crashed boot: %lu messages, last %d follow\n",nr,keep);
  for(u64 i=nr>(u64)keep?nr-keep:0;i<nr;i++){ char t[1024]; u32 n=R[i].len<1000?R[i].len:1000; for(u32 k=0;k<n;k++){ u8 ch=X[R[i].off+k]; t[k]=ch>=32&&ch<127?ch:'?'; } t[n]=0; Q("   [%5lu.%06lu] %s\n",R[i].ts/1000000000,R[i].ts/1000%1000000,t); }
  return 0; }
static void arm_ramoops(void){ loadmod("/m/reed_solomon.ko",""); loadmod("/m/ramoops.ko","mem_name=bc250oops record_size=524288 console_size=262144 mem_type=1 ecc=1 max_reason=2");
  int f=open("/dev/kmsg",O_RDONLY|O_NONBLOCK|O_CLOEXEC); char b[2048]; int n,found=0; while(f>=0&&(n=read(f,b,sizeof b-1))!=0){ if(n<0){ if(errno==EPIPE)continue; break; } b[n]=0; char*m=strchr(b,';'); if(!m)continue; m++; char*e=strchr(m,'\n'); if(e)*e=0;
    if((strstr(m,"ramoops")||strstr(m,"pstore")||strstr(m,"reserve_mem"))&&!strstr(m,"ommand line")){ L("   %s\n",m); found++; } } if(f>=0)close(f); if(!found) L("   ramoops: no messages (not loaded?)\n"); }
static int read_pstore(void){ mkdir("/sys/fs/pstore",0755); mount("pstore","/sys/fs/pstore","pstore",0,0); DIR*d=opendir("/sys/fs/pstore"); if(!d){ L("   pstore: cannot open\n"); return 0; } struct dirent*e; int nf=0; static char b[1<<20];
  while((e=readdir(d))){ if(e->d_name[0]=='.')continue; char p[300]; snprintf(p,sizeof p,"/sys/fs/pstore/%s",e->d_name); int n=rdfile(p,b,sizeof b); nf++;
    L("!!!!! CRASH REPORT saved by the previous boot: %s (%d bytes)%s\n",e->d_name,n,strncmp(e->d_name,"dmesg",5)?" [console log, last lines only]":"");
    if(n>0){ int lines=0; for(char*q=b;*q;q++) lines+=*q=='\n'; int skip=lines-(strncmp(e->d_name,"dmesg",5)?40:220),k=0; char*save=0; for(char*q=strtok_r(b,"\n",&save);q;q=strtok_r(0,"\n",&save)) if(k++>=skip) Q("   | %s\n",q); }
    unlink(p); }
  closedir(d); if(!nf) L("   pstore: no crash report from the previous boot\n"); return nf; }
static void open_log(void){ const char*mods[]={"nvme-keyring","nvme-auth","nvme-core","nvme",0}; for(int i=0;mods[i];i++){ char p[64]; snprintf(p,sizeof p,"/m/%s.ko",mods[i]); loadmod(p,""); }
  char a[256]; if(arg("bc250log=",a,sizeof a)){ char dev[64]; unsigned long long o,t; unsigned n; if(sscanf(a,"%63[^,],%llu,%u,%llx",dev,&o,&n,&t)==4){ for(int i=0;i<150&&access(dev,R_OK|W_OK);i++)usleep(100000); logfd=open(dev,O_RDWR|O_DIRECT|O_CLOEXEC); logoff=o; nblk=n; token=t; if(logfd<0)printf("cannot open %s: %s\n",dev,strerror(errno)); else for(u32 i=0;i<nblk;i++) if(!tagged(i)){ printf("log area check FAILED at block %u: logging to disk disabled\n",i); close(logfd); logfd=-1; break; } } }
  if(logfd>=0&&rblk(0)==0&&iob->kind==1) memcpy(&st,iob->pay,sizeof st); if(st.next_blk==0) st.next_blk=1; }
static void crash_main(void){ printf("\n\nBC-250 diagnostic: the test kernel crashed, saving its report...\n"); open_log();
  L("\n!!!!! KERNEL CRASH captured by the capture kernel (step %d was running: %s)\n",(int)st.running-1,st.running&&st.running<=(u32)ns?S[st.running-1].title:"?");
  dump_dmesg(260); int m=mca_scan(0,0,"capture kernel cpu"); L("MCA banks of the CPU that crashed: %d valid\n",m); flushlog();
  printf("saved. rebooting\n"); sync(); sleep(2); reboot(RB_AUTOBOOT); }

static int segvfork(void){ pid_t p=fork(); if(!p){ struct sigaction sa={0}; sa.sa_handler=(void(*)(int))_exit; sigaction(SIGSEGV,&sa,0); for(volatile int i=0;i<3000000;i++); __asm__ volatile("mov $0x8000123400000000,%%rbp; push 0x10(%%rbp)"::: "rbp","memory"); _exit(0); } int w; waitpid(p,&w,0); return 2; }

int main(int argc,char**argv){
  if(argc>1&&!strcmp(argv[1],"segvfork")) return segvfork();
  if(argc>2&&!strcmp(argv[1],"sleep")){ char c[4096]; rdfile("/proc/cmdline",c,sizeof c); if(getuid()==0&&strstr(c,"diagsim=1")){ sleep(1); wrfile("/proc/sysrq-trigger","c"); } sleep(atoi(argv[2])); return 0; }  // SIM only: panic on purpose
  if(getpid()!=1){ if(argc>5&&!strcmp(argv[1],"sup")){ flog=1; double a=now(); u64 x=__rdtsc(); usleep(100000); tsc_hz=(__rdtsc()-x)/(now()-a); return supervise(atoi(argv[2]),argv[5],atoi(argv[3]),atoi(argv[4])); } return argc>1? selftest(atoi(argv[1])):1; }
  mkdir("/dev",0755); mkdir("/proc",0555); mkdir("/sys",0555); mkdir("/tmp",01777); mount("devtmpfs","/dev","devtmpfs",0,0); mkdir("/dev/shm",01777); mount("proc","/proc","proc",0,0); mount("sysfs","/sys","sysfs",0,0); mount("tmpfs","/dev/shm","tmpfs",0,0); mount("tmpfs","/tmp","tmpfs",0,0);
  int c=open("/dev/console",O_RDWR); if(c>=0){dup2(c,0);dup2(c,1);dup2(c,2);} setvbuf(stdout,0,_IONBF,0); rdfile("/proc/cmdline",cmdline,sizeof cmdline); sim=strstr(cmdline,"diagsim=1")!=0;
  wrfile("/proc/sys/kernel/printk","3"); wrfile("/proc/sys/kernel/print-fatal-signals","1"); wrfile("/proc/sys/kernel/printk_ratelimit","0"); wrfile("/proc/sys/kernel/hung_task_timeout_secs","0");
  { double a=now(); u64 x=__rdtsc(); usleep(200000); tsc_hz=(__rdtsc()-x)/(now()-a); }
  posix_memalign((void**)&iob,4096,BLK); kmsg=open("/dev/kmsg",O_RDONLY|O_NONBLOCK|O_CLOEXEC); pcifd=open("/sys/bus/pci/devices/0000:00:00.0/config",O_RDWR|O_CLOEXEC);
  plan(); if(strstr(cmdline,"bc250crash=1")){ crash_main(); for(;;)pause(); }
  printf("\n\nBC-250 core 3 diagnostic, part 8 -- nothing on your disk is mounted\n\n");
  open_log(); if(st.complete){ st.next_step=0; st.complete=0; st.running=0; st.crashes=0; st.cfg_id=0; st.cfg_crashes=0; }
  st.boots++; time_t tt=time(0); printf("log area: %s\n",logfd>=0?"ok":"NOT AVAILABLE (screen only)"); L("\n##### part8 boot %u, RTC %s##### resuming at step %u/%d\n",st.boots,ctime(&tt),st.next_step,ns);
  if(st.running){ int i=st.running-1; st.crashes++; if(i<ns&&S[i].grp) st.cfg_id|=1u<<S[i].grp; L("!!!!! previous boot DIED during step %d: %s\n",i,i<ns?S[i].title:"?"); st.next_step=i+1; st.running=0; }
  if(st.next_blk+150>nblk) L("log area nearly full (%u of %u blocks)\n",st.next_blk,nblk);
  drain_kmsg(40,1); L("crash reports:\n"); arm_ramoops(); read_pstore();
  { s64 r=setoff(0); L("CPU voltage offset reset to 0 at boot -> reply %ld; SMU %ld mV, SVI2 %ld mV\n",(long)r,(long)smu_q3(0x36,0),svimv()); } flushlog();
  if(access("/sys/devices/system/cpu/cpu15",F_OK)) finish("Core 3 is not visible: the 8-core mask is not active (cold boot). Start CachyOS, reboot once, then choose this entry again.",30);
  if(st.crashes>10) finish("Too many crashes, stopping here.",30);
  setup(); struct pollfd pf={0,POLLIN,0}; struct termios tio; if(!tcgetattr(0,&tio)){ tio.c_lflag&=~(ICANON|ECHO); tcsetattr(0,TCSANOW,&tio); }
  printf("press q to stop early\n\n");
  for(int i=st.next_step;i<ns;i++){ if(poll(&pf,1,0)>0){ char k=0; if(read(0,&k,1)==1&&k=='q'){ st.running=0; finish("stopped by user",5);} }
    if(S[i].voff&&(st.cfg_id>>30&1)){ L("%-46s skipped: voltage guard tripped earlier\n",S[i].title); st.next_step=i+1; flushlog(); continue; }
    if(S[i].grp&&(st.cfg_id>>S[i].grp&1)){ L("%-46s skipped: a lower clock already failed\n",S[i].title); st.next_step=i+1; flushlog(); continue; }
    if(S[i].ocmhz<0){ int best=0; for(int j=0;j<ns;j++) if(S[j].grp==1&&(st.cfg_crashes>>j&1)&&S[j].ocmhz>best) best=S[j].ocmhz;
      if(!best){ L("%-46s skipped: no capped clock passed\n",S[i].title); st.next_step=i+1; flushlog(); continue; }
      S[i].ocmhz=best; snprintf(S[i].title,sizeof S[i].title,"SOAK 10 min all 16 threads, core 3 capped %d",best); }
    if(S[i].dep&&!(st.cfg_crashes>>S[i].dep&1)){ L("%-46s skipped: needs step %d to pass first\n",S[i].title,S[i].dep); st.next_step=i+1; flushlog(); continue; }
    st.next_step=i; st.running=i+1; save_state(); 
    switch(S[i].kind){ case 5: L("deliberate test crash on cpu0 in 2 s (the board reboots; pick the diagnostic again)\n"); flushlog(); sync(); pin(0,0); sleep(2); wrfile("/proc/sys/kernel/panic","20"); wrfile("/proc/sysrq-trigger","c"); sleep(30); break;
      case 0: verdict[i]=runcmd(i); break; case 4: verdict[i]=rununits(i); break; case 2: step_info(); break; case 3: step_msr(); set_online(6,0); set_online(14,0); break; }
    if(verdict[i]==1&&i<32) st.cfg_crashes|=1u<<i; if(verdict[i]==2&&S[i].grp) st.cfg_id|=1u<<S[i].grp; if(verdict[i]==3) st.cfg_id|=1u<<30;
    drain_kmsg(verdict[i]==2?60:12,0); st.next_step=i+1; st.running=0; flushlog(); }
  int nf=0; for(int i=0;i<ns;i++) nf+=verdict[i]==2; L("\nSUMMARY part 8 (this boot): %d steps failed\n",nf); for(int i=0;i<ns;i++) if(verdict[i]>=2) L("  %s step %d: %s\n",verdict[i]==3?"ABORTED":"FAIL",i,S[i].title);
  st.complete=1; finish("ALL STEPS COMPLETE",60);
}
