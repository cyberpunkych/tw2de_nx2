#include "renut_engine/gpu/nx_shaders/glsl_spirv.h"

#include <mutex>

#include <glslang/Include/glslang_c_interface.h>
#include <glslang/Public/resource_limits_c.h>

namespace renut::nxs {
namespace {

std::once_flag g_glslang_once;

glslang_stage_t StageOf(int stage) {
  switch (stage) {
  case 0:
    return GLSLANG_STAGE_VERTEX;
  case 1:
    return GLSLANG_STAGE_FRAGMENT;
  case 2:
    return GLSLANG_STAGE_GEOMETRY;
  default:
    return GLSLANG_STAGE_COMPUTE;
  }
}

}  // namespace

bool CompileGlslToSpirv(const std::string &glsl, int stage, std::vector<uint8_t> &spirv, std::string &log) {
  std::call_once(g_glslang_once, [] { glslang_initialize_process(); });
  spirv.clear();
  log.clear();

  glslang_input_t input{};
  input.language = GLSLANG_SOURCE_GLSL;
  input.stage = StageOf(stage);
  input.client = GLSLANG_CLIENT_VULKAN;
  input.client_version = GLSLANG_TARGET_VULKAN_1_2;
  input.target_language = GLSLANG_TARGET_SPV;
  input.target_language_version = GLSLANG_TARGET_SPV_1_5;
  input.code = glsl.c_str();
  input.default_version = 460;
  input.default_profile = GLSLANG_NO_PROFILE;
  input.force_default_version_and_profile = 0;
  input.forward_compatible = 0;
  input.messages = GLSLANG_MSG_DEFAULT_BIT;
  input.resource = glslang_default_resource();

  glslang_shader_t *shader = glslang_shader_create(&input);
  if (!shader) {
    log = "glslang_shader_create failed";
    return false;
  }
  if (!glslang_shader_preprocess(shader, &input) || !glslang_shader_parse(shader, &input)) {
    log = glslang_shader_get_info_log(shader);
    const char *debug = glslang_shader_get_info_debug_log(shader);
    if (debug && debug[0]) {
      log += "\n";
      log += debug;
    }
    glslang_shader_delete(shader);
    return false;
  }

  glslang_program_t *program = glslang_program_create();
  glslang_program_add_shader(program, shader);
  if (!glslang_program_link(program, GLSLANG_MSG_SPV_RULES_BIT | GLSLANG_MSG_VULKAN_RULES_BIT)) {
    log = glslang_program_get_info_log(program);
    glslang_program_delete(program);
    glslang_shader_delete(shader);
    return false;
  }
  glslang_program_SPIRV_generate(program, input.stage);
  const size_t words = glslang_program_SPIRV_get_size(program);
  if (words < 5) {
    log = glslang_program_SPIRV_get_messages(program);
    if (log.empty())
      log = "SPIR-V generation produced no module";
    glslang_program_delete(program);
    glslang_shader_delete(shader);
    return false;
  }
  spirv.resize(words * sizeof(uint32_t));
  glslang_program_SPIRV_get(program, reinterpret_cast<unsigned int *>(spirv.data()));
  const char *messages = glslang_program_SPIRV_get_messages(program);
  if (messages && messages[0])
    log = messages;
  glslang_program_delete(program);
  glslang_shader_delete(shader);
  return true;
}

}  // namespace renut::nxs
