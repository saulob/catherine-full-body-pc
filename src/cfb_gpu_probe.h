/* The graphics cards Vulkan offers the renderer, asked by the launcher off its UI thread. */
#ifndef CFB_GPU_PROBE_H
#define CFB_GPU_PROBE_H

#ifdef __cplusplus
extern "C" {
#endif

#define CFB_GPU_PROBE_MAX 16

typedef struct {
    int status;            /* CfbVulkanProbe::Status (gpu/shim/cfb_vulkan_probe.h) */
    unsigned api_version;  /* the instance's Vulkan version when it was asked, else 0 */
    int code;              /* the VkResult of the step that failed, 0 otherwise */
    int count;             /* usable cards in names, best first */
    char names[CFB_GPU_PROBE_MAX][256];
    char cause[320];       /* why Vulkan cannot run the game; empty when it can */
    char advice[320];
} CfbGpuProbe;

/* Never asserts and never ends the process for what Vulkan lacks. Enumerates only: no device is created and the shared
 * Vulkan dispatcher is left as it was found. Safe from any one thread at a time; calls are serialized. */
void cfb_gpu_probe(CfbGpuProbe *out);

/* The launcher's headless probe process (--cfb-gpu-probe <file>): asks Vulkan once and writes the answer to `file`
 * (UTF-8). 0 once written; the process is ended by the launcher if it does not finish. */
int cfb_gpu_probe_child(const char *result_file);

/* The internal option that starts the probe process. */
#define CFB_GPU_PROBE_OPTION "--cfb-gpu-probe"

#ifdef __cplusplus
}
#endif

#endif
