#include "runtime/RuntimeSystems.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>

using namespace rpge::runtime;

int main(){
    ProceduralGenerator a(12345),b(12345);
    assert(std::abs(a.random()-b.random())<1e-12);
    const auto height=a.heightField(32,32,Vec3(0,0,0),1.0,4.0,4,0.07);
    assert(height.valid()&&height.normals.size()==height.heights.size());
    const auto scatterA=a.scatter(Vec3(0,0,0),Vec3(20,0,20),1.0,80);
    ProceduralGenerator scatterB(12345);
    (void)scatterB;
    for(std::size_t i=0;i<scatterA.size();++i)
        for(std::size_t j=i+1;j<scatterA.size();++j)
            assert(length(sub(scatterA[i],scatterA[j]))>=0.999);

    AdaptiveNavMesh nav;
    NavConfig config;config.cellSize=1.0;config.agentRadius=0.0;
    nav.build(Vec3(0,0,0),Vec3(20,0,20),config,
        [](double,double,double& h){h=0.0;return true;});
    auto path=nav.findPath(Vec3(1,0,1),Vec3(18,0,18));
    assert(path.complete&&path.points.size()>=2);
    nav.setBlocked(Vec3(10,0,10),Vec3(2,1,2),true);
    assert(nav.needsRepath(path));
    auto detour=nav.findPath(Vec3(1,0,1),Vec3(18,0,18));
    assert(detour.complete);

    AIContext context;
    context.position=Vec3(0,0,0);
    context.velocity=Vec3(0,0,0);
    const auto force=Steering::seek(context.position,context.velocity,
                                    Vec3(10,0,0),SteeringParameters{});
    assert(force.x>0.0);

    int actionCount=0;
    auto action=std::make_unique<BehaviorAction>(
        [&](AIContext& ctx){ctx.set("visited",true);++actionCount;return NodeStatus::Success;});
    BehaviorSelector selector({});
    assert(action->tick(context)==NodeStatus::Success);
    assert(actionCount==1&&context.get<bool>("visited")&&*context.get<bool>("visited"));

    EntityRegistry registry;
    const auto entity=registry.create();
    AISystem ai;
    ai.add(entity,std::make_unique<BehaviorAction>(
        [](AIContext& ctx){ctx.set("ticks",static_cast<std::int64_t>(1));return NodeStatus::Success;}));
    Vec3 applied;
    ai.update(1.0/60.0,[&](EntityHandle,const AIContext&,const SteeringParameters&){applied.x+=1.0;});
    assert(ai.size()==1&&applied.x==1.0);

    VisualEffectsSystem effects(77);
    EffectEmitterConfig emitter;emitter.maxParticles=64;emitter.particleLife=2.0;
    emitter.emissionRate=0.0; // El test comprueba el burst manual, no la emisión continua.
    effects.configure(emitter);effects.emit(Vec3(0,1,0),16);
    assert(effects.particles().size()==16);
    effects.update(0.1);
    const auto gpu=effects.gpuSnapshot();
    assert(gpu.size()==16&&gpu.front().posLife[3]>0.0f);

    RuntimeScheduler scheduler;
    int jobs=0;
    for(int i=0;i<5;++i)scheduler.enqueue(WorkDomain::AI,[&]{++jobs;});
    WorkBudget budget;budget.maxCpuJobs=2;
    const auto first=scheduler.execute(WorkDomain::AI,budget);
    assert(first.cpuJobs==2&&first.deferredJobs==3&&jobs==2);
    const auto second=scheduler.execute(WorkDomain::AI,budget);
    assert(second.cpuJobs==2&&second.deferredJobs==1&&jobs==4);
    const auto third=scheduler.execute(WorkDomain::AI,budget);
    assert(third.cpuJobs==1&&third.deferredJobs==0&&jobs==5);
}