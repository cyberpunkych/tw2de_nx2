/* posix_memalign was provided by switch_vulkan_stubs.c. Switch 2 links OunceVK
 * instead of those stubs, and FFmpeg still calls posix_memalign. */
#include <errno.h>
#include <malloc.h>
#include <stddef.h>

int posix_memalign(void **result, size_t alignment, size_t size) {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0 || alignment % sizeof(void *) != 0)
    return EINVAL;
  void *p = memalign(alignment, size);
  if (!p && size != 0)
    return ENOMEM;
  *result = p;
  return 0;
}
