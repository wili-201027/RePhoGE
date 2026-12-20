#pragma once

// Project-facing runtime systems: AI, steering, adaptive grid navigation,
// procedural generation, CPU visual effects and dynamic character movement.
// Deterministic systems use explicit seeds and fixed-step deltas.
#include "physics/CollisionQueries.h"
#include "core/EntityRegistry.h"
#include "modules/particles/ParticleGpuLayout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <deque>
#include <limits>
#include <memory>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace rpge::runtime {

using ::Vec3;
using rpge::physics::CollisionWorld;
using rpge::physics::CharacterController;
using rpge::physics::CharacterControllerConfig;

inline double dot(const Vec3& a,const Vec3& b) noexcept {
    return a.x*b.x+a.y*b.y+a.z*b.z;
}
inline Vec3 add(const Vec3& a,const Vec3& b) noexcept {
    return Vec3(a.x+b.x,a.y+b.y,a.z+b.z);
}
inline Vec3 sub(const Vec3& a,const Vec3& b) noexcept {
    return Vec3(a.x-b.x,a.y-b.y,a.z-b.z);
}
inline Vec3 mul(const Vec3& v,double s) noexcept {
    return Vec3(v.x*s,v.y*s,v.z*s);
}
inline double length(const Vec3& v) noexcept {return std::sqrt(dot(v,v));}
inline Vec3 normalize(const Vec3& v) noexcept {
    const double n=length(v);return n>1e-10&&std::isfinite(n)?mul(v,1.0/n):Vec3();
}
inline Vec3 clampMagnitude(const Vec3& v,double maximum) noexcept {
    const double n=length(v);return n>maximum&&n>1e-10?mul(v,maximum/n):v;
}

// -----------------------------------------------------------------------------
// Deterministic procedural generation
// -----------------------------------------------------------------------------
class Pcg32 {
public:
    explicit Pcg32(std::uint64_t seed=0x853c49e6748fea9bull,
                   std::uint64_t sequence=0xda3e39cb94b95bdbull) noexcept {
        state_=0;increment_=(sequence<<1u)|1u;next();state_+=seed;next();
    }
    std::uint32_t next() noexcept {
        const std::uint64_t old=state_;
        state_=old*6364136223846793005ull+increment_;
        const std::uint32_t x=static_cast<std::uint32_t>(((old>>18u)^old)>>27u);
        const std::uint32_t r=static_cast<std::uint32_t>(old>>59u);
        return (x>>r)|(x<<((-r)&31));
    }
    double unit() noexcept {return static_cast<double>(next())/4294967296.0;}
    double range(double low,double high) noexcept {return low+(high-low)*unit();}
    std::uint32_t bounded(std::uint32_t bound) noexcept {
        if(bound==0)return 0;
        const std::uint32_t threshold=static_cast<std::uint32_t>(-bound)%bound;
        for(;;){const auto r=next();if(r>=threshold)return r%bound;}
    }
private:
    std::uint64_t state_=0,increment_=1;
};

struct HeightField {
    std::uint32_t width=0,depth=0;
    Vec3 origin;
    double spacing=1.0;
    std::vector<float> heights;
    std::vector<Vec3> normals;
    bool valid()const noexcept {
        return width>=2&&depth>=2&&spacing>0.0&&
            heights.size()==static_cast<std::size_t>(width)*depth;
    }
    float at(std::uint32_t x,std::uint32_t z)const noexcept {
        return heights[static_cast<std::size_t>(z)*width+x];
    }
};

class ProceduralGenerator {
public:
    explicit ProceduralGenerator(std::uint64_t seed=1):seed_(seed),rng_(seed){}
    void reseed(std::uint64_t seed){seed_=seed;rng_=Pcg32(seed);}
    std::uint64_t seed()const noexcept{return seed_;}
    double random(double low=0.0,double high=1.0){return rng_.range(low,high);}

