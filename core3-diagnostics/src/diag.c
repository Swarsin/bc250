// BC-250 core 3 diagnosis. Runs as PID 1 from a RAM-only initramfs.
// Mounts no disk filesystem. Results go to a pre-allocated, pre-tagged log area
// that is written with raw O_DIRECT I/O; untagged blocks are never written.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <immintrin.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <x86intrin.h>
#include <linux/prctl.h>

typedef uint64_t u64; typedef uint32_t u32; typedef uint8_t u8; typedef int64_t s64;

extern u64 k_spin(u64);
extern void k_prfhold(u64 *, u64), k_movelim(u64 *, u64), k_alu(u64 *, u64), k_vprfhold(u64 *, u64);
extern u64 k_agu(u64 *, u64, u64, u64 *), k_frame(u64, u64, u64), k_stfwd(u8 *, u64, u64);

// ------------------------------------------------------------------ globals
static char cmdline[4096];
static int sim;                          // rehearsal mode (QEMU)
static u64 tsc_hz;
static int wdfd = -1;
static const int GOOD = 2;               // known-good thread used for goldens

static double now(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec+t.tv_nsec*1e-9; }
static void petdog(void){ if(wdfd>=0) (void)!write(wdfd,"\0",1); }
static void pin(pid_t p,int cpu){ cpu_set_t s; CPU_ZERO(&s); CPU_SET(cpu,&s); sched_setaffinity(p,sizeof s,&s); }
static u64 mix(u64 x){ x^=x>>30; x*=0xbf58476d1ce4e5b9ull; x^=x>>27; x*=0x94d049bb133111ebull; return x^(x>>31); }

static int rdfile(const char*p,char*b,int n){ int f=open(p,O_RDONLY|O_CLOEXEC); if(f<0){b[0]=0;return -1;} int r=read(f,b,n-1); close(f); if(r<0)r=0; b[r]=0; while(r&&(b[r-1]=='\n'||b[r-1]==0))b[--r]=0; return r; }
static int wrfile(const char*p,const char*s){ int f=open(p,O_WRONLY|O_CLOEXEC); if(f<0)return -errno; int r=write(f,s,strlen(s)); int e=errno; close(f); return r<0?-e:0; }

// ------------------------------------------------------------------ log area
#define BLK 4096
#define PAY (BLK-32)
typedef struct { char magic[12]; u32 idx; u64 token; u32 len; u32 kind; char pay[PAY]; } __attribute__((packed)) lblk_t;
_Static_assert(sizeof(lblk_t)==BLK,"blk");
typedef struct { u32 next_step, running, boots, next_blk, complete, crashes, cfg_id, cfg_crashes; } state_t;
static int logfd=-1; static u64 logoff, token; static u32 nblk; static state_t st;
static lblk_t *iob; static char lbuf[1<<20]; static u32 llen;

static int rblk(u32 i){ return pread(logfd,iob,BLK,logoff+(u64)i*BLK)==BLK ? 0:-1; }
static int tagged(u32 i){ return rblk(i)==0 && !memcmp(iob->magic,"BC250DIAG3\0",12-1) && iob->idx==i && iob->token==token; }
static void wblk(u32 i,const void*p,u32 len,u32 kind){
  if(logfd<0||i>=nblk) return;
  if(!tagged(i)){ printf("!! log block %u lost its tag, refusing to write\n",i); return; }
  memset(iob->pay,0,PAY); memcpy(iob->pay,p,len); iob->len=len; iob->kind=kind;
  if(pwrite(logfd,iob,BLK,logoff+(u64)i*BLK)!=BLK) printf("!! log write failed: %s\n",strerror(errno));
}
static void save_state(void){ wblk(0,&st,sizeof st,1); }
static void flushlog(void){ u32 o=0; while(o<llen){ u32 n=llen-o; if(n>PAY)n=PAY; if(st.next_blk<nblk) wblk(st.next_blk++,lbuf+o,n,2); o+=n; } llen=0; save_state(); if(logfd>=0) fdatasync(logfd); }
__attribute__((format(printf,2,3))) static void lg(int con,const char*f,...){ char t[2048]; va_list a; va_start(a,f); int n=vsnprintf(t,sizeof t,f,a); va_end(a); if(n>=(int)sizeof t)n=sizeof t-1; if(con){ fputs(t,stdout); fflush(stdout);} if(llen+n<sizeof lbuf){ memcpy(lbuf+llen,t,n); llen+=n; } }
#define L(...) lg(1,__VA_ARGS__)
#define Q(...) lg(0,__VA_ARGS__)

// ------------------------------------------------------------------ hardware access
static int rdmsr(int cpu,u32 r,u64*v){ char p[64]; snprintf(p,sizeof p,"/dev/cpu/%d/msr",cpu); int f=open(p,O_RDONLY|O_CLOEXEC); if(f<0)return -1; int ok=pread(f,v,8,r)==8; close(f); return ok?0:-1; }
static int wrmsr(int cpu,u32 r,u64 v){ char p[64]; snprintf(p,sizeof p,"/dev/cpu/%d/msr",cpu); int f=open(p,O_WRONLY|O_CLOEXEC); if(f<0)return -1; int ok=pwrite(f,&v,8,r)==8; close(f); return ok?0:-1; }
static int pcifd=-1;
static u32 smn_rd(u32 a){ u32 v=~0u; if(pcifd<0)return v; if(pwrite(pcifd,&a,4,0xB8)!=4)return v; if(pread(pcifd,&v,4,0xBC)!=4)v=~0u; return v; }
static void smn_wr(u32 a,u32 v){ if(pcifd<0)return; if(pwrite(pcifd,&a,4,0xB8)==4) (void)!pwrite(pcifd,&v,4,0xBC); }
// SMU queue 3, read-only queries only (0x36 CPU mV, 0x43 core MHz)
static s64 smu_q3(u32 msg,u32 arg){ if(pcifd<0||sim)return -1; smn_wr(0x3B10A80,0); smn_wr(0x3B10A88,arg); smn_wr(0x3B10A8C,0); smn_wr(0x3B10A20,msg); for(int i=0;i<2000;i++){ u32 r=smn_rd(0x3B10A80); if(r==1)return smn_rd(0x3B10A88); if(r>=0xFC&&r<=0xFF)return -(s64)r; usleep(50);} return -2; }
static double tctl(void){ if(sim)return 0; u32 v=smn_rd(0x59800); double t=(v>>21)*0.125; if(v&(1u<<19))t-=49; return t; }

