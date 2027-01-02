#pragma once
#include "Systems/PortalSystem.h"
#include "render/PortalRenderBudget.h"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <unordered_set>
#include <utility>
#include <vector>
namespace rpge::render {
struct PortalViewNode {
 std::uint64_t pathId=0,parentPathId=0,portalId=0;
 std::uint32_t depth=0;
 PortalProjectedRect parentRelativeBounds{};
 Vec3 cameraPosition{};
 Quat cameraRotation{};
 std::vector<std::uint64_t> path;
 PortalTargetSignature targetSignature{};
};
struct PortalViewTreeConfig { std::uint32_t maxDepth=3,maxNodes=128; };
class PortalViewTree {
public:
 using ProjectAperture=std::function<bool(const Portal&,const Vec3&,const Quat&,PortalProjectedRect&)>;
 explicit PortalViewTree(PortalViewTreeConfig c={}):config_(sanitize(c)){}
 void setConfig(PortalViewTreeConfig c){config_=sanitize(c);}
 std::vector<PortalViewNode> build(const PortalSystem& portals,std::uint64_t rootId,
  const Vec3& rootPosition,const Quat& rootRotation,const ProjectAperture& project) const {
  std::vector<PortalViewNode> out;
  if(!rootId||!project||!finite(rootPosition)||!finite(rootRotation)) return out;
  std::vector<std::uint64_t> path;
  std::unordered_set<std::uint64_t> emitted;
  visit(portals,rootId,0,0,rootPosition,rootRotation.normalized(),
        {0,0,1,1},path,emitted,project,out);
  // A global depth sort makes the result directly consumable by a
  // deepest-first render/composition scheduler, even across sibling roots.
  std::stable_sort(out.begin(),out.end(),[](const PortalViewNode& a,const PortalViewNode& b){
   if(a.depth!=b.depth)return a.depth>b.depth;
   if(a.parentPathId!=b.parentPathId)return a.parentPathId<b.parentPathId;
   return a.pathId<b.pathId;
  });
  return out;
 }
private:
 PortalViewTreeConfig config_;
 static PortalViewTreeConfig sanitize(PortalViewTreeConfig c){
  c.maxDepth=std::min(c.maxDepth,32u); c.maxNodes=std::clamp(c.maxNodes,1u,4096u); return c;
 }
 static bool finite(const Vec3& v){return std::isfinite(v.x)&&std::isfinite(v.y)&&std::isfinite(v.z);}
 static bool finite(const Quat& q){return std::isfinite(q.lengthSquared())&&q.lengthSquared()>1e-12;}
 static PortalProjectedRect intersect(PortalProjectedRect a,const PortalProjectedRect& b){
  a.minX=std::max(a.minX,b.minX); a.minY=std::max(a.minY,b.minY);
  a.maxX=std::min(a.maxX,b.maxX); a.maxY=std::min(a.maxY,b.maxY); return a;
 }
 void visit(const PortalSystem& portals,std::uint64_t rootId,std::uint64_t parentId,
  std::uint32_t depth,const Vec3& cameraPosition,const Quat& cameraRotation,
  const PortalProjectedRect& parentBounds,std::vector<std::uint64_t>& path,
  std::unordered_set<std::uint64_t>& emitted,const ProjectAperture& project,
  std::vector<PortalViewNode>& out) const {
  if(depth>=config_.maxDepth||out.size()>=config_.maxNodes) return;
  for(const Portal& entry:portals.portals()){
   if(!entry.linkedPortalId||!portals.findPortal(entry.linkedPortalId)||out.size()>=config_.maxNodes) continue;
   PortalProjectedRect bounds{};
   if(!project(entry,cameraPosition,cameraRotation,bounds)) continue;
   bounds=intersect(bounds,{0.0,0.0,1.0,1.0});
   if(!(bounds.maxX>bounds.minX)||!(bounds.maxY>bounds.minY)) continue;
   path.push_back(entry.stableId);
   const auto pathId=PortalRenderBudgetPlanner::makePathId(rootId,path);
   if(!emitted.insert(pathId).second){path.pop_back();continue;}
   const auto index=portals.indexOf(entry.stableId);
   PortalViewNode node;
   node.pathId=pathId; node.parentPathId=parentId; node.portalId=entry.stableId;
   node.depth=depth+1; node.parentRelativeBounds=bounds; node.path=path;
   node.cameraPosition=portals.mapPosition(cameraPosition,index);
   node.cameraRotation=portals.mapRotation(cameraRotation,index).normalized();
   visit(portals,rootId,pathId,depth+1,node.cameraPosition,node.cameraRotation,
         bounds,path,emitted,project,out);
   out.push_back(std::move(node)); path.pop_back();
  }
 }
};
// Abstract target allocation contract. A Vulkan owner associates slot IDs with
// VkImage/VkImageView/framebuffer objects and destroys them only after retirement.
struct PortalTargetPoolKey {
 std::uint32_t width=0,height=0,format=0,usage=0;
 bool operator==(const PortalTargetPoolKey& o) const noexcept {
  return width==o.width&&height==o.height&&format==o.format&&usage==o.usage;
 }
};
struct PortalTargetPoolLease {
 std::uint64_t slotId=0,generation=0; PortalTargetPoolKey key{};
 explicit operator bool() const noexcept{return slotId!=0;}
};
class PortalTargetPoolPolicy {
 struct Slot {std::uint64_t id=0,generation=0,retireSerial=0;PortalTargetPoolKey key{};bool inUse=false;};
 std::vector<Slot> slots_; std::uint64_t nextId_=1;
 Slot* find(std::uint64_t id){for(auto& s:slots_)if(s.id==id)return &s;return nullptr;}
public:
 PortalTargetPoolLease acquire(const PortalTargetPoolKey& key,std::uint64_t completed){
  for(auto& s:slots_) if(!s.inUse&&s.retireSerial<=completed&&s.key==key){
   s.inUse=true;if(++s.generation==0)++s.generation;return{s.id,s.generation,s.key};
  }
  Slot s;s.id=nextId_++;if(!s.id)s.id=nextId_++;s.generation=1;s.key=key;s.inUse=true;
  slots_.push_back(s);return{s.id,s.generation,s.key};
 }
 bool retire(const PortalTargetPoolLease& l,std::uint64_t serial){
  Slot* s=find(l.slotId);if(!s||!s->inUse||s->generation!=l.generation)return false;
  s->inUse=false;s->retireSerial=serial;return true;
 }
 std::size_t slotCount()const noexcept{return slots_.size();}
 std::size_t inUseCount()const noexcept{
  return static_cast<std::size_t>(std::count_if(slots_.begin(),slots_.end(),[](const Slot&s){return s.inUse;}));
 }
};
struct PortalTemporalHistorySignature {
 std::uint64_t targetGeneration=0,transformRevision=0,contentRevision=0,lightingRevision=0,cameraRevision=0;
 std::uint32_t width=0,height=0,quality=0;
 bool operator==(const PortalTemporalHistorySignature&o)const noexcept{
  return targetGeneration==o.targetGeneration&&transformRevision==o.transformRevision&&
   contentRevision==o.contentRevision&&lightingRevision==o.lightingRevision&&
   cameraRevision==o.cameraRevision&&width==o.width&&height==o.height&&quality==o.quality;
 }
};
class PortalTemporalHistoryRegistry {
 struct Entry {PortalTemporalHistorySignature signature{};std::uint32_t read=0;std::uint64_t serial=0;bool initialized=false,valid=false;};
 std::unordered_map<std::uint64_t,Entry> entries_;
public:
 bool beginFrame(std::uint64_t id,const PortalTemporalHistorySignature& sig,std::uint64_t completed){
  if(!id)return false;auto& e=entries_[id];
  if(!e.initialized||!(e.signature==sig)){e={};e.signature=sig;e.initialized=true;return false;}
  return e.valid&&e.serial<=completed;
 }
 std::uint32_t readIndex(std::uint64_t id)const noexcept{auto i=entries_.find(id);return i==entries_.end()?0u:i->second.read;}
 std::uint32_t writeIndex(std::uint64_t id)const noexcept{return 1u-readIndex(id);}
 bool commit(std::uint64_t id,std::uint64_t serial){auto i=entries_.find(id);if(i==entries_.end())return false;
  i->second.read=1u-i->second.read;i->second.serial=serial;i->second.valid=true;return true;}
 void invalidate(std::uint64_t id)noexcept{auto i=entries_.find(id);if(i!=entries_.end())i->second.valid=false;}
 void eraseUnused(const std::unordered_set<std::uint64_t>& live,std::uint64_t completed){
  for(auto i=entries_.begin();i!=entries_.end();)if(!live.count(i->first)&&i->second.serial<=completed)i=entries_.erase(i);else++i;
 }
 std::size_t size()const noexcept{return entries_.size();}
};
} // namespace rpge::render