    // Smooth deterministic value noise and fractal octave composition.
    static double noise2D(double x,double z,std::uint64_t seed) noexcept {
        const auto hash=[seed](std::int64_t ix,std::int64_t iz){
            std::uint64_t v=seed^static_cast<std::uint64_t>(ix)*0x9E3779B185EBCA87ull;
            v^=static_cast<std::uint64_t>(iz)*0xC2B2AE3D27D4EB4Full;
            v^=v>>30;v*=0xBF58476D1CE4E5B9ull;v^=v>>27;
            v*=0x94D049BB133111EBull;v^=v>>31;
            return static_cast<double>(v>>11)*(1.0/9007199254740992.0)*2.0-1.0;
        };
        const auto smooth=[](double t){return t*t*t*(t*(t*6.0-15.0)+10.0);};
        const auto ix=static_cast<std::int64_t>(std::floor(x));
        const auto iz=static_cast<std::int64_t>(std::floor(z));
        const double fx=smooth(x-ix),fz=smooth(z-iz);
        const double a=hash(ix,iz),b=hash(ix+1,iz);
        const double c=hash(ix,iz+1),d=hash(ix+1,iz+1);
        const double top=a+(b-a)*fx,bottom=c+(d-c)*fx;
        return top+(bottom-top)*fz;
    }
    static double fractal2D(double x,double z,std::uint64_t seed,
                            unsigned octaves=5,double lacunarity=2.0,
                            double persistence=0.5) noexcept {
        octaves=std::clamp(octaves,1u,16u);
        double total=0.0,weight=0.0,amplitude=1.0,frequency=1.0;
        for(unsigned i=0;i<octaves;++i){
            total+=noise2D(x*frequency,z*frequency,seed+i*0x9E3779B97F4A7C15ull)*amplitude;
            weight+=amplitude;frequency*=lacunarity;amplitude*=persistence;
        }
        return weight>0.0?total/weight:0.0;
    }
    HeightField heightField(std::uint32_t width,std::uint32_t depth,
                            const Vec3& origin,double spacing,
                            double amplitude,unsigned octaves=5,
                            double frequency=0.02)const {
        HeightField field;field.width=width;field.depth=depth;
        field.origin=origin;field.spacing=spacing;
        if(width<2||depth<2||width>4096||depth>4096||
           !std::isfinite(spacing)||spacing<=0.0)return field;
        field.heights.resize(static_cast<std::size_t>(width)*depth);
        field.normals.resize(field.heights.size());
        for(std::uint32_t z=0;z<depth;++z)for(std::uint32_t x=0;x<width;++x){
            const double n=fractal2D((origin.x+x*spacing)*frequency,
                (origin.z+z*spacing)*frequency,seed_,octaves);
            field.heights[static_cast<std::size_t>(z)*width+x]=
                static_cast<float>(origin.y+n*amplitude);
        }
        for(std::uint32_t z=0;z<depth;++z)for(std::uint32_t x=0;x<width;++x){
            const auto left=x?x-1:x,right=std::min(x+1,width-1);
            const auto back=z?z-1:z,front=std::min(z+1,depth-1);
            const double dx=(field.at(right,z)-field.at(left,z))/
                (static_cast<double>(right-left)*spacing+1e-9);
            const double dz=(field.at(x,front)-field.at(x,back))/
                (static_cast<double>(front-back)*spacing+1e-9);
            field.normals[static_cast<std::size_t>(z)*width+x]=
                normalize(Vec3(-dx,1.0,-dz));
        }
        return field;
    }
    std::vector<Vec3> scatter(const Vec3& minimum,const Vec3& maximum,
                              double minDistance,std::size_t requested,
                              unsigned attemptsPerPoint=24) {
        std::vector<Vec3> points;
        if(minDistance<=0.0||requested==0||requested>100000)return points;
        const double cell=minDistance/std::sqrt(2.0);
        const int nx=std::max(1,static_cast<int>(std::ceil((maximum.x-minimum.x)/cell)));
        const int nz=std::max(1,static_cast<int>(std::ceil((maximum.z-minimum.z)/cell)));
        if(static_cast<std::uint64_t>(nx)*nz>4000000ull)return points;
        std::vector<int> grid(static_cast<std::size_t>(nx)*nz,-1);
        std::vector<std::size_t> active;
        const auto place=[&](const Vec3& p){
            const int gx=std::clamp(static_cast<int>((p.x-minimum.x)/cell),0,nx-1);
            const int gz=std::clamp(static_cast<int>((p.z-minimum.z)/cell),0,nz-1);
            const int reach=2;
            for(int z=std::max(0,gz-reach);z<=std::min(nz-1,gz+reach);++z)
                for(int x=std::max(0,gx-reach);x<=std::min(nx-1,gx+reach);++x){
                    const int idx=grid[static_cast<std::size_t>(z)*nx+x];
                    if(idx>=0&&length(sub(points[static_cast<std::size_t>(idx)],p))<minDistance)return false;
                }
            const auto index=points.size();points.push_back(p);
            grid[static_cast<std::size_t>(gz)*nx+gx]=static_cast<int>(index);
            active.push_back(index);return true;
        };
        place(Vec3(random(minimum.x,maximum.x),minimum.y,random(minimum.z,maximum.z)));
        while(!active.empty()&&points.size()<requested){
            const std::size_t activePos=rng_.bounded(static_cast<std::uint32_t>(active.size()));
            const Vec3 base=points[active[activePos]];bool found=false;
            for(unsigned attempt=0;attempt<attemptsPerPoint;++attempt){
                const double angle=random(0,6.283185307179586);
                const double radius=random(minDistance,2.0*minDistance);
                const Vec3 candidate(base.x+std::cos(angle)*radius,minimum.y,
                                     base.z+std::sin(angle)*radius);
                if(candidate.x<minimum.x||candidate.x>maximum.x||
                   candidate.z<minimum.z||candidate.z>maximum.z)continue;
                if(place(candidate)){found=true;break;}
            }
            if(!found){active[activePos]=active.back();active.pop_back();}
        }
        return points;
    }
private:
    std::uint64_t seed_;
    Pcg32 rng_;
};

