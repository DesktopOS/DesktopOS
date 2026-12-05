#!/usr/bin/env python3
"""Writes the Khronos loader's loader.c and wsi.c with VK_DESKTOP_window_surface added. The loader
refuses instance extensions missing from a list generated from the registry, creates a surface
itself for each platform it knows, and routes any other instance-level function as if it took a
physical device, so a platform it does not know cannot be reached. See
ports/vulkan-loader/README.md."""

from __future__ import annotations

import argparse
import pathlib


def replace_once(text: str, before: str, after: str) -> str:
    if text.count(before) != 1:
        raise SystemExit(f"Vulkan loader patch no longer matches: {before[:60]!r}")
    return text.replace(before, after)


TRAMPOLINE = r"""

// Functions for the VK_DESKTOP_window_surface extension. Layers know nothing of it, so the
// trampoline goes straight to the terminator rather than down the layer chain.

static VkResult terminator_CreateWindowSurfaceDESKTOP(VkInstance instance,
                                                      const VkWindowSurfaceCreateInfoDESKTOP *pCreateInfo,
                                                      const VkAllocationCallbacks *pAllocator, VkSurfaceKHR *pSurface) {
    VkResult result = VK_SUCCESS;
    VkIcdSurface *icd_surface = NULL;
    loader_platform_thread_lock_mutex(&loader_lock);

    *pSurface = VK_NULL_HANDLE;
    struct loader_instance *loader_inst = loader_get_instance(instance);
    if (!loader_inst->enabled_extensions.khr_surface) {
        loader_log(loader_inst, VULKAN_LOADER_ERROR_BIT, 0,
                   "VK_KHR_surface extension not enabled. vkCreateWindowSurfaceDESKTOP not executed!");
        result = VK_ERROR_EXTENSION_NOT_PRESENT;
        goto out;
    }

    // The union holds the window after the base, as it holds every other platform's surface.
    _Static_assert(sizeof(VkIcdSurfaceWindowDESKTOP) <= sizeof(VkIcdSurfaceDisplay),
                   "the union holds a window surface");
    result = allocate_icd_surface_struct(loader_inst, sizeof(VkIcdSurfaceBase), sizeof(VkIcdSurfaceWindowDESKTOP),
                                         pAllocator, &icd_surface);
    if (VK_SUCCESS != result) {
        goto out;
    }
    icd_surface->base.platform = VK_ICD_WSI_PLATFORM_DESKTOP;
    ((VkIcdSurfaceWindowDESKTOP *)&icd_surface->base)->window = pCreateInfo->window;

    const struct loader_struct_type_info ci_types[] = {
        {VK_STRUCTURE_TYPE_WINDOW_SURFACE_CREATE_INFO_DESKTOP, sizeof(VkWindowSurfaceCreateInfoDESKTOP)},
    };
    result = copy_surface_create_info(loader_inst, icd_surface, pCreateInfo, sizeof(ci_types) / sizeof(ci_types[0]),
                                      ci_types, "VkWindowSurfaceCreateInfoDESKTOP", pAllocator);
    if (VK_SUCCESS != result) {
        goto out;
    }

    *pSurface = (VkSurfaceKHR)(uintptr_t)icd_surface;

out:
    cleanup_surface_creation(loader_inst, result, icd_surface, pAllocator);
    loader_platform_thread_unlock_mutex(&loader_lock);
    return result;
}

LOADER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkCreateWindowSurfaceDESKTOP(
    VkInstance instance, const VkWindowSurfaceCreateInfoDESKTOP *pCreateInfo, const VkAllocationCallbacks *pAllocator,
    VkSurfaceKHR *pSurface) {
    struct loader_instance *loader_inst = loader_get_instance(instance);
    if (NULL == loader_inst) {
        loader_log(NULL, VULKAN_LOADER_FATAL_ERROR_BIT | VULKAN_LOADER_ERROR_BIT | VULKAN_LOADER_VALIDATION_BIT, 0,
                   "vkCreateWindowSurfaceDESKTOP: Invalid instance "
                   "[VUID-vkCreateWindowSurfaceDESKTOP-instance-parameter]");
        abort(); /* Intentionally fail so user can correct issue. */
    }
    return terminator_CreateWindowSurfaceDESKTOP(loader_inst->instance, pCreateInfo, pAllocator, pSurface);
}
"""


