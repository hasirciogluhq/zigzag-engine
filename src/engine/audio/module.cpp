#include "engine/audio/audio_system.hpp"
#include "engine/interface/create_interface.hpp"

namespace zigzag {

ZIGZAG_EXPOSE_INTERFACE(CAudioSystem, IAudio, kAudioInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