// -----------------------------------------------------------------------------
// Navigation mesh: adaptive-resolution walkable tile graph with A* replanning.
// The grid is a robust runtime fallback and may later be baked into nav polygons.
// -----------------------------------------------------------------------------
struct NavConfig {
    double cellSize=0.5;
    double maxSlopeDegrees=48.0;
    double maxStepHeight=0.45;
    double agentRadius=0.35;
    std::uint32_t maxCells=4000000;
};
struct NavPath {
    std::vector<Vec3> points;
    std::uint64_t navRevision=0;
    bool complete=false;
};
class AdaptiveNavMesh {
public:
    using HeightQuery=std::function<bool(double,double,double&)>;
    void build(const Vec3& minimum,const Vec3& maximum,const NavConfig& config,
               const HeightQuery& heightQuery) {
        minimum_=minimum;maximum_=maximum;config_=config;
        const double cs=std::max(config.cellSize,0.05);
        width_=static_cast<std::uint32_t>(std::ceil((maximum.x-minimum.x)/cs))+1;
        depth_=static_cast<std::uint32_t>(std::ceil((maximum.z-minimum.z)/cs))+1;
        if(width_<2||depth_<2||
           static_cast<std::uint64_t>(width_)*depth_>config.maxCells){
            cells_.clear();width_=depth_=0;++revision_;return;
        }
        cells_.assign(static_cast<std::size_t>(width_)*depth_,Cell{});
        const double maxSlope=std::cos(config.maxSlopeDegrees*3.14159265358979323846/180.0);
        for(std::uint32_t z=0;z<depth_;++z)for(std::uint32_t x=0;x<width_;++x){
            double h=0.0;Cell& c=cells_[index(x,z)];
            c.walkable=heightQuery&&heightQuery(minimum.x+x*cs,minimum.z+z*cs,h)&&std::isfinite(h);
            c.height=h;
        }
        for(std::uint32_t z=0;z<depth_;++z)for(std::uint32_t x=0;x<width_;++x){
            Cell& c=cells_[index(x,z)];if(!c.walkable)continue;
            double maxGradient=0.0;
            for(const auto& d:Neighbours){
                const int nx=static_cast<int>(x)+d[0],nz=static_cast<int>(z)+d[1];
                if(!inside(nx,nz))continue;
                const Cell& n=cells_[index(nx,nz)];
                if(!n.walkable)continue;
                const double horizontal=cs*(d[0]&&d[1]?1.41421356237:1.0);
                maxGradient=std::max(maxGradient,std::abs(n.height-c.height)/horizontal);
                if(std::abs(n.height-c.height)>config.maxStepHeight)c.walkable=false;
            }
            if(1.0/std::sqrt(1.0+maxGradient*maxGradient)<maxSlope)c.walkable=false;
        }
        // Inflate obstacles and boundaries by the agent radius. This produces
        // a walkable-centre field for the configured capsule, not point navigation.
        const std::vector<Cell> baseCells = cells_;
        const int clearanceCells = static_cast<int>(std::ceil(
            std::max(config.agentRadius,0.0)/cs));
        const double radiusSquared = config.agentRadius*config.agentRadius;
        for(std::uint32_t z=0;z<depth_;++z)for(std::uint32_t x=0;x<width_;++x){
            Cell& cell=cells_[index(x,z)];
            if(!cell.walkable)continue;
            bool clear=true;
            for(int dz=-clearanceCells;dz<=clearanceCells&&clear;++dz)
                for(int dx=-clearanceCells;dx<=clearanceCells;++dx){
                    if(static_cast<double>(dx*dx+dz*dz)*cs*cs>radiusSquared+1e-9)continue;
                    const int nx=static_cast<int>(x)+dx,nz=static_cast<int>(z)+dz;
                    if(nx<0||nz<0||nx>=static_cast<int>(width_)||nz>=static_cast<int>(depth_)||
                       !baseCells[index(static_cast<std::uint32_t>(nx),static_cast<std::uint32_t>(nz))].walkable){
                        clear=false;break;
                    }
                }
            cell.walkable=clear;
        }
        ++revision_;
    }
    void setBlocked(const Vec3& center,const Vec3& halfExtents,bool blocked) {
        if(cells_.empty())return;
        const double inflate=std::max(config_.agentRadius,0.0);
        const int minX=static_cast<int>(std::floor((center.x-halfExtents.x-inflate-minimum_.x)/config_.cellSize));
        const int maxX=static_cast<int>(std::ceil((center.x+halfExtents.x+inflate-minimum_.x)/config_.cellSize));
        const int minZ=static_cast<int>(std::floor((center.z-halfExtents.z-inflate-minimum_.z)/config_.cellSize));
        const int maxZ=static_cast<int>(std::ceil((center.z+halfExtents.z+inflate-minimum_.z)/config_.cellSize));
        for(int z=std::max(0,minZ);z<=std::min(static_cast<int>(depth_)-1,maxZ);++z)
            for(int x=std::max(0,minX);x<=std::min(static_cast<int>(width_)-1,maxX);++x)
                cells_[index(x,z)].blocked=blocked;
        ++revision_;
    }

