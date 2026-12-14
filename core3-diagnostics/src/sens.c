// Does each kernel notice a single flipped bit half-way through a block?
#define SENS
#define main diag_main
#include "diag.c"
#undef main
int main(void){ setup(); pin(0,14); int bad=0; struct{const char*n;u64(*f)(u64);int len;}X[]={{"mul",b_mul,20000},{"div",b_div,6000},{"bmi",b_bmi,30000},{"vint",b_vint,30000},{"fma",b_fma,40000},{"x87",b_x87,8000},{"crypto",b_crypt,20000},{"branch",b_branch,60000}};
 for(unsigned t=0;t<sizeof X/sizeof*X;t++){ int hit=0,N=200; for(int k=0;k<N;k++){ u64 s=k%16; flip_at=-1; u64 g=X[t].f(s); sh->errors=0; flip_at=1+X[t].len/8+(mix(k)%(X[t].len*3/4)); flip_bit=1ull<<(mix(k+5)%(X[t].f==b_x87||X[t].f==b_fma?52:64)); hit+= X[t].f(s)!=g||sh->errors; } printf("%-9s notices %3d/%d flips\n",X[t].n,hit,N); bad+=hit<N*95/100; }
 { int hit=0; for(int k=0;k<400;k++){ u64 a[14],b[14]; fillr(a,k%16+8,14); k_alu(a,7000); memcpy(b,a,sizeof a); b[mix(k)%14]^=1ull<<(mix(k+9)%64); k_alu(a,7000); k_alu(b,7000); hit+=memcmp(a,b,sizeof a)!=0; } printf("alu       notices %3d/400 flips\n",hit); bad+=hit<360; }
 u64(*J[3])(u64)={b_jsmall,b_jmid,b_jbig}; const char*jn[3]={"jit-small","jit-mid","jit-big"}; size_t js[3]={code_small,code_mid,code_big}; for(int j=0;j<3;j++){ u8*c=code+((u64)j<<20); int hit=0,n=0; for(int k=0;n<60;k++){ size_t o=64+mix(k*31+j)%(js[j]-200); /* flip an imm32 byte of an add rax,imm32 (48 81 c0) or 49 81 cX */ while(!((c[o]==0x48||c[o]==0x49)&&c[o+1]==0x81&&(c[o+2]&0xf8)==0xc0)&&o<js[j]-60)o++; if(o>=js[j]-60)continue; n++; u64 g=J[j](k%16); c[o+3+(k&3)]^=1<<(k%8); hit+=J[j](k%16)!=g; c[o+3+(k&3)]^=1<<(k%8); } printf("%-9s notices %3d/60 flipped immediates\n",jn[j],hit); bad+=hit<57; }
 for(int t=0;t<NT;t++){ prep(t); u64 d[16]; int same=0; for(int s=0;s<16;s++){ d[s]=T[t].f(s); for(int j=0;j<s;j++)same+=d[j]==d[s]; } if(same&&d[0]) {printf("%-9s %d digest collisions\n",T[t].name,same); if(T[t].f!=b_tlb)bad++;} }
 puts(bad?"SENSITIVITY: PROBLEMS":"SENSITIVITY: OK"); return bad; }
