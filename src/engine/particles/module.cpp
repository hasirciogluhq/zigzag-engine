#include "engine/interface/create_interface.hpp"
#include "engine/particles/particle_system.hpp"

namespace zigzag {

ZIGZAG_EXPOSE_INTERFACE(CParticleSystem, IParticles, kParticlesInterface)
ZIGZAG_EXPOSE_INTERFACE(CParticleSystem2D, IParticles2D, kParticles2DInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