    NavPath findPath(const Vec3& start,const Vec3& goal)const {
        NavPath path;path.navRevision=revision_;
        if(cells_.empty())return path;
        const int sx=coordX(start.x),sz=coordZ(start.z),gx=coordX(goal.x),gz=coordZ(goal.z);
        if(!inside(sx,sz)||!inside(gx,gz))return path;
        const std::size_t startIndex=index(sx,sz),goalIndex=index(gx,gz);
        if(!walkable(startIndex)||!walkable(goalIndex))return path;
        struct Node{double f;std::size_t index;bool operator<(const Node& o)const{return f>o.f;}};
        const std::size_t count=cells_.size();
        std::vector<double> g(count,std::numeric_limits<double>::infinity());
        std::vector<std::size_t> parent(count,count);
        std::vector<std::uint8_t> closed(count,0);
        std::priority_queue<Node> open;
        g[startIndex]=0.0;open.push({heuristic(sx,sz,gx,gz),startIndex});
        while(!open.empty()){
            const auto current=open.top().index;open.pop();
            if(closed[current])continue;
            if(current==goalIndex)break;
            closed[current]=1;
            const int x=static_cast<int>(current%width_),z=static_cast<int>(current/width_);
            for(const auto& d:Neighbours){
                const int nx=x+d[0],nz=z+d[1];if(!inside(nx,nz))continue;
                const auto ni=index(nx,nz);if(closed[ni]||!walkable(ni))continue;
                if(d[0]&&d[1]&&(!walkable(index(x+d[0],z))||!walkable(index(x,z+d[1]))))continue;
                const double horizontal=config_.cellSize*(d[0]&&d[1]?1.41421356237:1.0);
                const double vertical=std::abs(cells_[ni].height-cells_[current].height);
                const double tentative=g[current]+horizontal+vertical*1.5;
                if(tentative>=g[ni])continue;
                g[ni]=tentative;parent[ni]=current;
                open.push({tentative+heuristic(nx,nz,gx,gz),ni});
            }
        }
        if(g[goalIndex]==std::numeric_limits<double>::infinity())return path;
        std::vector<std::size_t> reversed;
        for(std::size_t at=goalIndex;at!=count;at=parent[at]){
            reversed.push_back(at);if(at==startIndex)break;
        }
        if(reversed.back()!=startIndex)return path;
        for(auto it=reversed.rbegin();it!=reversed.rend();++it){
            const auto x=static_cast<std::uint32_t>(*it%width_),z=static_cast<std::uint32_t>(*it/width_);
            path.points.emplace_back(minimum_.x+x*config_.cellSize,cells_[*it].height,
                                     minimum_.z+z*config_.cellSize);
        }
        path.complete=true;return path;
    }
    bool needsRepath(const NavPath& path)const noexcept{return path.navRevision!=revision_;}
    std::uint64_t revision()const noexcept{return revision_;}
    std::size_t cellCount()const noexcept{return cells_.size();}
private:
    struct Cell{double height=0.0;bool walkable=false,blocked=false;};
    inline static constexpr std::array<std::array<int,2>,8> Neighbours={{
        {{1,0}},{{-1,0}},{{0,1}},{{0,-1}},{{1,1}},{{1,-1}},{{-1,1}},{{-1,-1}}
    }};
    std::size_t index(int x,int z)const{return static_cast<std::size_t>(z)*width_+static_cast<std::size_t>(x);}
    bool inside(int x,int z)const{return x>=0&&z>=0&&x<static_cast<int>(width_)&&z<static_cast<int>(depth_);}
    bool walkable(std::size_t i)const{return cells_[i].walkable&&!cells_[i].blocked;}
    int coordX(double x)const{return static_cast<int>(std::llround((x-minimum_.x)/config_.cellSize));}
    int coordZ(double z)const{return static_cast<int>(std::llround((z-minimum_.z)/config_.cellSize));}
    double heuristic(int x,int z,int gx,int gz)const{
        const int dx=std::abs(gx-x),dz=std::abs(gz-z);
        return config_.cellSize*(std::max(dx,dz)+(1.41421356237-1.0)*std::min(dx,dz));
    }
    Vec3 minimum_,maximum_;NavConfig config_;std::uint32_t width_=0,depth_=0;
    std::vector<Cell> cells_;std::uint64_t revision_=1;
};

