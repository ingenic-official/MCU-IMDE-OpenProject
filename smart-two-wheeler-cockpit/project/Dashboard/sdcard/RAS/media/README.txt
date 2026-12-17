This directory is intended for user media and optional decorative resources.

Do not place the full-screen hot path here yet. PSRAM scanout and LVGL rendering
should not wait for SD reads. New media should be preloaded by a low-priority
worker or converted to a small LVGL image before being used as a live layer.
