"""C++ simulation of the GLSL lanes between barriers. Does not exercise Vulkan."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parent
shader=(root/"topk/vulkan/sample_topk.comp").read_text()
shader=shader[shader.index("shared uvec2"):].replace("shared ","")
shader=shader.replace("void main() {","void group_step(uint group) {")
shader=shader.replace("uint lane=gl_LocalInvocationID.x, group=gl_WorkGroupID.x;",
                      "for (uint lane=0;lane<128;lane++) {")
shader=shader.replace("    barrier();","    } for (uint lane=0;lane<128;lane++) {",2)
shader=shader.replace("    // One invocation","    }\n    // One invocation")
shader=shader.replace("            uint i=lane","            for (uint lane=0;lane<128;lane++) { uint i=lane")
shader=shader.replace("            barrier();","            }")
shader=shader.replace("    if (lane<pc.k)", "    for (uint lane=0;lane<pc.k;lane++)")
prefix="""
#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>
using uint=unsigned int;
struct uvec2 { uint x,y; };
struct { uint count,k,first; int excluded; } pc;
std::vector<uint> data;
std::vector<uvec2> pairs;
void atomicOr(uint& x, uint y) { x|=y; }
"""
suffix="""
int main() {
    int runs=0;
    for (uint n:{65u,255u,256u,257u,248320u}) for (uint test=0;test<5;test++) {
        std::vector<uint> bits;
        std::vector<uvec2> ref;
        bool nonfinite=false;
        int excluded=test==2 ? 0 : -1;
        for (uint i=0;i<n;i++) {
            uint v=i*2654435769u;
            if (test==1) v=i%2 ? 0u : 0x80000000u;
            if (test==2) v=std::bit_cast<uint>(float(i%7));
            if (test==3) v=(i%2 ? 0x80000000u : 0u) | (i%65536);
            if (test==4) v=i==n-1 ? 0x7fc00000u : 0xff800000u;
            bits.push_back(v);
            if (!std::isfinite(std::bit_cast<float>(v))) nonfinite=true;
            else if (int(i)!=excluded) ref.push_back({i,v});
        }
        std::stable_sort(ref.begin(),ref.end(),[](uvec2 a,uvec2 b) {
            return std::bit_cast<float>(a.y)>std::bit_cast<float>(b.y);
        });
        for (uint k:{1u,20u,64u}) {
            data=bits;
            pc={n,k,1,excluded};
            for (;;) {
                uint groups=(pc.count+255)/256;
                pairs.resize(groups*k);
                for (uint g=0;g<groups;g++) group_step(g);
                if (groups==1) break;
                data.clear();
                for (auto p:pairs) {data.push_back(p.x);data.push_back(p.y);}
                pc.count=groups*k;
                pc.first=0;
            }
            assert((pairs[0].x>>31)==nonfinite);
            pairs[0].x&=~bad;
            for (uint j=0;j<k;j++) {
                if (j>=ref.size()) assert(pairs[j].x==empty);
                else assert(pairs[j].x==ref[j].x && pairs[j].y==ref[j].y);
            }
            runs++;
        }
    }
    printf("GLSL lane simulation vs stable CPU sort: %d cases passed\\n",runs);
}
"""
with tempfile.TemporaryDirectory() as d:
    exe=Path(d)/"check"
    subprocess.run(["c++","-Wall","-Wextra","-Werror","-std=c++20","-O2","-x","c++","-","-o",exe],
                   input=prefix+shader+suffix,text=True,check=True)
    subprocess.run([exe],check=True)
