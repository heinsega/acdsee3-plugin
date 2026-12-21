#ifndef IDE_SVG_BRIDGE_H
#define IDE_SVG_BRIDGE_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

void svg_bridge_init(const char *plugin_dir);
int svg_bridge_measure(const BYTE *data, DWORD size, UINT *width, UINT *height);
int svg_bridge_render_rgba(const BYTE *data, DWORD size, UINT width, UINT height,
                           void **pixmap,
                           const BYTE **rgba, UINT *out_w, UINT *out_h,
                           UINT *premultiplied);
int svg_bridge_render_rgba_cancel(const BYTE *data, DWORD size, UINT width, UINT height,
                                  void **pixmap,
                                  const BYTE **rgba, UINT *out_w, UINT *out_h,
                                  UINT *premultiplied, volatile LONG *cancel_flag);
void svg_bridge_pixmap_free(void *pixmap);
void svg_bridge_cancel_pending(void);
const char *svg_bridge_error(void);

#ifdef __cplusplus
}
#endif

#endif