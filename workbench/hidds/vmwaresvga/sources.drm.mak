### Lists of source files, included by Makefiles

# Linux 6.18.44 drivers/gpu/drm/vmwgfx, with the AROS glue that stands in
# for the PCI/module/file layers. The DRM core, TTM and the Linux
# compatibility layer are drm.library (workbench/libs/drm).
AROS_VMWGFX_DRM_SOURCES = \
            drm/vmwgfx/ttm_object \
            drm/vmwgfx/vmwgfx_binding \
            drm/vmwgfx/vmwgfx_blit \
            drm/vmwgfx/vmwgfx_bo \
            drm/vmwgfx/vmwgfx_cmd \
            drm/vmwgfx/vmwgfx_cmdbuf \
            drm/vmwgfx/vmwgfx_cmdbuf_res \
            drm/vmwgfx/vmwgfx_context \
            drm/vmwgfx/vmwgfx_cotable \
            drm/vmwgfx/vmwgfx_cursor_plane \
            drm/vmwgfx/vmwgfx_devcaps \
            drm/vmwgfx/vmwgfx_drv \
            drm/vmwgfx/vmwgfx_execbuf \
            drm/vmwgfx/vmwgfx_fence \
            drm/vmwgfx/vmwgfx_gem \
            drm/vmwgfx/vmwgfx_gmr \
            drm/vmwgfx/vmwgfx_gmrid_manager \
            drm/vmwgfx/vmwgfx_ioctl \
            drm/vmwgfx/vmwgfx_irq \
            drm/vmwgfx/vmwgfx_kms \
            drm/vmwgfx/vmwgfx_ldu \
            drm/vmwgfx/vmwgfx_mob \
            drm/vmwgfx/vmwgfx_msg \
            drm/vmwgfx/vmwgfx_overlay \
            drm-aros/vmwgfx_page_dirty \
            drm/vmwgfx/vmwgfx_prime \
            drm/vmwgfx/vmwgfx_resource \
            drm/vmwgfx/vmwgfx_scrn \
            drm/vmwgfx/vmwgfx_shader \
            drm/vmwgfx/vmwgfx_simple_resource \
            drm/vmwgfx/vmwgfx_so \
            drm/vmwgfx/vmwgfx_stdu \
            drm/vmwgfx/vmwgfx_streamoutput \
            drm/vmwgfx/vmwgfx_surface \
            drm/vmwgfx/vmwgfx_system_manager \
            drm/vmwgfx/vmwgfx_ttm_buffer \
            drm/vmwgfx/vmwgfx_va \
            drm/vmwgfx/vmwgfx_validation \
            drm/vmwgfx/vmwgfx_vkms \
            drm-aros/vmwgfx_aros \
            drm-aros/vmwgfx_aros_init \

# The in-process libdrm: the ioctl shim and the KMS wrappers.
AROS_VMWGFX_LIBDRM_SOURCES = \
            libdrm/arosdrm \

# Mesa 26's winsys/svga/drm, built from the Mesa port tree (its AROS changes
# live in workbench/libs/mesa/mesa-26.0.0-aros.diff).
AROS_VMWGFX_WINSYS_SOURCES = \
            pb_buffer_simple_fenced \
            vmw_buffer \
            vmw_context \
            vmw_fence \
            vmw_msg \
            vmw_screen \
            vmw_screen_dri \
            vmw_screen_ioctl \
            vmw_screen_pools \
            vmw_screen_svga \
            vmw_surface \
            vmw_shader \
            vmw_query \

