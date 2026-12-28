// tw2de Vulkan helpers the Switch 2 plume backend does not implement yet.
// The OunceVK backend is the UnleashedRecomp-NX2 plume Vulkan source, adapted to
// this clone's RenderSwapChainDesc API. These entry points are declared by
// plume_render_interface.h and called from reNut when the Vulkan path is on.
#include "plume_render_interface.h"

namespace plume {
    void SetSwitchPipelineCacheSaveOnMiss(bool enabled) {
        (void)enabled;
    }

    void SetVulkanPipelineRobustnessOff(bool enabled) {
        (void)enabled;
    }

    bool VulkanPipelineRobustnessAvailable(const RenderDevice *device) {
        (void)device;
        return false;
    }
}
