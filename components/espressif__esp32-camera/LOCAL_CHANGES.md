# Camera component local changes

This directory is a project override of `espressif/esp32-camera` 2.1.7. The
upstream source is kept intact except for the project changes below; the
override is selected by `main/idf_component.yml` so component downloads do
not discard them.

- `driver/cam_hal.c`: reset the receive state after a non-PSRAM `FB-OVF`;
  calculate the copy bound once; start the next RGB565 frame before handing the
  completed frame to the application when another frame slot is free. The
  original queue-first path is used when no slot is free.
- `driver/cam_hal.c`, `target/private_include/ll_cam.h`, and target `ll_cam.c`
  files: optional `CONFIG_CAMERA_RX_DIAGNOSTIC` records ISR EOF/VSYNC counts,
  queue drops, copy duration, and frame-start delay. It is disabled in normal
  firmware. `Kconfig` defines the switch.
- `driver/include/sensor.h`, `driver/sensor.c`, `driver/esp_camera.c`,
  `sensors/ov3660.c`, and `sensors/private_include/ov3660_settings.h`: add an
  OV3660-only 240x320 frame size and a centered 3:4 sensor window. The frame
  metadata and DMA allocation use the real portrait dimensions. The new enum
  value is appended so existing frame-size values keep their numeric IDs.

The receive timing is board-dependent. See
`docs/camera_rx_tuning_2026-10-10.md` for measured results and limits.

- `driver/cam_hal.c`: synchronize the full received PSRAM JPEG region and
  find its first EOI, align DMA frame slots to cache lines, and clear stale
  JPEG data with cache writeback/invalidation before DMA reuses a free slot.
- `Kconfig` and `target/esp32s3/ll_cam.c`: configure the internal JPEG DMA ring
  separately from RGB capture. This board uses a 2 KB ring with four 512-byte
  nodes; JPEG frame buffers stay in PSRAM. The BSP selects internal staging
  because direct PSRAM JPEG DMA still produced damaged images on this board.
- `driver/cam_hal.c`: when external task stacks are enabled, create the JPEG
  driver task with a PSRAM stack and delete it with the matching WithCaps API.
  RGB capture keeps its existing task allocation.