// -----------------------------------------------------------------------------
// AI: blackboard, behavior trees, steering and tool APIs for external agents.
// -----------------------------------------------------------------------------
enum class NodeStatus:std::uint8_t{Success,Failure,Running};
using BlackboardValue=std::variant<bool,double,std::int64_t,std::string,Vec3>;
struct AIContext {
    Vec3 position,velocity,targetPosition;
    double deltaTime=0.0,elapsed=0.0;
    std::unordered_map<std::string,BlackboardValue> blackboard;
    template<class T>const T* get(const std::string& key)const{
        auto i=blackboard.find(key);return i==blackboard.end()?nullptr:std::get_if<T>(&i->second);
    }
    template<class T>void set(std::string key,T value){blackboard[std::move(key)]=BlackboardValue(std::move(value));}
};
class BehaviorNode {
public:virtual ~BehaviorNode()=default;virtual NodeStatus tick(AIContext&)=0;
};
class BehaviorAction final:public BehaviorNode{
public:using Fn=std::function<NodeStatus(AIContext&)>;
 explicit BehaviorAction(Fn fn):fn_(std::move(fn)){}
 NodeStatus tick(AIContext& c)override{return fn_?fn_(c):NodeStatus::Failure;}
private:Fn fn_;
};
class BehaviorSequence final:public BehaviorNode{
public:explicit BehaviorSequence(std::vector<std::unique_ptr<BehaviorNode>> children):children_(std::move(children)){}
 NodeStatus tick(AIContext& c)override{
    while(cursor_<children_.size()){
        const auto s=children_[cursor_]->tick(c);
        if(s==NodeStatus::Running)return s;
        if(s==NodeStatus::Failure){cursor_=0;return s;}
        ++cursor_;
    }cursor_=0;return NodeStatus::Success;
 }
private:std::vector<std::unique_ptr<BehaviorNode>> children_;std::size_t cursor_=0;
};
class BehaviorSelector final:public BehaviorNode{
public:explicit BehaviorSelector(std::vector<std::unique_ptr<BehaviorNode>> children):children_(std::move(children)){}
 NodeStatus tick(AIContext& c)override{
    while(cursor_<children_.size()){
        const auto s=children_[cursor_]->tick(c);
        if(s==NodeStatus::Running)return s;
        if(s==NodeStatus::Success){cursor_=0;return s;}
        ++cursor_;
    }cursor_=0;return NodeStatus::Failure;
 }
private:std::vector<std::unique_ptr<BehaviorNode>> children_;std::size_t cursor_=0;
};
struct SteeringParameters {
    double maxSpeed=5.0,maxForce=12.0,arrivalRadius=2.0,slowRadius=5.0;
    double separationRadius=2.0,neighborRadius=8.0;
};
class Steering {
public:
    static Vec3 seek(const Vec3& position,const Vec3& velocity,const Vec3& target,const SteeringParameters& p){
        return clampMagnitude(sub(mul(normalize(sub(target,position)),p.maxSpeed),velocity),p.maxForce);
    }
    static Vec3 flee(const Vec3& position,const Vec3& velocity,const Vec3& threat,const SteeringParameters& p){
        return clampMagnitude(sub(mul(normalize(sub(position,threat)),p.maxSpeed),velocity),p.maxForce);
    }
    static Vec3 arrive(const Vec3& position,const Vec3& velocity,const Vec3& target,const SteeringParameters& p){
        const Vec3 offset=sub(target,position);const double d=length(offset);
        if(d<=p.arrivalRadius)return mul(velocity,-1.0);
        const double speed=p.maxSpeed*(d<p.slowRadius?d/std::max(p.slowRadius,1e-6):1.0);
        return clampMagnitude(sub(mul(normalize(offset),speed),velocity),p.maxForce);
    }
    static Vec3 pursuit(const Vec3& position,const Vec3& velocity,const Vec3& target,
                        const Vec3& targetVelocity,const SteeringParameters& p){
        const double speed=std::max(p.maxSpeed,0.01);
        const double lookAhead=std::min(length(sub(target,position))/speed,2.0);
        return seek(position,velocity,add(target,mul(targetVelocity,lookAhead)),p);
    }
};
struct AIAgent {
    EntityHandle entity;
    AIContext context;
    SteeringParameters steering;
    std::unique_ptr<BehaviorNode> behavior;
    bool enabled=true;
};
class AISystem {
public:
    AIAgent& add(EntityHandle entity,std::unique_ptr<BehaviorNode> behavior={}){
        auto& agent=agents_[key(entity)];agent.entity=entity;agent.behavior=std::move(behavior);return agent;
    }
    bool remove(EntityHandle entity){return agents_.erase(key(entity))!=0;}
    AIAgent* find(EntityHandle entity){auto i=agents_.find(key(entity));return i==agents_.end()?nullptr:&i->second;}
    template<class Fn>void update(double dt,Fn&& applyForce){
        if(!std::isfinite(dt)||dt<=0.0)return;
        for(auto& pair:agents_){AIAgent& a=pair.second;if(!a.enabled)continue;
            a.context.deltaTime=dt;a.context.elapsed+=dt;
            if(a.behavior)a.behavior->tick(a.context);
            applyForce(a.entity,a.context,a.steering);
        }
    }
    std::size_t size()const noexcept{return agents_.size();}
private:
    static std::uint64_t key(EntityHandle h){return(static_cast<std::uint64_t>(h.generation)<<32)|h.index;}
    std::unordered_map<std::uint64_t,AIAgent> agents_;
};

