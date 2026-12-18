// A ".cpp" script for the tests of step 1 (doc/plan-single-aot-mode.md). Tick writes the flags of
// the compile that built this code into Position. The AOT build and a run-time override use this one file.
#include "Actor.h"
#include "ConfigProbe.h"

class ConfigProbeActor : public Actor
{
public:
    ConfigProbeActor() : Actor("ConfigProbeActor") {}

    void Tick(float) override
    {
        const ConfigFacts f = config_facts();
        Position = Vec3(static_cast<float>(f.ndebug), static_cast<float>(f.optimize), static_cast<float>(f.probe_size));
    }
};
