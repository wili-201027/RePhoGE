#include "Systems/PortalSystem.h"
#include "render/PortalViewTree.h"
#include <cassert>
#include <unordered_set>
int main(){
 PortalSystem p;rpge::render::PortalViewTree tree({3,32});
 auto project=[](const Portal&,const Vec3&,const Quat&,rpge::render::PortalProjectedRect&r){r={0.1,0.1,0.9,0.9};return true;};
 auto nodes=tree.build(p,42,Vec3(0,1,2),Quat(),project);
 assert(nodes.size()==14);for(std::size_t i=1;i<nodes.size();++i)assert(nodes[i-1].depth>=nodes[i].depth);
 assert(nodes.front().depth==3&&nodes.front().path.size()==3);
 rpge::render::PortalTargetPoolPolicy pool;rpge::render::PortalTargetPoolKey key{640,360,97,3};
 auto a=pool.acquire(key,0);assert(a&&pool.inUseCount()==1);assert(pool.retire(a,10));
 auto b=pool.acquire(key,9);assert(b.slotId!=a.slotId);assert(pool.retire(b,11));
 auto c=pool.acquire(key,10);assert(c.slotId==a.slotId&&c.generation!=a.generation);assert(!pool.retire(a,12));
 rpge::render::PortalTemporalHistoryRegistry h;rpge::render::PortalTemporalHistorySignature s;
 s.targetGeneration=c.generation;s.width=640;s.height=360;
 auto id=nodes.front().pathId;assert(!h.beginFrame(id,s,100));assert(h.readIndex(id)==0&&h.writeIndex(id)==1);
 assert(h.commit(id,101));assert(!h.beginFrame(id,s,100));assert(h.beginFrame(id,s,101));
 assert(h.readIndex(id)==1);auto changed=s;++changed.contentRevision;
 assert(!h.beginFrame(id,changed,101));assert(h.readIndex(id)==0);assert(h.commit(id,102));
 h.invalidate(id);assert(!h.beginFrame(id,changed,102));std::unordered_set<std::uint64_t> live;
 h.eraseUnused(live,102);assert(h.size()==0);
}
