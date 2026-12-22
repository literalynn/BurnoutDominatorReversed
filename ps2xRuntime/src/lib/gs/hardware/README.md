# Hardware renderer

The second GS engine (`renderer = fast`): the GPU's rasterizer draws the primitives into images that stand for the frame buffers in local memory. It asks much less of a weak graphics card than paraLLEl-GS, which works the GS out pixel by pixel in compute shaders. `../gs_hardware_backend.cpp` connects it to the runtime.

The files are from [ps2-port-engine](https://github.com/danielgomesvieira2000/ps2-port-engine) (Daniel Gomes Vieira, MIT, see `LICENSE`) at commit `65c46e975a0c7f2c2eef67d283c97fe856a8040e`: `gs*`, `gs_decode.h` and `gpu_bridge*` from `host/`, the rest from `gpu/`. They are copied, not fetched, because this project uses a part of that engine and changes it. Left out: its software GS and the checks against it, the Direct3D 11 renderer, the window and overlay, its texture tools, the recording format and the pipeline cache files (the GPU's driver keeps its own cache).

What is changed starts with a comment marked `[Burnout]` and is listed in `docs/CHANGES.md`.

`shaders/*.spv.h` are compiled from the sources beside them. After a change to a shader:

```
python tools/hardware_gs_shaders.py --glslang <glslangValidator>
```

Environment variables, for development: `PS2X_GS_BACKEND=hardware` (this engine whatever the settings say), `PS2HOST_GPU=<part of a name>` (which GPU), `PS2HOST_GPU_PROFILE=1` (the GPU's time by kind of work, every 60 frames), `PS2HOST_PIPELINE_LOG=1` (each pipeline made).
