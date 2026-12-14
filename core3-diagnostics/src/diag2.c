// Run 2/3: the exact program that failed on core 3, same boot options, from RAM.
#define main diag1_main
#include "diag.c"
#undef main
#include <sys/resource.h>

typedef struct { int kind; u32 cpus; int secs; char title[72]; char argv[200]; } step_t; // kind 0 cmd, 1 unit test, 2 info, 3 msr
static step_t S[512]; static int ns; static u8 verdict[512];
#define C3A (1u<<6)
#define C3B (1u<<7)
#define C7A (1u<<14)
#define ALL 0xffffu
static void cmd(u32 cpus,int secs,const char*title,const char*argv){ step_t*s=&S[ns++]; s->kind=0; s->cpus=cpus; s->secs=secs; snprintf(s->title,sizeof s->title,"%s",title); snprintf(s->argv,sizeof s->argv,"%s",argv); }
static void unit(int t,int cpu){ step_t*s=&S[ns++]; s->kind=1; s->cpus=1u<<cpu; s->secs=t; snprintf(s->title,sizeof s->title,"unit %s",T[t].name); }
static void sng(u32 cpus,int secs,const char*title,const char*what){ char a[200]; snprintf(a,sizeof a,"/usr/bin/stress-ng %s --verify --metrics-brief -t %ds",what,sim?1:secs); cmd(cpus,secs,title,a); }
static const char*Kst[]={"--switch 1","--fork 1","--mmap 1 --mmap-bytes 64m","--vm 1 --vm-bytes 128m","--fault 1","--get 1","--hrtimers 1","--sigsegv 1","--sigfpe 1","--zlib 1","--matrix 1","--memcpy 1","--qsort 1","--vecmath 1","--hash 1","--context 1","--pipe 1","--futex 1","--malloc 1 --malloc-bytes 64m","--fp 1","--str 1","--bsearch 1",0};
static const char*Meth="ackermann apery bitops callfunc cdouble cfloat clongdouble collatz correlate crc16 decimal32 decimal64 decimal128 dither div8 div16 div32 div64 div128 double euler explog factorial fibonacci fft fletcher16 float float32 float64 float80 float128 floatconversion gamma gcd gray hamming hanoi hyperbolic idct int128 int64 int32 int16 int8 int128float int128double int128longdouble int128decimal32 int128decimal64 int128decimal128 int64float int64double int64longdouble int32float int32double int32longdouble intconversion ipv4checksum jmp lfsr32 ln2 logmap longdouble loop matrixprod nsqrt omega parity phi pi prime psi queens rand rand48 rgb sieve stats sqrt trig union zeta";
static void plan(void){
  S[ns++]=(step_t){.kind=2,.title="info"}; S[ns++]=(step_t){.kind=3,.title="msr compare"};
  sng(C7A,15,"control core 7: exact failing program","--cpu 1 --cpu-method all");
  if(sim){ cmd(C3A,5,"SIM: command that exits 1","/usr/bin/zstd -t /init"); cmd(C3A,5,"SIM: command that segfaults","/init segv"); }
  sng(C3A,60,"CORE 3 cpu6: exact failing program","--cpu 1 --cpu-method all");
  sng(C3B,60,"CORE 3 cpu7: exact failing program","--cpu 1 --cpu-method all");
  for(int t=0;t<NT;t++) unit(t,6); for(int t=NT-4;t<NT;t++) unit(t,7);
  char z[200]="/usr/bin/zstd -t -q"; for(int i=0;i<(sim?1:24);i++) strcat(z," /c.zst"); cmd(C7A,20,"control core 7: zstd decompress",z); for(int k=0;k<5;k++){ cmd(C3A,20,"core 3 cpu6: zstd decompress",z); cmd(C3B,20,"core 3 cpu7: zstd decompress",z); }
  for(int i=0;Kst[i];i++){ char t[72]; snprintf(t,sizeof t,"core 3 cpu6: %s",Kst[i]); sng(C3A,4,t,Kst[i]); if(sim&&i>3)break; }
  { char m[2048]; strcpy(m,Meth); int n=0; for(char*p=strtok(m," ");p;p=strtok(0," ")){ char t[72],a[80]; snprintf(t,sizeof t,"core 3 cpu6: method %s",p); snprintf(a,sizeof a,"--cpu 1 --cpu-method %s",p); sng(C3A,1,t,a); if(sim&&++n>3)break; } }
  sng(C3A|C3B,60,"core 3 both threads: cpu all","--cpu 1 --cpu-method all");
  sng(ALL,120,"ALL 16 threads: cpu all","--cpu 1 --cpu-method all");
  cmd(ALL,30,"ALL 16 threads: zstd decompress",z);
  sng(ALL,120,"ALL 16 threads: cpu+matrix+vm, oversubscribed","--cpu 1 --matrix 1 --vm 1 --vm-bytes 64m");
}
static void reap(void){ int w; while(waitpid(-1,&w,WNOHANG)>0); }
static void tail(const char*f,int lines){ static char b[65536]; int n=rdfile(f,b,sizeof b); if(n<=0)return; char*p=b+n; while(p>b&&lines){ if(*--p=='\n')lines--; } if(*p=='\n')p++; for(char*q=strtok(p,"\n");q;q=strtok(0,"\n")) Q("     | %s\n",q); }
static int runcmd(int si){ step_t*s=&S[si]; pid_t pid[16]={0}; int st_[16],left=0,bad=0; pin(0,0);
  for(int c=0;c<16;c++){ if(s->cpus>>c&1){ if(set_online(c,1)){ bad++; s->cpus&=~(1u<<c);} } else if(c>=1&&c!=2&&c!=4) set_online(c,0); }
  for(int c=0;c<16;c++) if(s->cpus>>c&1){ pid_t p=fork(); if(!p){ setpgid(0,0); char f[40]; snprintf(f,sizeof f,"/tmp/o%d",c); int o=open(f,O_CREAT|O_TRUNC|O_WRONLY,0644); dup2(o,1); dup2(o,2); chdir("/tmp"); pin(0,c); char a[200]; strcpy(a,s->argv); char*v[64]; int n=0; for(char*q=strtok(a," ");q&&n<63;q=strtok(0," "))v[n++]=q; v[n]=0; char*env[]={"PATH=/usr/bin","HOME=/tmp","LC_ALL=C",0}; execve(v[0],v,env); _exit(127); } pid[c]=p; left++; }
  double t0=now(),lim=(sim?120:s->secs+25); int core3=s->cpus&(C3A|C3B);
  while(left&&now()-t0<lim){ int w; pid_t p=waitpid(-1,&w,WNOHANG); if(p>0){ for(int c=0;c<16;c++) if(pid[c]==p){ pid[c]=0; st_[c]=w; left--; if(w){ bad++; L("   cpu%d FAILED: %s %d after %.2fs\n",c,WIFSIGNALED(w)?"signal":"exit",WIFSIGNALED(w)?WTERMSIG(w):WEXITSTATUS(w),now()-t0); } } } else usleep(2000); }
  if(left){ for(int c=0;c<16;c++) if(pid[c]){ L("   cpu%d TIMED OUT\n",c); bad++; kill(-pid[c],SIGKILL);} usleep(500000); reap(); }
  if(!(core3&&left)) for(int c=6;c<8;c++) if(s->cpus>>c&1) mca_scan(c,1,s->title);
  char ops[120]=""; for(int c=0;c<16;c++) if(s->cpus>>c&1){ char f[40]; snprintf(f,sizeof f,"/tmp/o%d",c); if(bad&&(__builtin_popcount(s->cpus)<3||st_[c])) tail(f,25); static char b[65536]; rdfile(f,b,sizeof b); char*m=strstr(b,"(usr+sys time)"); if(m){ char*l=0; for(char*q=m;(q=strstr(q,"metrc:"));q++) l=q; if(l&&!ops[0]){ double v[5]={0}; char nm[32]=""; if(sscanf(l,"metrc: %*s %31s %lf %lf %lf %lf %lf",nm,v,v+1,v+2,v+3,v+4)>=5) snprintf(ops,sizeof ops,"%.0f ops %.0f/s",v[0],v[4]); } } }
  L("%-52s %-6s %5.1fs %s %.0fC %ldmV\n",s->title,bad?"FAIL":"ok",now()-t0,ops,tctl(),(long)smu_q3(0x36,0)); reap(); return bad?2:1; }