// External AI integration uses named, permission-gated tools. The engine
// serializes tool execution on its owner thread; a network client never calls
// engine internals or receives raw pointers.
struct AITool {
    std::string name,description;
    std::function<bool(const std::string&,std::string&)> executeJson;
    bool enabled=true;
};
class AIToolRegistry {
public:
    bool registerTool(AITool tool){
        if(tool.name.empty()||!tool.executeJson)return false;
        return tools_.emplace(tool.name,std::move(tool)).second;
    }
    bool removeTool(const std::string& name){return tools_.erase(name)!=0;}
    bool execute(const std::string& name,const std::string& jsonArgs,
                 std::string& jsonResult,std::string& error)const{
        auto it=tools_.find(name);if(it==tools_.end()||!it->second.enabled){error="Unknown or disabled AI tool";return false;}
        return it->second.executeJson(jsonArgs,jsonResult);
    }
    std::vector<std::pair<std::string,std::string>> describe()const{
        std::vector<std::pair<std::string,std::string>> out;
        for(const auto& p:tools_)if(p.second.enabled)out.emplace_back(p.first,p.second.description);
        return out;
    }
private:std::unordered_map<std::string,AITool> tools_;
};

// -----------------------------------------------------------------------------
// Dynamic movement: acceleration, braking, gravity, jump and collision response.
// -----------------------------------------------------------------------------
struct MovementConfig{
    double maxSpeed=6.0,groundAcceleration=30.0,airAcceleration=8.0;
    double groundFriction=12.0,airDrag=0.15,gravity=22.0,jumpSpeed=7.5;
    double maxFallSpeed=45.0,stepHeight=0.25,groundProbe=0.12;
};
struct MovementInput{Vec3 moveDirection;bool jumpPressed=false;};
struct MovementState{
    Vec3 position,velocity,groundNormal{0,1,0};
    bool grounded=false,jumping=false;
};
class DynamicMovementController{
public:
    explicit DynamicMovementController(MovementConfig config={},CharacterControllerConfig capsule={})
        :config_(config),capsule_(capsule){}
    MovementState& state()noexcept{return state_;}
    const MovementState& state()const noexcept{return state_;}
    void setPosition(const Vec3& p){state_.position=p;}
    template<class CollisionWorldType>
    void update(const CollisionWorldType& world,const MovementInput& input,double dt){
        if(!std::isfinite(dt)||dt<=0.0)return;
        dt=std::min(dt,0.05);
        Vec3 wish=input.moveDirection;wish.y=0;wish=clampMagnitude(wish,1.0);
        const Vec3 target=mul(wish,config_.maxSpeed);
        const double accel=state_.grounded?config_.groundAcceleration:config_.airAcceleration;
        const Vec3 horizontal(state_.velocity.x,state_.velocity.y,state_.velocity.z);
        Vec3 velocity=state_.velocity;
        Vec3 horizontalVelocity(horizontal.x,0,horizontal.z);
        Vec3 delta=sub(target,horizontalVelocity);
        horizontalVelocity=add(horizontalVelocity,clampMagnitude(delta,accel*dt));
        if(length(wish)<1e-4){
            const double factor=std::max(0.0,1.0-(state_.grounded?config_.groundFriction:config_.airDrag)*dt);
            horizontalVelocity=mul(horizontalVelocity,factor);
        }
        velocity.x=horizontalVelocity.x;velocity.z=horizontalVelocity.z;
        if(input.jumpPressed&&state_.grounded){velocity.y=config_.jumpSpeed;state_.grounded=false;state_.jumping=true;}
        else velocity.y=std::max(-config_.maxFallSpeed,velocity.y-config_.gravity*dt);
        CharacterController controller(capsule_);
        const Vec3 displacement=mul(velocity,dt);
        auto moved=controller.move(world,state_.position,displacement);
        // Step-up is attempted only for a grounded horizontal obstacle. The
        // complete up/forward/down transaction is accepted only if it lands.
        if(moved.collided&&state_.grounded&&config_.stepHeight>0.0&&
           length(Vec3(displacement.x,0,displacement.z))>1e-5){
            const auto up=controller.move(world,state_.position,Vec3(0,config_.stepHeight,0));
            if(!up.collided){
                const auto forward=controller.move(world,up.position,Vec3(displacement.x,0,displacement.z));
                const auto down=controller.move(world,forward.position,
                    Vec3(0,-config_.stepHeight-config_.groundProbe,0));
                if(down.grounded){
                    moved.position=down.position;
                    moved.collided=forward.collided||down.collided;
                    moved.grounded=true;
                    moved.lastBlockingNormal=down.lastBlockingNormal;
                }
            }
        }
        state_.position=moved.position;
        if(moved.collided){
            const double into=dot(velocity,moved.lastBlockingNormal);
            if(into<0.0)velocity=sub(velocity,mul(moved.lastBlockingNormal,into));
        }
        const Vec3 probeCenter=add(state_.position,Vec3(0,-capsule_.height*0.5+capsule_.radius+config_.groundProbe*0.5,0));
        const auto ground=world.overlapSphere(probeCenter,capsule_.radius*0.25);
        state_.grounded=moved.grounded||!ground.empty();
        if(state_.grounded&&velocity.y<0.0){velocity.y=0.0;state_.jumping=false;}
        state_.groundNormal=moved.grounded?moved.lastBlockingNormal:Vec3(0,1,0);
        state_.velocity=velocity;
    }
private:
    MovementConfig config_;CharacterControllerConfig capsule_;MovementState state_;
};

