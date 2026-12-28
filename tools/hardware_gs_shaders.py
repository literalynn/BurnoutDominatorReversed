"""Compiles the hardware GS renderer's shaders (ps2xRuntime/src/lib/gs/hardware/shaders) and those of the frame
Vulkan shows (ps2xRuntime/src/lib/shaders) into the SPIR-V headers beside them. The headers are committed, so building the game does not need glslang.

usage: python tools/hardware_gs_shaders.py --glslang <glslangValidator> [--check]

--check compiles to a temporary directory and exits with 1 if a committed header differs.
"""
import argparse
import concurrent.futures
import pathlib
import subprocess
import sys
import tempfile

LIB = pathlib.Path(__file__).resolve().parent.parent / "ps2xRuntime" / "src" / "lib"

# Header (and array spirv_<name>): source and defines.
VARIANTS = {
    "gs_vert": ("gs.vert",),
    "gs_reflection_vert": ("gs.vert", "-DREFLECTION"),
    "gs_frag": ("gs.frag",),
    "gs_frag_single": ("gs.frag", "-DSINGLE_OUTPUT"),
    "gs_frag_blend": ("gs.frag", "-DSHADER_BLEND"),
    "gs_reflection_frag": ("gs.frag", "-DREFLECTION"),
    "date_vert": ("date.vert",),
    "date_frag": ("date.frag",),
    "swizzle_comp": ("swizzle.comp",),
    "swizzle_image_comp": ("swizzle.comp", "-DIMAGE"),
    "swizzle_depth_comp": ("swizzle.comp", "-DDEPTH_IMAGE"),
    "decode_comp": ("decode.comp",),
    "decode_image_comp": ("decode.comp", "-DTO_IMAGE"),
    "patch_comp": ("patch.comp",),
    "shuffle_comp": ("shuffle.comp",),
    "depth_load_frag": ("depth_load.frag",),
    "display_vert": ("display.vert",),
    "display_picture_frag": ("display_picture.frag",),
    "display_fxaa_frag": ("display_fxaa.frag",),
}


def folder(name: str) -> pathlib.Path:
    return LIB / "shaders" if name.startswith("display_") else LIB / "gs" / "hardware" / "shaders"


def compile_variant(glslang: pathlib.Path, name: str, out: pathlib.Path) -> bytes:
    source, *defines = VARIANTS[name]
    header = out / f"{name}.spv.h"
    # The generator's comment names its version: left out, so that another glslang's equal code compares equal.
    subprocess.run([glslang, "-V", "--target-env", "vulkan1.1", *defines, "--vn", f"spirv_{name}", "-o", header,
                    folder(name) / source], check=True, stdout=subprocess.DEVNULL)
    lines = [line.rstrip() for line in header.read_text(encoding="utf-8").splitlines() if not line.strip().startswith("//")]
    return ("\n".join([f"// From {source}: tools/hardware_gs_shaders.py", *lines]) + "\n").encode()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--glslang", type=pathlib.Path, required=True)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work, concurrent.futures.ThreadPoolExecutor(4) as pool:
        headers = dict(zip(VARIANTS, pool.map(lambda name: compile_variant(args.glslang, name, pathlib.Path(work)), VARIANTS)))
    stale = []
    for name, data in headers.items():
        path = folder(name) / f"{name}.spv.h"
        if not path.exists() or path.read_bytes().replace(b"\r\n", b"\n") != data:
            stale.append(path.name)
            if not args.check:
                path.write_bytes(data)
    print(("differs: " if args.check else "written: ") + (", ".join(stale) or "none"))
    return 1 if args.check and stale else 0


if __name__ == "__main__":
    sys.exit(main())