static int rununit(int si){ step_t*s=&S[si]; int cpu=__builtin_ctz(s->cpus),t=s->secs; for(int c=6;c<8;c++) if(c!=cpu)set_online(c,0); for(int c=8;c<16;c++)set_online(c,0); set_online(cpu,1);
  res_t r=runtest(t,cpu,sim?0.1:1.0,0); int m=r.hung?0:mca_scan(cpu,1,T[t].name); L("unit %-10s cpu%-2d %-10s blocks=%-8lu errs=%lu exc=%d mca=%d %.0f blk/s %.0fMHz [%s]\n",T[t].name,cpu,r.hung?"HUNG":r.exc?"EXCEPTION":r.errors?"WRONG":"ok",r.blocks,r.errors,r.exc,m,r.rate,r.mhz,T[t].unit); return r.hung||r.exc||r.errors?2:1; }

int main(int argc,char**argv){
  if(argc>1&&!strcmp(argv[1],"segv")) *(volatile u64*)0x8000123400000000ull=1;
  if(getpid()!=1) return argc>1? selftest(atoi(argv[1])):1;
  mkdir("/dev",0755); mkdir("/proc",0555); mkdir("/sys",0555); mkdir("/tmp",01777); mount("devtmpfs","/dev","devtmpfs",0,0); mkdir("/dev/shm",01777); mount("proc","/proc","proc",0,0); mount("sysfs","/sys","sysfs",0,0); mount("tmpfs","/dev/shm","tmpfs",0,0); mount("tmpfs","/tmp","tmpfs",0,0);
  int c=open("/dev/console",O_RDWR); if(c>=0){dup2(c,0);dup2(c,1);dup2(c,2);} setvbuf(stdout,0,_IONBF,0); rdfile("/proc/cmdline",cmdline,sizeof cmdline); sim=strstr(cmdline,"diagsim=1")!=0;
  wrfile("/proc/sys/kernel/printk","3"); wrfile("/proc/sys/kernel/print-fatal-signals","1"); wrfile("/proc/sys/kernel/printk_ratelimit","0"); wrfile("/proc/sys/kernel/hung_task_timeout_secs","0");
  { double a=now(); u64 x=__rdtsc(); usleep(200000); tsc_hz=(__rdtsc()-x)/(now()-a); }
  posix_memalign((void**)&iob,4096,BLK); kmsg=open("/dev/kmsg",O_RDONLY|O_NONBLOCK|O_CLOEXEC); pcifd=open("/sys/bus/pci/devices/0000:00:00.0/config",O_RDWR|O_CLOEXEC);
  printf("\n\nBC-250 core 3 diagnostic, part 2 -- nothing on your disk is mounted\n\n");
  const char*mods[]={"nvme-keyring","nvme-auth","nvme-core","nvme",0}; for(int i=0;mods[i];i++){ char p[64]; snprintf(p,sizeof p,"/m/%s.ko",mods[i]); loadmod(p,""); }
  char a[256]; if(arg("bc250log=",a,sizeof a)){ char dev[64]; unsigned long long o,t; unsigned n; if(sscanf(a,"%63[^,],%llu,%u,%llx",dev,&o,&n,&t)==4){ for(int i=0;i<100&&access(dev,R_OK|W_OK);i++)usleep(100000); logfd=open(dev,O_RDWR|O_DIRECT|O_CLOEXEC); logoff=o; nblk=n; token=t; if(logfd<0)printf("cannot open %s: %s\n",dev,strerror(errno)); else for(u32 i=0;i<nblk;i++) if(!tagged(i)){ printf("log area check FAILED at block %u: logging to disk disabled\n",i); close(logfd); logfd=-1; break; } } }
  if(logfd>=0&&rblk(0)==0&&iob->kind==1) memcpy(&st,iob->pay,sizeof st);
  if(st.next_blk==0) st.next_blk=1; if(st.complete){ st.next_step=0; st.complete=0; st.running=0; st.crashes=0; }
  plan(); st.boots++; time_t tt=time(0); printf("log area: %s\n",logfd>=0?"ok":"NOT AVAILABLE (screen only)"); L("\n##### part2 boot %u, RTC %s##### resuming at step %u/%d\n",st.boots,ctime(&tt),st.next_step,ns);
  if(st.running){ int i=st.running-1; st.crashes++; L("!!!!! previous boot DIED during step %d: %s\n",i,i<ns?S[i].title:"?"); st.next_step=i+1; st.running=0; }
  drain_kmsg(40,1); flushlog();
  if(access("/sys/devices/system/cpu/cpu15",F_OK)) finish("Core 3 is not visible: the 8-core mask is not active (cold boot). Start CachyOS, reboot once, then choose this entry again.",30);
  if(st.crashes>10) finish("Too many crashes, stopping here.",30);
  setup(); struct pollfd pf={0,POLLIN,0}; struct termios tio; if(!tcgetattr(0,&tio)){ tio.c_lflag&=~(ICANON|ECHO); tcsetattr(0,TCSANOW,&tio); }
  printf("press q to stop early\n\n");
  for(int i=st.next_step;i<ns;i++){ if(poll(&pf,1,0)>0){ char k=0; if(read(0,&k,1)==1&&k=='q'){ st.running=0; finish("stopped by user",5);} }
    st.next_step=i; st.running=i+1; save_state(); if(sim&&strstr(cmdline,"simcrash")&&i==6&&!st.crashes) wrfile("/proc/sysrq-trigger","c");
    switch(S[i].kind){ case 0: verdict[i]=runcmd(i); break; case 1: verdict[i]=rununit(i); break; case 2: step_info(); break; case 3: step_msr(); set_online(6,0); set_online(14,0); break; }
    drain_kmsg(verdict[i]==2?120:12,0); st.next_step=i+1; st.running=0; flushlog(); }
  int nf=0; for(int i=0;i<ns;i++) nf+=verdict[i]==2; L("\nSUMMARY part 2 (this boot): %d steps failed\n",nf); for(int i=0;i<ns;i++) if(verdict[i]==2) L("  FAIL step %d: %s\n",i,S[i].title);
  st.complete=1; finish("ALL STEPS COMPLETE",60);
}