static int is_online(int cpu){ if(cpu==0)return 1; char p[80],b[8]; snprintf(p,sizeof p,"/sys/devices/system/cpu/cpu%d/online",cpu); rdfile(p,b,sizeof b); return b[0]=='1'; }
static int set_online(int cpu,int on){ if(is_online(cpu)==on)return 0; char p[80]; snprintf(p,sizeof p,"/sys/devices/system/cpu/cpu%d/online",cpu); int r=wrfile(p,on?"1":"0"); if(r)L("   cpu%d online=%d failed: %s\n",cpu,on,strerror(-r)); usleep(100000); return r; }

static int kmsg=-1;
static void drain_kmsg(int maxl,int hw){ char b[8192]; int n=0; if(kmsg<0)return; for(;;){ int r=read(kmsg,b,sizeof b-1); if(r<=0){ if(r<0&&errno==EPIPE)continue; break; } b[r]=0; char*m=strchr(b,';'); if(!m)continue; m++; char*e=strchr(m,'\n'); if(e)*e=0; if(strstr(m,"RDSEED")||strstr(m,"Zenbleed")||strstr(m,"UMIP")||strstr(m,"SVM disabled")||strstr(m,"LVT offset")||strstr(m,"unrecognized MSR"))continue; if(hw&&!strstr(m,"Hardware Error")&&!strstr(m,"mce:"))continue; if(n++<maxl) Q("   kmsg: %s\n",m); } if(n>maxl)Q("   kmsg: (+%d more)\n",n-maxl); }

// SMCA machine-check banks
static const char*bankname(u64 ipid){ u32 hw=(ipid>>32)&0xfff, ty=(ipid>>48)&0xffff; if(hw!=0xB0)return "other"; switch(ty){case 0:case 0x10:return"LS (load-store)";case 1:return"IF (instr fetch)";case 2:return"L2";case 3:return"DE (decode/uop cache)";case 5:return"EX (integer exec/PRF)";case 6:return"FP";case 7:return"L3";} return"core?"; }
static int mca_scan(int cpu,int clear,const char*tag){ int found=0; u64 cap=0; rdmsr(cpu,0x179,&cap); int nb=cap&0xff; if(nb>32)nb=32; for(int b=0;b<nb;b++){ u64 s=0,ds=0; rdmsr(cpu,0xC0002001+0x10*b,&s); rdmsr(cpu,0xC0002008+0x10*b,&ds); if((s>>63)||(ds>>63)){ u64 a=0,ip=0,sy=0,m=0; rdmsr(cpu,0xC0002002+0x10*b,&a); rdmsr(cpu,0xC0002005+0x10*b,&ip); rdmsr(cpu,0xC0002006+0x10*b,&sy); rdmsr(cpu,0xC0002003+0x10*b,&m); L("   ** MCA %s cpu%d bank%d [%s] status=%016lx xec=%lu addr=%016lx synd=%016lx misc=%016lx destat=%016lx ipid=%016lx\n",tag,cpu,b,bankname(ip),s,(s>>16)&0x3f,a,sy,m,ds,ip); found++; }
    else { u64 m=0; rdmsr(cpu,0xC0002003+0x10*b,&m); if(((m>>32)&0xfff)!=0 && clear==2) Q("   mca cpu%d bank%d misc=%016lx\n",cpu,b,m); }
    if(clear&&((s>>63)||(ds>>63))){ wrmsr(cpu,0xC0002001+0x10*b,0); wrmsr(cpu,0xC0002008+0x10*b,0);} } return found; }

// ------------------------------------------------------------------ shared area
typedef struct { u64 where,exp,got; } rec_t;
typedef struct {
  volatile u64 blocks,errors,ready,done,t0,tfirst,tend,first_blk; volatile u32 nrec; rec_t rec[12];
  u64 golden[64]; u64 deadline;
} sh_t;
static sh_t*sh; static u8*buf; static u8*code; static size_t code_small,code_mid,code_big; static u32 *perm;
#define BUFSZ (96ul<<20)

static void rec(u64 w,u64 e,u64 g){ u32 n=sh->nrec; if(n<12){ sh->rec[n]=(rec_t){w,e,g}; sh->nrec=n+1; } sh->errors++; if(!sh->tfirst){ sh->tfirst=__rdtsc(); sh->first_blk=sh->blocks; } }

