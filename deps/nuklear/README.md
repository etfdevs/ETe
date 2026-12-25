# Nuklear

Vendored copy of the single-header immediate-mode UI library.

- Source: https://github.com/Immediate-Mode-UI/Nuklear
- Commit: c8bfb4df1298c89056b4b597a9209034ac5201c0 (master, fetched 2026-11-28)
- License: public domain (see the license block at the top of `nuklear.h`)
- Upstream bundles `stb_truetype` and `stb_rect_pack` inside this header for font baking.

Only `nuklear_config.h` and `nuklear_impl.c` are local additions. The upstream
header should be updated by replacing `nuklear.h` wholesale and updating the
commit hash above.
