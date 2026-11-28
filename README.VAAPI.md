# GNOME Remote Desktop 48.2 — VA-API MemFd -> AVC420 Fork

This branch adds a **VA-API VPP + H.264 (`AVC420`)** hardware encoding path for Wayland `MemFd` frames (plus Mesa `radeonsi` fixes and adaptive bitrate control), targeting GPUs whose Mesa/kernel driver does not expose DRM format modifiers (for example, AMD Polaris10 RX 470/480/570/580 on Mesa 25 / Linux 7.0).

## Why

When EGL/Vulkan cannot find DRM format modifiers, upstream `gnome-remote-desktop` falls back to PipeWire `MemFd` buffers and hardcodes CPU `CAPROGRESSIVE` encoding. During video playback over WAN/tunnel links (e.g., FRP / WireGuard), CPU `CAPROGRESSIVE` saturates both CPU and limited tunnel bandwidth.

Additionally, on Mesa `radeonsi` VA-API, `vaMapBuffer()` on `VAEncCodedBufferType` returns a linked list of `VACodedBufferSegment` nodes (`AUD` -> `SPS` -> `PPS` -> `Slice`); upstream `grd-encode-session-vaapi.c` only read the first segment.

## What Changed

1. **Multi-segment `VACodedBufferSegment` concatenation** (`src/grd-encode-session-vaapi.c`):
   Concatenates the full `VACodedBufferSegment` linked list when `va_segment->next != NULL` so complete H.264 AUD + SPS + PPS + slice NALUs are sent.
2. **Vulkan-less VA-API initialization & locking** (`src/grd-hwaccel-vaapi.[ch]`, `src/grd-rdp-renderer.c`):
   Probes `/dev/dri/renderD128..renderD135` even when `GrdVkDevice` is `NULL`, and synchronizes shared `VADisplay` access with a `GRecMutex`.
3. **`MemFd` -> VA-API VPP -> `AVC420` pipeline** (`src/grd-image-view-vaapi.[ch]`, `src/grd-rdp-view-creator-vaapi.[ch]`, `src/grd-rdp-render-context.c`, `src/grd-encode-session-vaapi.[ch]`):
   - Computes 64x64 tile damage via `GrdDamageDetectorSw` on CPU `MemFd` buffers.
   - Uploads damaged frames into a linear `VA_FOURCC_BGRX` VA surface and converts via `VAEntrypointVideoProc` (`VAProcColorStandardBT709`, `VA_SOURCE_RANGE_FULL`) to `NV12`.
   - Encodes single-stream `GRD_RDP_CODEC_AVC420` via `VAProfileH264High`, falling back to `CAPROGRESSIVE` if client does not support AVC or VPP fails.
4. **Adaptive QP rate control** (`src/grd-encode-session-vaapi.c`):
   Uses `VA_RC_CQP` + `slice_qp_delta` (`24..38`, initial `26`) driven by an EMA of encoded frame bitrate, keeping video smooth within constrained tunnel uplinks.

## Build & Install

```sh
meson setup build -Dman=false -Dsystemd=false -Dtests=false
ninja -C build
sudo ninja -C build install
```

Optional systemd user unit override (`/etc/systemd/user/gnome-remote-desktop.service.d/exec-override.conf`):

```ini
[Service]
ExecStart=
ExecStart=/usr/local/libexec/gnome-remote-desktop-daemon
# Optional bitrate target in kbps (default: 12000) or fixed QP (18..42):
# Environment=GRD_VAAPI_BITRATE_KBPS=8000
# Environment=GRD_VAAPI_QP=28
```

Then reload and restart:

```sh
systemctl --user daemon-reload
systemctl --user restart gnome-remote-desktop.service
```
