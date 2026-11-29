#pragma once
#include <string>
#include <map>
#include <vector>
#include <functional>

// Simple but extensible chemistry engine based on mass-action kinetics.
class Chemistry {
public:
    // species concentrations
    std::map<std::string, double> species;

    struct Reaction {
        // stoichiometry: negative for reactants, positive for products
        std::map<std::string, double> stoich;
        double rate = 0.0; // forward rate constant
    };

    std::vector<Reaction> reactions;

    Chemistry() {
        // default simple A + B -> C
        species["A"] = 1.0;
        species["B"] = 1.0;
        species["C"] = 0.0;

        Reaction r;
        r.stoich["A"] = -1.0;
        r.stoich["B"] = -1.0;
        r.stoich["C"] = +1.0;
        r.rate = 0.4;
        reactions.push_back(r);
    }

    void step(double dt);

    void addSpecies(const std::string& name, double initial) { species[name] = initial; }
    void addReaction(const Reaction& r) { reactions.push_back(r); }
};