// ------------------------------------------------------------------ tests
#ifdef SENS
static int flip_at=-1; static u64 flip_bit;
#define FLIP(i,v) do{ if((i)==flip_at) ((u64*)&(v))[0]^=flip_bit; }while(0)
#else
#define FLIP(i,v) do{}while(0)
#endif
// blk(seed) returns a digest that must equal the golden value from a good core.
#define NSEED 16
static const u64 pats[8]={0,~0ull,0x5555555555555555ull,0xaaaaaaaaaaaaaaaaull,0x00007fffffffffffull,0xffff800000000000ull,0x0123456789abcdefull,0xfedcba9876543210ull};
static u64 b_spin(u64 s){ return k_spin(200000+s); }
static void fillr(u64*r,u64 s,int n){ for(int i=0;i<n;i++) r[i]= s<8? pats[(s+(i&1)*(s&1))&7] : mix(s*977+i); }
static u64 b_prf(u64 s){ u64 r[14],e[14]; fillr(r,s,14); fillr(e,s,14); k_prfhold(r,3000); for(int i=0;i<14;i++) if(r[i]!=e[i]) rec(i,e[i],r[i]); return 0; }
static u64 b_mov(u64 s){ u64 r[14],e[14]; fillr(r,s,14); fillr(e,s,14); k_movelim(r,13*3000); for(int i=0;i<13;i++) if(r[i]!=e[i]) rec(i,e[i],r[i]); return 0; }
static u64 b_alu(u64 s){ u64 r[14]; fillr(r,s+8,14); k_alu(r,20000); u64 d=0; for(int i=0;i<14;i++) d=mix(d^r[i])+i; return d; }
static u64 b_mul(u64 s){ u64 a=mix(s+1)|1,b=mix(s+99)|1,d=0; for(int i=0;i<20000;i++){ FLIP(i,a); unsigned __int128 p=(unsigned __int128)a*b; u64 lo=p,hi=p>>64; d=d*33+(hi^(lo*3)); a=lo+i; b=hi|1; } return d; }
static u64 b_div(u64 s){ u64 a=mix(s+7),d=0; for(int i=1;i<6000;i++){ u64 q=mix(a+i)|0x10001; q>>=(i&31); u64 x=a/q,y=a%q; FLIP(i,x); if(x*q+y!=a) rec(i,a,x*q+y); d=d*31+x+y; a=mix(d+a); } return d; }
__attribute__((target("bmi,bmi2,lzcnt,popcnt"))) static u64 b_bmi(u64 s){ u64 a=mix(s+3),d=0; for(int i=0;i<30000;i++){ FLIP(i,a); d+=_pext_u64(a,d|0xff00ff)+_pdep_u64(d,a); d^=_lzcnt_u64(a|1)+_tzcnt_u64(a|(1ull<<40))+_mm_popcnt_u64(a); d+=_bzhi_u64(a,i&63)^_andn_u64(a,d); a=a*6364136223846793005ull+d; a^=a>>(i&31); } return d; }
static u64 b_agu(u64 s){ u64 e[4]={0},n=sh->errors; u64*t=(u64*)buf; u64 r=k_agu(t,2047,40000,e); if(r){ rec(e[2]|(e[3]<<32),e[0],e[1]); sh->errors=n+r; } return 0; }
static u64 b_frame(u64 s){ return k_frame(mix(s),mix(s+50),12000); }
static u64 b_stf(u64 s){ return k_stfwd(buf+32768,mix(s+5),40000); }
static u64 memt(size_t bytes,u64 s){ volatile u64*p=(volatile u64*)buf; size_t n=bytes/8; u64 k=s<8?pats[s]:mix(s); int addr=s>=8; for(size_t i=0;i<n;i++) p[i]=addr?(k^(i*0x9e3779b97f4a7c15ull)):k; for(size_t i=0;i<n;i++){ u64 e=addr?(k^(i*0x9e3779b97f4a7c15ull)):k, g=p[i]; if(__builtin_expect(g!=e,0)) rec(i*8,e,g); } return 0; }
static u64 b_l1d(u64 s){ for(int i=0;i<8;i++) memt(28<<10,s); return 0; }
static u64 b_l2(u64 s){ return memt(400<<10,s); }
static u64 b_l3(u64 s){ return memt(3<<20,s); }
static u64 b_dram(u64 s){ return memt(32<<20,s); }
static u64 b_chase(u64 s){ u32 i=s*131; u64 d=0; for(int k=0;k<60000;k++){ i=perm[i&0x7ffff]; d+=i; } return d; }
static u64 b_tlb(u64 s){ u64 i=s*977,d=0; for(int k=0;k<30000;k++){ i=(i*5+0x2f)&0x3fff; u64*p=(u64*)(buf+(16ul<<20)+i*4096+((i*64)&4095)); u64 g=*p; if(g!=(u64)p) rec(i,(u64)p,g); d++; } return d; }
static u64 b_vprf(u64 s){ u64 v[64] __attribute__((aligned(32))),e[64]; fillr(v,s,64); memcpy(e,v,sizeof v); k_vprfhold(v,2500); for(int i=0;i<64;i++) if(v[i]!=e[i]) rec(i,e[i],v[i]); return 0; }
__attribute__((target("avx2"))) static u64 b_vint(u64 s){ __m256i a=_mm256_set1_epi64x(mix(s)),b=_mm256_set_epi64x(s,mix(s+1),3,mix(s+2)),c=a; __m256i D=a; for(int i=0;i<30000;i++){ FLIP(i,a); D=_mm256_add_epi64(_mm256_add_epi64(D,_mm256_slli_epi64(D,5)),_mm256_xor_si256(a,c)); a=_mm256_add_epi32(_mm256_mullo_epi32(a,b),c); b=_mm256_shuffle_epi8(_mm256_xor_si256(b,a),_mm256_set1_epi64x(0x0706050403020100ull^(i&7))); c=_mm256_sub_epi64(_mm256_srli_epi64(a,7),_mm256_permute4x64_epi64(b,0x39)); } u64 o[4]; _mm256_storeu_si256((void*)o,_mm256_xor_si256(D,_mm256_xor_si256(a,_mm256_xor_si256(b,c)))); return mix(o[0])^mix(o[1]+1)^mix(o[2]+2)^mix(o[3]+3); }
__attribute__((target("avx2,fma"))) static u64 b_fma(u64 s){ __m256d a=_mm256_set_pd(1.1+s,1.2,1.3,1.4),b=_mm256_set1_pd(0.99991),c=_mm256_set_pd(.1,.2,.3,.4); __m256i D=_mm256_set1_epi64x(s); for(int i=0;i<40000;i++){ FLIP(i,a); D=_mm256_add_epi64(_mm256_add_epi64(D,_mm256_slli_epi64(D,5)),_mm256_xor_si256(_mm256_castpd_si256(a),_mm256_castpd_si256(c))); a=_mm256_fmadd_pd(a,b,c); c=_mm256_div_pd(_mm256_sqrt_pd(_mm256_add_pd(a,_mm256_set1_pd(2))),_mm256_set1_pd(3.7)); b=_mm256_sub_pd(_mm256_set1_pd(1.0),_mm256_mul_pd(c,_mm256_set1_pd(1e-3))); } u64 o[4]; _mm256_storeu_si256((void*)o,_mm256_xor_si256(D,_mm256_castpd_si256(a))); return mix(o[0])^mix(o[1]+1)^mix(o[2]+2)^mix(o[3]+3); }
static u64 b_x87(u64 s){ long double a=1.0L+s/7.0L,d=0; union{long double l; u64 q[2];}u={0}; u64 D=s; for(int i=1;i<8000;i++){ FLIP(i,a); d+=1.0L/(a*i); a=__builtin_sqrtl(a*a+d/i); u.l=a+d; D=D*33+u.q[0]+(u.q[1]&0xffff); } return D; }
__attribute__((target("aes,sha,sse4.1,pclmul"))) static u64 b_crypt(u64 s){ __m128i a=_mm_set_epi64x(mix(s),mix(s+1)),k=_mm_set_epi64x(3,mix(s+2)),h=a; __m128i D=a; for(int i=0;i<20000;i++){ FLIP(i,a); D=_mm_add_epi64(_mm_add_epi64(D,_mm_slli_epi64(D,5)),_mm_xor_si128(a,h)); a=_mm_aesenc_si128(a,k); k=_mm_xor_si128(_mm_aesdec_si128(k,a),_mm_set1_epi32(i)); h=_mm_sha256rnds2_epu32(h,a,k); h=_mm_xor_si128(h,_mm_clmulepi64_si128(a,h,0x10)); } u64 o[2]; _mm_storeu_si128((void*)o,_mm_xor_si128(D,_mm_xor_si128(a,h))); return mix(o[0])^o[1]; }
__attribute__((noinline)) static u64 rcall(u64 x,int n){ if(!n)return x; u64 r=rcall(x*3+n,n-1); __asm__ volatile("":"+r"(r)); return r*0x9e3779b97f4a7c15ull+(x^n); }
static u64 b_call(u64 s){ u64 d=s; for(int i=0;i<2500;i++) d=mix(d^rcall(d+i,1+(i%30))); return d; }
static u64 b_branch(u64 s){ u64 l=mix(s)|1,d=0; for(int i=0;i<60000;i++){ FLIP(i,d); l^=l<<13; l^=l>>7; l^=l<<17; switch(l&15){case 0:d+=l;break;case 1:d^=l;break;case 2:d=(d<<3)|(d>>61);break;case 3:d-=i;break;case 4:d*=3;break;case 5:d^=d>>9;break;case 6:d+=i*l;break;case 7:d=~d;break;case 8:d+=7;break;case 9:d^=0x55;break;case 10:d-=l>>3;break;case 11:d*=9;break;case 12:d^=d<<5;break;case 13:d+=d>>2;break;case 14:d=-d;break;default:d^=i;} if(l&(1u<<20))d+=3; if(l&(1u<<27))d^=0x1000; } return d; }
static u64 runjit(u8*c,u64 s,int reps){ u64 d=mix(s+11); for(int i=0;i<reps;i++) d=((u64(*)(u64))c)(d); return d; }
static u64 b_jsmall(u64 s){ return runjit(code,s,400); }                       // fits op cache
static u64 b_jmid(u64 s){ return runjit(code+(1<<20),s,25); }                  // misses op cache, fits L1I
static u64 b_jbig(u64 s){ return runjit(code+(2<<20),s,1); }                   // misses L1I, streams from L2/L3
static u64 b_atom(u64 s){ volatile u64*p=(volatile u64*)(buf+65536); p[0]=s; p[8]=mix(s); p[16]=0; u64 d=0; for(int i=0;i<15000;i++){ d+=__sync_fetch_and_add(&p[0],d|1); u64 o=p[8]; __sync_bool_compare_and_swap(&p[8],o,mix(o^i)); d^=__sync_lock_test_and_set(&p[16],d); } return d^p[8]; }
static u64 b_rep(u64 s){ u8*a=buf+(1<<20),*b=buf+(2<<20); size_t n=4096*(1+s); u64 d=0; for(int k=0;k<4;k++){ void*D=a; size_t c=n; __asm__ volatile("rep stosb":"+D"(D),"+c"(c):"a"((int)(s*17+k)):"memory"); for(size_t i=0;i<n;i+=512) ((u64*)a)[i/8]=mix(i+s+k); D=b; void*S=a; c=n; __asm__ volatile("rep movsb":"+D"(D),"+S"(S),"+c"(c)::"memory"); for(size_t i=0;i<n/8;i++) if(((u64*)a)[i]!=((u64*)b)[i]) rec(i*8,((u64*)a)[i],((u64*)b)[i]); d+=((u64*)b)[0]; } return d; }