// -----------------------------------------------------------------------------
// GPU-compatible CPU visual effects, with bounded pools and deterministic seed.
// -----------------------------------------------------------------------------
struct EffectParticle{
    Vec3 position,velocity;
    std::array<float,4> color{1,1,1,1};
    double age=0,life=1,size=0.1;
};
struct EffectEmitterConfig{
    std::size_t maxParticles=4096;
    double emissionRate=80.0,particleLife=1.0,speed=2.0,spread=0.3;
    Vec3 acceleration{0,-9.81,0};
    double drag=0.1,sizeStart=0.12,sizeEnd=0.0;
};
class VisualEffectsSystem{
public:
    explicit VisualEffectsSystem(std::uint64_t seed=1):rng_(seed){}
    void configure(EffectEmitterConfig config){config.maxParticles=std::clamp<std::size_t>(config.maxParticles,1,1000000);config_=config;particles_.reserve(config_.maxParticles);}
    void setEnabled(bool value)noexcept{enabled_=value;}
    void emit(const Vec3& origin,std::size_t count=1){
        if(!enabled_)return;
        for(std::size_t i=0;i<count&&particles_.size()<config_.maxParticles;++i){
            const double a=rng_.range(0,6.283185307179586),y=rng_.range(-config_.spread,config_.spread);
            const Vec3 direction=normalize(Vec3(std::cos(a),1.0+y,std::sin(a)));
            EffectParticle p;p.position=origin;p.velocity=mul(direction,config_.speed*rng_.range(0.7,1.3));
            p.life=std::max(config_.particleLife,0.01);p.size=config_.sizeStart;
            particles_.push_back(p);
        }
    }
    void update(double dt){
        if(!enabled_||!std::isfinite(dt)||dt<=0.0)return;
        dt=std::min(dt,0.05);emissionAccumulator_+=config_.emissionRate*dt;
        const auto requested=static_cast<std::size_t>(emissionAccumulator_);
        emissionAccumulator_-=requested;
        if(requested)emit(emitterOrigin_,requested);
        for(auto& p:particles_){
            p.velocity=add(p.velocity,mul(config_.acceleration,dt));
            p.velocity=mul(p.velocity,std::max(0.0,1.0-config_.drag*dt));
            p.position=add(p.position,mul(p.velocity,dt));p.age+=dt;
            const double t=std::clamp(p.age/p.life,0.0,1.0);
            p.size=config_.sizeStart+(config_.sizeEnd-config_.sizeStart)*t;
            p.color[3]=static_cast<float>(1.0-t);
        }
        particles_.erase(std::remove_if(particles_.begin(),particles_.end(),
            [](const EffectParticle& p){return p.age>=p.life;}),particles_.end());
    }
    void setEmitterOrigin(const Vec3& origin){emitterOrigin_=origin;}
    const std::vector<EffectParticle>& particles()const noexcept{return particles_;}
    std::vector<particles::GpuParticle> gpuSnapshot()const{
        std::vector<particles::GpuParticle> output;output.reserve(particles_.size());
        for(const auto& p:particles_){
            particles::GpuParticle g{};
            g.posLife[0]=static_cast<float>(p.position.x);g.posLife[1]=static_cast<float>(p.position.y);
            g.posLife[2]=static_cast<float>(p.position.z);g.posLife[3]=static_cast<float>(p.life-p.age);
            g.velAge[0]=static_cast<float>(p.velocity.x);g.velAge[1]=static_cast<float>(p.velocity.y);
            g.velAge[2]=static_cast<float>(p.velocity.z);g.velAge[3]=static_cast<float>(p.age);
            for(int i=0;i<4;++i)g.color[i]=p.color[i];
            g.sizeSeed[0]=static_cast<float>(p.size);g.sizeSeed[1]=static_cast<float>(config_.sizeEnd);
            output.push_back(g);
        }return output;
    }
private:
    Pcg32 rng_;EffectEmitterConfig config_;Vec3 emitterOrigin_;
    double emissionAccumulator_=0;bool enabled_=true;
    std::vector<EffectParticle> particles_;
};