def patch_loader(loader: pathlib.Path) -> str:
    """loader.c with its generated extension tables written in, the window surface among the
    instance extensions the loader knows."""
    tables = (loader / "generated/vk_loader_extensions.c").read_text()
    tables = replace_once(
        tables,
        "const char *const LOADER_INSTANCE_EXTENSIONS[] = {\n",
        "const char *const LOADER_INSTANCE_EXTENSIONS[] = {\n"
        "                                                  VK_DESKTOP_WINDOW_SURFACE_EXTENSION_NAME,\n",
    )
    text = (loader / "loader.c").read_text()
    return replace_once(
        text,
        '#include "vk_loader_extensions.c"\n',
        "#include <vulkan/vulkan_desktop.h>\n" + tables + "\n",
    )


def patch_wsi(loader: pathlib.Path) -> str:
    text = (loader / "wsi.c").read_text()
    text = replace_once(
        text,
        '#include "wsi.h"\n',
        '#include "wsi.h"\n\n#include <vulkan/vk_icd_desktop.h>\n\n'
        "LOADER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkCreateWindowSurfaceDESKTOP(VkInstance instance,\n"
        "    const VkWindowSurfaceCreateInfoDESKTOP *pCreateInfo, const VkAllocationCallbacks *pAllocator,\n"
        "    VkSurfaceKHR *pSurface);\n",
    )
    # A driver's own surface for a window is made when it is first asked about the surface, as for
    # every other platform; the driver's function is looked up by name, since the loader's dispatch
    # tables are generated from the registry, which does not know it.
    text = replace_once(
        text,
        "                default:\n                    // Not supported\n",
        "                case VK_ICD_WSI_PLATFORM_DESKTOP: {\n"
        "                    PFN_vkCreateWindowSurfaceDESKTOP create = (PFN_vkCreateWindowSurfaceDESKTOP)\n"
        "                        icd_term->scanned_icd->GetInstanceProcAddr(icd_term->instance,\n"
        '                                                                   "vkCreateWindowSurfaceDESKTOP");\n'
        "                    const VkWindowSurfaceCreateInfoDESKTOP *info =\n"
        "                        (const VkWindowSurfaceCreateInfoDESKTOP *)icd_surface->create_info;\n"
        "                    VkSurfaceKHR *made = &icd_term->surface_list.list[icd_surface->surface_index];\n"
        "                    result = create ? create(icd_term->instance, info, pAllocator, made)\n"
        "                                    : VK_ERROR_EXTENSION_NOT_PRESENT;\n"
        "                    break;\n"
        "                }\n\n"
        "                default:\n                    // Not supported\n",
    )
    text = replace_once(
        text,
        "bool wsi_swapchain_instance_gpa(struct loader_instance *loader_inst, const char *name, void **addr) {\n"
        "    *addr = NULL;\n",
        "bool wsi_swapchain_instance_gpa(struct loader_instance *loader_inst, const char *name, void **addr) {\n"
        "    *addr = NULL;\n\n"
        '    if (!strcmp("vkCreateWindowSurfaceDESKTOP", name)) {\n'
        "        *addr = loader_inst->enabled_extensions.khr_surface ? (void *)vkCreateWindowSurfaceDESKTOP : NULL;\n"
        "        return true;\n"
        "    }\n",
    )
    return text + TRAMPOLINE


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("loader", type=pathlib.Path, help="the loader's source directory")
    parser.add_argument("loader_output", type=pathlib.Path)
    parser.add_argument("wsi_output", type=pathlib.Path)
    args = parser.parse_args()

    args.loader_output.write_text(patch_loader(args.loader))
    args.wsi_output.write_text(patch_wsi(args.loader))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
