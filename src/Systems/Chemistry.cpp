#include "Chemistry.h"
#include <algorithm>
#include <cmath>

void Chemistry::step(double dt) {
    if (dt <= 0.0) return;

    // Explicit Euler integration of mass-action reactions
    std::map<std::string, double> deltaConcs;

    for (const auto& r : reactions) {
        // compute reaction rate = k * product([reactant]^|coeff|)
        double flux = r.rate;
        for (auto& kv : r.stoich) {
            if (kv.second < 0.0) {
                const std::string& sp = kv.first;
                double order = std::abs(kv.second);
                double conc = species.count(sp) ? species[sp] : 0.0;
                // for integer orders we raise conc^order; here we support order 1 for simplicity
                flux *= conc;
            }
        }

        // apply stoichiometry scaled by flux*dt
        for (auto& kv : r.stoich) {
            deltaConcs[kv.first] += kv.second * flux * dt;
        }
    }

    // apply deltas and clamp to zero
    for (auto& kv : deltaConcs) {
        species[kv.first] += kv.second;
        if (species[kv.first] < 0.0) species[kv.first] = 0.0;
    }
}