extern void k_sysc(u64 *, u64);
static u64 b_sysc(u64 s){ u64 r[14],e[14]; fillr(r,s,14); fillr(e,s,14); k_sysc(r,3000); for(int i=0;i<14;i++) if(i!=0&&i!=2&&i!=10&&r[i]!=e[i]) rec(i,e[i],r[i]); return 0; }
static u64 b_pf(u64 s){ size_t n=64; u8*p=mmap(0,n*4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(p==MAP_FAILED)return 0; madvise(p,n*4096,MADV_NOHUGEPAGE); for(int k=0;k<4;k++){ for(size_t i=0;i<n;i++) *(volatile u64*)(p+i*4096+i*8)=mix(s+i+k); for(size_t i=0;i<n;i++){ u64 g=*(volatile u64*)(p+i*4096+i*8); if(g!=mix(s+i+k)) rec(i,mix(s+i+k),g); } madvise(p,n*4096,MADV_DONTNEED); for(size_t i=0;i<n;i+=7){ u64 g=*(volatile u64*)(p+i*4096+i*8); if(g) rec(1000+i,0,g); } } munmap(p,n*4096); return 0; }
static u64 b_ctx(u64 s){ u64 v[64] __attribute__((aligned(32))),e[64],r[14],q[14]; fillr(v,s,64); memcpy(e,v,sizeof v); fillr(r,s+3,14); memcpy(q,r,sizeof r); for(int k=0;k<100;k++){ k_vprfhold(v,20); sched_yield(); k_prfhold(r,20); sched_yield(); } for(int i=0;i<64;i++) if(v[i]!=e[i]) rec(i,e[i],v[i]); for(int i=0;i<14;i++) if(r[i]!=q[i]) rec(100+i,q[i],r[i]); return 0; }
static u64 b_shoot(u64 s){ return b_tlb(s); }
typedef struct { const char*name,*unit; u64(*f)(u64); int helper; } test_t;
static const test_t T[]={
 {"spin","loop/ALU baseline",b_spin},{"prfhold","integer register file (all 180 entries)",b_prf},{"movelim","renamer move elimination",b_mov},
 {"alu","integer ALU/bypass",b_alu},{"mul","integer multiplier",b_mul},{"div","integer divider",b_div},{"bmi","bit ops",b_bmi},
 {"agu","address generation + L1D load",b_agu},{"frame","push [rbp+x] frames (the sequence that faulted)",b_frame},{"stfwd","store-to-load forwarding",b_stf},
 {"l1d","L1 data cache",b_l1d},{"l2","L2 cache",b_l2},{"l3","L3 cache",b_l3},{"dram","memory path",b_dram},{"chase","dependent loads",b_chase},{"tlb","address translation",b_tlb},
 {"vprf","vector register file",b_vprf},{"vint","AVX2 integer",b_vint},{"fma","AVX2 FMA/div/sqrt",b_fma},{"x87","x87",b_x87},{"crypto","AES/SHA/CLMUL",b_crypt},
 {"call","call/return stack",b_call},{"branch","branch prediction/recovery",b_branch},
 {"jit-small","op-cache-resident code",b_jsmall},{"jit-mid","decoder + L1I (misses op cache)",b_jmid},{"jit-big","instruction fetch from L2/L3",b_jbig},
 {"atomic","locked ops",b_atom},{"rep","rep movs/stos microcode",b_rep},
 {"syscall","registers across syscalls",b_sysc},{"pgfault","page faults + unmap",b_pf},{"ctxsw","int+AVX registers across context switches",b_ctx,1},{"tlbshoot","translation under TLB shootdowns",b_shoot,2},
};
#define NT ((int)(sizeof T/sizeof*T))

static size_t jit(u8*p,int n,u64 seed){ u8*o=p; static const u8 R[8]={0,1,2,6,8,9,10,11}; // rax rcx rdx rsi r8-r11
#define B(x) (*p++=(u8)(x))
#define I32(x) do{u32 v_=(x);memcpy(p,&v_,4);p+=4;}while(0)
  for(int i=0;i<8;i++){ int r=R[i]; B(0x48|(r>>3)|(0)); B(0x89); B(0xC0|(7<<3)|(r&7)); /* mov r,rdi */ B(0x48|(r>>3)); B(0x81); B(0xC0|(r&7)); I32(mix(seed+i)); }
  for(int i=0;i<n;i++){ u64 h=mix(seed*1000003+i); int ai=h&7,a=R[ai],b=R[(ai+1+((h>>3)&3))&7]; u32 im=h>>32; switch((h>>6)%6){
    case 0: B(0x48|(a>>3)); B(0x81); B(0xC0|(a&7)); I32(im); break;                     // add a,imm32
    case 1: B(0x48|(a>>3)); B(0x81); B(0xF0|(a&7)); I32(im); break;                     // xor a,imm32
    case 2: B(0x48|((b>>3)<<2)|(a>>3)); B(0x01); B(0xC0|((b&7)<<3)|(a&7)); break;       // add a,b
    case 3: B(0x48|(a>>3)); B(0xC1); B(0xC0|(a&7)); B(1+(im%62)); break;                // rol a,imm8
    case 4: B(0x48|((a>>3)<<2)|(a>>3)); B(0x69); B(0xC0|((a&7)<<3)|(a&7)); I32(im|1); break; // imul a,a,odd
    case 5: B(0x48|((b>>3)<<2)|(a>>3)); B(0x31); B(0xC0|((b&7)<<3)|(a&7)); break; } }   // xor a,b
  for(int i=1;i<8;i++){ int r=R[i]; B(0x48|((r>>3)<<2)); B(i&1?0x31:0x01); B(0xC0|((r&7)<<3)); }
  B(0xC3); return p-o; }

static void setup(void){
  int pr=PROT_READ|PROT_WRITE, fl=MAP_SHARED|MAP_ANONYMOUS|MAP_POPULATE;
  sh=mmap(0,sizeof*sh,pr,fl,-1,0); buf=mmap(0,BUFSZ,pr,fl,-1,0); perm=mmap(0,(512ul<<10)*4,pr,fl,-1,0);
  code=mmap(0,4<<20,pr|PROT_EXEC,fl,-1,0);
  code_small=jit(code,300,1); code_mid=jit(code+(1<<20),5600,2); code_big=jit(code+(2<<20),150000,3);
  u32 n=512<<10; for(u32 i=0;i<n;i++)perm[i]=i; for(u32 i=n-1;i>0;i--){ u32 j=mix(i*7+3)%i; u32 t=perm[i];perm[i]=perm[j];perm[j]=t; }
}
static void prep(int t){ // per-test buffer contents, always written by a good core
  if(T[t].f==b_agu){ u64*p=(u64*)buf; for(int i=0;i<2048+128;i++)p[i]=(u64)&p[i]; }
  if(T[t].f==b_tlb||T[t].f==b_shoot){ for(u64 i=0;i<0x4000;i++){ u64*p=(u64*)(buf+(16ul<<20)+i*4096+((i*64)&4095)); *p=(u64)p; } }
}
static int simfault(int t){ return sim && sched_getcpu()>=6 && sched_getcpu()<=7 ? (T[t].f==b_agu?1:T[t].f==b_alu?2:T[t].f==b_mul?3:0):0; }

static u8 hstack[65536] __attribute__((aligned(64)));
static int helper(void*a){ int m=(int)(long)a; prctl(PR_SET_PDEATHSIG,SIGKILL); if(m==1){ u64 v[64]; fillr(v,0,64); for(;;){ k_vprfhold(v,15); for(int i=0;i<64;i++)v[i]=~v[i]; sched_yield(); } }
  pin(0,4); u8*p=buf+(90ul<<20); for(;;){ mprotect(p,1<<20,PROT_READ); mprotect(p,1<<20,PROT_READ|PROT_WRITE); } return 0; }
static void child(int t,int ssbd){
  ptrace(PTRACE_TRACEME,0,0,0); if(ssbd) prctl(PR_SET_SPECULATION_CTRL,PR_SPEC_STORE_BYPASS,PR_SPEC_DISABLE,0,0);
  mlockall(MCL_CURRENT); u64(*f)(u64)=T[t].f;
  f(0); f(1); f(9);                                  // fault everything in on a good core
  volatile u64*blocks=&sh->blocks; u64 dl; raise(SIGSTOP);
  if(T[t].helper) clone(helper,hstack+sizeof hstack,CLONE_VM|SIGCHLD,(void*)(long)T[t].helper);
  sh->t0=__rdtsc(); dl=sh->t0+sh->deadline; sh->ready=1; int sf=simfault(t);
  for(u64 n=*blocks;;n++){ u64 s=n%NSEED, g=f(s); if(sf==2&&n%50==49)g^=1ull<<47; if(sf==3&&n==5)for(;;)__asm__ volatile("pause"); if(sf==1&&n%40==39)*(volatile u64*)0x8000123400000000ull;
    if(g!=sh->golden[s]) rec(1000+s,sh->golden[s],g); *blocks=n+1; if(__rdtsc()>dl)break; }
  sh->tend=__rdtsc(); sh->done=1; __asm__ volatile("int3"); for(;;) __asm__ volatile("pause");
}

typedef struct { u64 blocks,errors; int exc,hung; double ttf,rate,mhz; } res_t;
static void dumpregs(const char*nm,int sig,siginfo_t*si,struct user_regs_struct*r){
  Q("   exc %s sig=%d(%s) code=%d addr=%p rip=%llx rsp=%llx rfl=%llx err=%lld\n",nm,sig,strsignal(sig),si->si_code,si->si_addr,r->rip,r->rsp,r->eflags,0ll);
  Q("     rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx rsi=%016llx rdi=%016llx rbp=%016llx\n",r->rax,r->rbx,r->rcx,r->rdx,r->rsi,r->rdi,r->rbp);
  Q("     r8 =%016llx r9 =%016llx r10=%016llx r11=%016llx r12=%016llx r13=%016llx r14=%016llx r15=%016llx\n",r->r8,r->r9,r->r10,r->r11,r->r12,r->r13,r->r14,r->r15);
}
static res_t runtest(int t,int cpu,double secs,int ssbd){
  res_t R={0}; R.ttf=-1; memset((void*)sh,0,sizeof*sh); prep(t); pin(0,GOOD); for(int s=0;s<NSEED;s++) sh->golden[s]=T[t].f(s);
  // the golden itself must be reproducible on a second good core
  pin(0,0); for(int s=0;s<NSEED;s++) if(T[t].f(s)!=sh->golden[s]) L("   !! golden for %s not reproducible on good cores\n",T[t].name);
  memset((void*)&sh->blocks,0,offsetof(sh_t,golden)); u64 budget=secs*tsc_hz,used=0,a0=0,m0=0,a1=0,m1=0; double firstexc=-1; int slow=0;
  rdmsr(cpu,0xE8,&a0); rdmsr(cpu,0xE7,&m0);
  while(used<budget && R.exc<25 && !R.hung){
    prep(t); sh->ready=sh->done=0; sh->deadline=budget-used; pid_t p=fork(); if(!p){ pin(0,GOOD); child(t,ssbd); _exit(0); }
    int ws; waitpid(p,&ws,0); if(!WIFSTOPPED(ws)){ L("   child setup failed ws=%x\n",ws); break; }
    if(WSTOPSIG(ws)!=SIGSTOP){ L("   !! %s faulted on a GOOD core during warm-up, sig %d\n",T[t].name,WSTOPSIG(ws)); kill(p,SIGKILL); waitpid(p,&ws,0); break; }
    pin(p,cpu); u64 q0=__rdtsc(); double start=now(), lim=(double)sh->deadline/tsc_hz+4; ptrace(PTRACE_CONT,p,0,0);
    for(;;){ int r=waitpid(p,&ws,WNOHANG); if(r==p)break; if(now()-start>lim){ R.hung=1; break; } petdog(); usleep(500); }
    u64 q1=__rdtsc();
    if(R.hung){ // runaway user loop (corrupted counter) or a core that stopped responding?
      L("   !! %s overran its deadline on cpu%d (ready=%lu blocks=%lu)\n",T[t].name,cpu,sh->ready,sh->blocks); kill(p,SIGSTOP); int got=0; for(int i=0;i<1500&&!got;i++){ petdog(); usleep(1000); got=waitpid(p,&ws,WNOHANG)==p; }
      if(!got||!WIFSTOPPED(ws)){ L("   !! cpu%d does not respond at all\n",cpu); break; }
      siginfo_t si; struct user_regs_struct g; memset(&si,0,sizeof si); ptrace(PTRACE_GETREGS,p,0,&g); L("   core still responds: the test loop ran away\n"); dumpregs(T[t].name,SIGSTOP,&si,&g); R.hung=0; R.exc+=5; if(firstexc<0)firstexc=(double)used/tsc_hz; pin(p,GOOD); kill(p,SIGKILL); waitpid(p,&ws,0); used+=q1-q0; continue; }
    if(WIFSTOPPED(ws)){ int sg=WSTOPSIG(ws); if(!(sg==SIGTRAP&&sh->done)){ siginfo_t si; struct user_regs_struct g; memset(&si,0,sizeof si); ptrace(PTRACE_GETSIGINFO,p,0,&si); ptrace(PTRACE_GETREGS,p,0,&g); if(R.exc<6) dumpregs(T[t].name,sg,&si,&g); if(firstexc<0) firstexc=(double)(used+(q1-q0))/tsc_hz; R.exc++; } }
    else { L("   child ended ws=%x\n",ws); R.exc++; }
    pin(p,GOOD); kill(p,SIGKILL); waitpid(p,&ws,0); used+=q1-q0; while(getpid()==1&&waitpid(-1,&ws,WNOHANG)>0); if(++slow>60)break;
  }
  if(!R.hung){ rdmsr(cpu,0xE8,&a1); rdmsr(cpu,0xE7,&m1); } R.mhz=m1>m0?(double)(a1-a0)/(m1-m0)*tsc_hz/1e6:0;
  R.blocks=sh->blocks; R.errors=sh->errors; if(sh->tfirst) R.ttf=(double)(sh->tfirst-sh->t0)/tsc_hz; if(R.ttf<0||(firstexc>=0&&firstexc<R.ttf)) R.ttf=firstexc>=0?firstexc:R.ttf;
  R.rate=used?R.blocks/((double)used/tsc_hz):0;
  for(u32 i=0;i<sh->nrec;i++) Q("   bad where=%lu exp=%016lx got=%016lx xor=%016lx\n",sh->rec[i].where,sh->rec[i].exp,sh->rec[i].got,sh->rec[i].exp^sh->rec[i].got);
  return R;
}

// ------------------------------------------------------------------ configs
typedef struct { const char*name; int cpu; int pstate; int cpboff; int opoff; int pfoff; int ssbd; int sib; double secs; } cfg_t;
static const cfg_t C[]={
 {"control: core 7, stock",        14,-1,0,0,0,0,0,0.7},
 {"core 3 (cpu6), stock boost",     6,-1,0,0,0,0,0,2.0},
 {"core 3 (cpu7), stock boost",     7,-1,0,0,0,0,0,1.0},
 {"core 3, boost off (3200)",       6, 0,1,0,0,0,0,1.5},
 {"core 3, P2 (2325)",              6, 2,1,0,0,0,0,1.5},
 {"core 3, P5 (1600)",              6, 5,1,0,0,0,0,1.5},
 {"core 3, P7 (800)",               6, 7,1,0,0,0,0,2.0},
 {"core 3, op cache off",           6,-1,0,1,0,0,0,1.5},
 {"core 3, prefetch bits off",      6,-1,0,0,1,0,0,1.5},
 {"core 3, SSBD",                   6,-1,0,0,0,1,0,1.5},
 {"core 3, 800 + op cache off",     6, 7,1,1,0,0,0,1.5},
 {"control: core 7, P7 + op cache off",14,7,1,1,0,0,0,0.5},
};
#define NC ((int)(sizeof C/sizeof*C))
static struct { int valid; u64 hwcr,ic,dc; } base[16];
static void applycfg(const cfg_t*c){ int sib=c->cpu^1; int cpus[2]={sib,c->cpu};
  // program both threads: the core runs at the higher request of the two
  for(int k=0;k<2;k++){ int u=cpus[k]; set_online(u,1); if(!base[u].valid){ rdmsr(u,0xC0010015,&base[u].hwcr); rdmsr(u,0xC0011021,&base[u].ic); rdmsr(u,0xC0011022,&base[u].dc); base[u].valid=1; }
    wrmsr(u,0xC0010015,c->cpboff?base[u].hwcr|(1ull<<25):base[u].hwcr);
    wrmsr(u,0xC0011021,c->opoff?base[u].ic|(1ull<<5):base[u].ic);
    wrmsr(u,0xC0011022,c->pfoff?base[u].dc|(1ull<<13)|(1ull<<15):base[u].dc);
    wrmsr(u,0xC0010062,c->pstate<0?0:c->pstate); }
  if(!c->sib) set_online(sib,0);
  u64 a=0,b=0,d=0,e=0; rdmsr(c->cpu,0xC0010015,&a); rdmsr(c->cpu,0xC0011021,&b); rdmsr(c->cpu,0xC0011022,&d); rdmsr(c->cpu,0xC0010063,&e);
  L("== config: %s [cpu%d] hwcr=%lx ic_cfg=%lx dc_cfg=%lx pstate_sta=%lu Tctl=%.1f\n",c->name,c->cpu,a,b,d,e,tctl()); }

// ------------------------------------------------------------------ steps
static void step_info(void){ char b[512]; u64 v; L("kernel cmdline: %s\n",cmdline); rdfile("/proc/version",b,sizeof b); L("%s\n",b);
  for(const char*const*p=(const char*const[]){"possible","present","online","nohz_full","isolated",0};*p;p++){ char f[80]; snprintf(f,sizeof f,"/sys/devices/system/cpu/%s",*p); rdfile(f,b,sizeof b); L("cpu %s: %s\n",*p,b); }
  L("TSC %.1f MHz  core mask SMN 0x5A870 = %08x  Tctl %.1f C  SMU CPU voltage %ld mV\n",tsc_hz/1e6,sim?0:smn_rd(0x5A870),tctl(),smu_q3(0x36,0));
  for(int i=0;i<8;i++){ v=0; rdmsr(0,0xC0010064+i,&v); u32 fid=v&0xff,did=(v>>8)&0x3f,vid=(v>>14)&0xff; L("pstatedef%d %016lx en=%lu %.0f MHz vid=%u (%.4f V)\n",i,v,v>>63,did?200.0*fid/did:0,vid,1.55-vid*0.00625); }
  u32 svi[]={0x5A00C,0x5A010,0x5A014,0x5A018}; for(int i=0;i<4;i++) Q("smn %05x = %08x\n",svi[i],smn_rd(svi[i])); }
static u32 mlist[4096]; static int nml;
static void mrange(u32 a,u32 b){ for(u32 r=a;r<=b&&nml<4096;r++) mlist[nml++]=r; }
static void step_msr(void){ mrange(0x10,0x10);mrange(0x1b,0x1b);mrange(0x48,0x49);mrange(0x8b,0x8b);mrange(0xfe,0xfe);mrange(0x174,0x17b);mrange(0x1d9,0x1de);mrange(0x200,0x20f);mrange(0x250,0x250);mrange(0x258,0x259);mrange(0x268,0x26f);mrange(0x277,0x277);mrange(0x2ff,0x2ff);mrange(0xda0,0xda0);
  mrange(0xC0000080,0xC0000084);mrange(0xC0000100,0xC0000110);mrange(0xC0000300,0xC0000302);mrange(0xC0000408,0xC000040a);mrange(0xC0002000,0xC000200a);for(int b=1;b<24;b++)mrange(0xC0002000+16*b,0xC000200a+16*b);mrange(0xC0010000,0xC00102ff);mrange(0xC0010400,0xC0010420);mrange(0xC0011000,0xC00110ff);
  int cpus[3]={2,14,6}; static u64 v[3][4096]; static u8 ok[3][4096]; set_online(14,1); set_online(6,1);
  for(int k=0;k<3;k++){ for(int i=0;i<nml;i++){ ok[k][i]=rdmsr(cpus[k],mlist[i],&v[k][i])==0; if((i&255)==0)petdog(); } L("msr scan cpu%d done\n",cpus[k]); }
  int d73=0,n=0; for(int i=0;i<nml;i++){ if(!ok[0][i]&&!ok[1][i]&&!ok[2][i])continue; n++; char a[3][24]; for(int k=0;k<3;k++) if(ok[k][i])snprintf(a[k],24,"%016lx",v[k][i]); else strcpy(a[k],"#GP"); int df=ok[1][i]!=ok[2][i]||(ok[1][i]&&v[1][i]!=v[2][i]); int dg=ok[0][i]!=ok[2][i]||(ok[0][i]&&v[0][i]!=v[2][i]); if(df)d73++; Q("msr %08x core1=%s core7=%s core3=%s%s\n",mlist[i],a[0],a[1],a[2],df&&dg?"  <-- core3 differs from both":df||dg?"  (differs)":""); }
  L("msr: %d readable, %d differ between core 7 and core 3\n",n,d73); }
static void step_idle(void){ set_online(6,1); int f=mca_scan(6,1,"at first online"); L("core 3 online and idle for 5 s (%d MCA records at start)\n",f); for(int i=0;i<50;i++){usleep(100000);petdog();} f=mca_scan(6,1,"after idle"); L("core 3 survived idle, %d new MCA records, SMU says core3=%ld MHz core7=%ld MHz\n",f,smu_q3(0x43,3),smu_q3(0x43,7)); set_online(6,0); }

#define NFIX 3
static int nsteps(void){ return NFIX+(sim?2:NC)*NT; }
static u8 sum[NC][NT]; // 0 not run 1 pass 2 fail 3 exception 4 hang/crash (this boot only)
static int lastcfg=-1;
static void dostep(int i){ if(i==0){step_info();return;} if(i==1){step_msr();return;} if(i==2){step_idle();return;}
  int c=(i-NFIX)/NT,t=(i-NFIX)%NT; if(c!=lastcfg){ if(lastcfg>=0&&C[lastcfg].cpu!=C[c].cpu){ set_online(C[lastcfg].cpu,0);} applycfg(&C[c]); lastcfg=c; }
  res_t r=runtest(t,C[c].cpu,sim?C[c].secs*0.1:C[c].secs,C[c].ssbd); int m=r.hung?0:mca_scan(C[c].cpu,1,T[t].name); s64 mv=smu_q3(0x36,0);
  const char*v=r.hung?"HUNG":r.exc?"EXCEPTION":r.errors?"WRONG RESULT":"ok"; sum[c][t]=r.hung?4:r.exc?3:r.errors?2:1;
  L("%-10s cpu%-2d %-12s blocks=%-9lu errs=%-7lu exc=%-3d mca=%d first=%.4fs %.0f blk/s %.0fMHz %ldmV  [%s]\n",T[t].name,C[c].cpu,v,r.blocks,r.errors,r.exc,m,r.ttf,r.rate,r.mhz,(long)mv,T[t].unit);
  if(r.hung){ L("core is stuck; rebooting to continue with the next step\n"); st.next_step=i+1; st.running=0; flushlog(); sleep(3); reboot(RB_AUTOBOOT); } }

static void loadmod(const char*p,const char*arg){ int f=open(p,O_RDONLY|O_CLOEXEC); if(f<0){ L("module %s missing\n",p); return; } if(syscall(SYS_finit_module,f,arg,0)&&errno!=EEXIST) L("module %s: %s\n",p,strerror(errno)); close(f); }
static char*arg(const char*k,char*o,int n){ char*p=strstr(cmdline,k); if(!p)return 0; p+=strlen(k); int i=0; while(*p&&*p!=' '&&i<n-1)o[i++]=*p++; o[i]=0; return o; }
static void finish(const char*why,int secs){ set_online(6,0); set_online(7,0); L("%s\n",why); flushlog(); for(int s=secs;s>0;s--){ printf("\rrebooting in %d s (normal CachyOS comes back by itself) ",s); fflush(stdout); petdog(); sleep(1);} printf("\n"); if(wdfd>=0){(void)!write(wdfd,"V",1);} if(sim)reboot(RB_POWER_OFF); reboot(RB_AUTOBOOT); for(;;)pause(); }

static int selftest(int cpu){ // unprivileged: run every kernel natively on a good core
  double a=now(); u64 x=__rdtsc(); usleep(200000); tsc_hz=(__rdtsc()-x)/(now()-a); setup(); int bad=0;
  for(int t=0;t<NT;t++){ res_t r=runtest(t,cpu,0.3,t&1); printf("%-10s blocks=%-8lu errs=%lu exc=%d hung=%d %.0f blk/s\n",T[t].name,r.blocks,r.errors,r.exc,r.hung,r.rate); bad+=r.errors||r.exc||r.hung||!r.blocks; llen=0; }
  printf("selftest cpu%d: %s\n",cpu,bad?"FAILED":"all kernels clean"); return bad; }

int main(int argc,char**argv){
  if(getpid()!=1) return argc>1? selftest(atoi(argv[1])):(puts("usage: diag CPU (selftest)"),1);
  mkdir("/dev",0755); mkdir("/proc",0555); mkdir("/sys",0555); mount("devtmpfs","/dev","devtmpfs",0,0); mount("proc","/proc","proc",0,0); mount("sysfs","/sys","sysfs",0,0);
  int c=open("/dev/console",O_RDWR); if(c>=0){dup2(c,0);dup2(c,1);dup2(c,2);} setvbuf(stdout,0,_IONBF,0); rdfile("/proc/cmdline",cmdline,sizeof cmdline); sim=strstr(cmdline,"diagsim=1")!=0;
  wrfile("/proc/sys/kernel/printk","3"); wrfile("/proc/sys/kernel/hung_task_timeout_secs","0");
  { double a=now(); u64 x=__rdtsc(); usleep(200000); tsc_hz=(__rdtsc()-x)/(now()-a); }
  posix_memalign((void**)&iob,4096,BLK); kmsg=open("/dev/kmsg",O_RDONLY|O_NONBLOCK|O_CLOEXEC); pcifd=open("/sys/bus/pci/devices/0000:00:00.0/config",O_RDWR|O_CLOEXEC);
  printf("\n\nBC-250 core 3 diagnostic -- nothing on your disk is mounted\n\n");
  loadmod("/m/nvme-keyring.ko",""); loadmod("/m/nvme-auth.ko",""); loadmod("/m/nvme-core.ko",""); loadmod("/m/nvme.ko","");
  char a[256]; if(arg("bc250log=",a,sizeof a)){ char dev[64]; unsigned long long o,t; unsigned n; if(sscanf(a,"%63[^,],%llu,%u,%llx",dev,&o,&n,&t)==4){ for(int i=0;i<100&&access(dev,R_OK|W_OK);i++)usleep(100000); logfd=open(dev,O_RDWR|O_DIRECT|O_CLOEXEC); logoff=o; nblk=n; token=t; if(logfd<0)printf("cannot open %s: %s\n",dev,strerror(errno)); else for(u32 i=0;i<nblk;i++) if(!tagged(i)){ printf("log area check FAILED at block %u: logging to disk disabled\n",i); close(logfd); logfd=-1; break; } } }
  if(logfd>=0&&rblk(0)==0&&iob->kind==1) memcpy(&st,iob->pay,sizeof st);
  if(st.next_blk==0) st.next_blk=1; if(st.complete){ memset(&st.next_step,0,4); st.complete=0; st.running=0; }
  st.boots++; printf("log area: %s\n",logfd>=0?"ok":"NOT AVAILABLE (screen only)");
  L("\n##### diag boot %u, resuming at step %u/%d\n",st.boots,st.next_step,nsteps());
  if(st.running){ int i=st.running-1; st.crashes++; if(i>=NFIX) L("!!!!! previous boot DIED during step %d: config '%s' test '%s'\n",i,C[(i-NFIX)/NT].name,T[(i-NFIX)%NT].name); else L("!!!!! previous boot DIED during fixed step %d\n",i); st.next_step=i+1; st.running=0;
    if(i>=NFIX){ u32 c=(i-NFIX)/NT; if(st.cfg_id!=c){ st.cfg_id=c; st.cfg_crashes=0; } if(++st.cfg_crashes>=3){ st.next_step=NFIX+(c+1)*NT; L("3 crashes in this config, moving on to the next one\n"); } } }
  drain_kmsg(40,1); flushlog();
  if(access("/sys/devices/system/cpu/cpu15",F_OK)) finish("Core 3 is not visible: the 8-core mask is not active (cold boot). Start CachyOS, reboot once, then choose this entry again.",30);
  if(st.crashes>12) finish("Too many crashes, stopping here.",30);
  setup(); struct pollfd pf={0,POLLIN,0}; struct termios tio; if(!tcgetattr(0,&tio)){ tio.c_lflag&=~(ICANON|ECHO); tcsetattr(0,TCSANOW,&tio); }
  printf("press q to stop early\n\n");
  for(int i=st.next_step;i<nsteps();i++){ if(poll(&pf,1,0)>0){ char k=0; if(read(0,&k,1)==1&&k=='q'){ st.running=0; finish("stopped by user",5);} }
    st.next_step=i; st.running=i+1; save_state(); petdog(); if(sim&&strstr(cmdline,"simcrash")&&i==NFIX+NT+3&&st.crashes==0){ printf("SIM: crashing now\n"); wrfile("/proc/sysrq-trigger","c"); } dostep(i); drain_kmsg(25,0); st.next_step=i+1; st.running=0; flushlog(); }
  printf("\n"); L("SUMMARY (this boot)  .=ok E=wrong result X=exception\n"); for(int k=0;k<NC;k++){ L("%-36s ",C[k].name); for(int t=0;t<NT;t++) L("%c","-.EXH"[sum[k][t]]); L("\n"); }
  st.complete=1; finish("ALL STEPS COMPLETE",60);
}