// Per-frame scheduler with explicit task classes. CPU implementations always
// exist; optional accelerators are registered per task and may decline work.
enum class WorkDomain:std::uint8_t{Simulation,AI,Navigation,Geometry,Particles,PostProcess,WidgetRaster};
struct WorkBudget{
    std::uint32_t maxCpuJobs=0,maxGpuDispatches=0;
    double frameBudgetMs=4.0;
};
struct WorkStats{
    std::uint32_t cpuJobs=0,gpuDispatches=0,fallbacks=0;
    std::size_t deferredJobs=0;
};
class RuntimeScheduler{
public:
    using CpuTask=std::function<void()>;
    using GpuTask=std::function<bool(const std::vector<CpuTask>&)>;
    void registerGpu(WorkDomain domain,GpuTask task){gpu_[domain]=std::move(task);}
    void enqueue(WorkDomain domain,CpuTask task){
        if(task)queues_[domain].push_back(std::move(task));
    }
    std::size_t pending(WorkDomain domain)const{
        auto it=queues_.find(domain);return it==queues_.end()?0:it->second.size();
    }
    WorkStats execute(WorkDomain domain,const WorkBudget& budget){
        WorkStats stats;
        auto& queue=queues_[domain];
        auto gpu=gpu_.find(domain);
        if(!queue.empty()&&gpu!=gpu_.end()&&budget.maxGpuDispatches>0&&gpu->second){
            std::vector<CpuTask> batch(queue.begin(),queue.end());
            if(gpu->second(batch)){
                stats.gpuDispatches=1;
                queue.clear();
                return stats;
            }
            ++stats.fallbacks;
        }
        const std::size_t limit=budget.maxCpuJobs
            ?std::min<std::size_t>(queue.size(),budget.maxCpuJobs):queue.size();
        for(std::size_t i=0;i<limit;++i){
            CpuTask task=std::move(queue.front());queue.pop_front();
            if(task)task();
            ++stats.cpuJobs;
        }
        stats.deferredJobs=queue.size();
        return stats;
    }
private:
    std::unordered_map<WorkDomain,GpuTask> gpu_;
    std::unordered_map<WorkDomain,std::deque<CpuTask>> queues_;
};
} // namespace rpge::runtime
