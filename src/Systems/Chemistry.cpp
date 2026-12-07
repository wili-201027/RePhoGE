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
                const auto it = species.find(sp);
                const double conc = it != species.end() ? it->second : 0.0;
                // rate = k * prod([reactant]^|coeff|); order 1 keeps the old behaviour
                flux *= order == 1.0 ? conc : std::pow(conc, order);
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
