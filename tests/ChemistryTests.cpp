#include "Systems/Chemistry.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>

namespace {
bool close(double left, double right) {
    return std::abs(left - right) < 1e-10;
}
}

int main() {
    // A large explicit-Euler step must not consume more reactant than exists.
    Chemistry capped;
    capped.species = {{"A", 1.0}, {"B", 1.0}, {"C", 0.0}};
    capped.reactions.clear();
    Chemistry::Reaction fastReaction;
    fastReaction.stoich = {{"A", -1.0}, {"B", -1.0}, {"C", 1.0}};
    fastReaction.rate = 50.0;
    capped.addReaction(fastReaction);
    capped.step(1.0);
    assert(close(capped.species["A"], 0.0));
    assert(close(capped.species["B"], 0.0));
    assert(close(capped.species["C"], 1.0));

    // Two reactions competing for A are scaled together, without order bias.
    Chemistry competing;
    competing.species = {{"A", 1.0}, {"B", 0.0}, {"C", 0.0}};
    competing.reactions.clear();
    Chemistry::Reaction first;
    first.stoich = {{"A", -1.0}, {"B", 1.0}};
    first.rate = 1.0;
    Chemistry::Reaction second;
    second.stoich = {{"A", -1.0}, {"C", 1.0}};
    second.rate = 1.0;
    competing.addReaction(first);
    competing.addReaction(second);
    competing.step(1.0);
    assert(close(competing.species["A"], 0.0));
    assert(close(competing.species["B"], 0.5));
    assert(close(competing.species["C"], 0.5));

    // Non-unit stoichiometric coefficients constrain the limiting reactant.
    Chemistry nonUnit;
    nonUnit.species = {{"A", 0.6}, {"B", 1.5}, {"C", 0.0}};
    nonUnit.reactions.clear();
    Chemistry::Reaction ratio;
    ratio.stoich = {{"A", -2.0}, {"B", -1.0}, {"C", 1.0}};
    ratio.rate = 10.0;
    nonUnit.addReaction(ratio);
    nonUnit.step(1.0);
    assert(close(nonUnit.species["A"], 0.0));
    assert(close(nonUnit.species["B"], 1.2));
    assert(close(nonUnit.species["C"], 0.3));

    // Invalid time steps are no-ops.
    const double beforeA = nonUnit.species["A"];
    const double beforeC = nonUnit.species["C"];
    nonUnit.step(-1.0);
    assert(close(nonUnit.species["A"], beforeA));
    assert(close(nonUnit.species["C"], beforeC));
}
