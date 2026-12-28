// Compile one Vulkan GLSL shader to SPIR-V with the glslang linked into the Switch 2 build.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace renut::nxs {

// stage: 0 vertex, 1 fragment, 2 geometry, 3 compute. On failure, log holds glslang's message.
bool CompileGlslToSpirv(const std::string &glsl, int stage, std::vector<uint8_t> &spirv, std::string &log);

}  // namespace renut::nxs
