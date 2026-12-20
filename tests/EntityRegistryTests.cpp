#include "core/EntityRegistry.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <string>

struct Position { int x=0; };
struct Name { std::string value; };

int main() {
    EntityRegistry registry;
    const EntityHandle first=registry.create();
    assert(registry.valid(first));
    registry.emplace<Position>(first,Position{42});
    registry.emplace<Name>(first,Name{"first"});
    assert(registry.get<Position>(first)->x==42);
    assert(registry.has<Name>(first));
    assert(registry.remove<Name>(first));
    assert(!registry.has<Name>(first));

    const EntityHandle second=registry.create();
    registry.emplace<Position>(second,Position{13});
    assert(second.index!=first.index);
    assert(registry.destroy(first));
    assert(!registry.valid(first));
    assert(registry.get<Position>(first)==nullptr);

    const EntityHandle reused=registry.create();
    assert(reused.index==first.index);
    assert(reused.generation!=first.generation);
    assert(!registry.destroy(first));
    registry.emplace<Position>(reused,Position{7});

    int visited=0;
    registry.each<Position>([&](EntityHandle,Position& p) {
        ++visited;
        p.x+=1;
    });
    assert(visited==2);
    assert(registry.view<Position>().size()==2);
    assert(registry.destroy(reused));
    assert(registry.destroy(second));
    assert(registry.size()==0);
}
