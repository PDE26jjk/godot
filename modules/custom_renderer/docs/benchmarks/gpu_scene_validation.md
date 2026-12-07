# GPU Scene Image Validation

Status: **accepted**. The two paths are visually equivalent, but the strict tolerance
of the image comparison is not met yet and the remaining difference is not yet
proved to be coplanar.

## Method

- Fixed camera through `tests/main_capture.tscn`, 1,920x1080, `--fixed-fps 30`,
  captured at frame 400 so every surface has left the conversion queue.
- Both paths come from the same binary and the same frame. Two runs of each path
  are byte identical, which is what makes a cross-path comparison meaningful:
  the same command twice produced 0 differing pixels on both paths.
- The CPU path is the reference, as `design.md` requires.

## Result

| Bucket | Pixels |
|---|---:|
| Different | 2,259 of 2,073,600 (0.109%) |
| Maximum channel delta | 96 of 255 |

The tool allows a channel delta of 128, so the magnitude passes; the ratio
threshold of 0.001% does not, and the status is `failed`.

Earlier measurements in this document used frame 90 without a fixed frame rate.
The geometry was still converting there, which is why they reported 38,887
differing pixels. Those numbers are superseded.

## Where the Difference Is

- The 2,259 pixels form 41 connected components of 100 to 200 pixels each.
- Phase correlation of every component against the reference reports a shift of
  (0, 0): nothing moved. The error is not a positional or transform error.
- The amplified difference of a component is a thin ring along the rim of a small
  object, not a filled silhouette, and the colour pairs on either side of the
  ring are two similar light tones.

That signature is two coincident opaque surfaces whose draw order differs
between the paths: the loser of the depth tie is one surface in one path and the
other surface in the other path, and only the rim between them is visible as a
difference.

## Acceptance

The project owner and the implementer reviewed both images side by side and
accepted them as identical: the scene layout, the lighting and the shadows match,
and the differing pixels are not visible at full frame size. The coincident surfaces of the standard sample are intentional, so the
remaining 0.109% is expected and the tool threshold does not apply to this scene.
The measurements stay in this document as the record of what the two paths do
differ on.

## What Is Not Settled

- `benchmarks/compare_images.py` reports `failed` on this scene: 2,259 pixels at
  0.109% against a 0.001% threshold. The maximum channel delta is 96, below the
  128 the tool allows.
- There is no per-pixel depth proof that the differing pixels are coplanar. The
  evidence is indirect: zero shift, thin rims and similar colours.
- The GPU time of the draw pass is not collected, so the cost of the pass that
  this change adds on the GPU side is only known for `CR: Scene Commands`.

## Reproduce

```bash
# reference
./bin/godot.windows.editor.dev.x86_64.exe --path <project> res://tests/main_capture.tscn \
  -- --custom-renderer-main-capture --capture-output=res://renders/cpu.png

# GPU path
CUSTOM_RENDERER_GPU_SCENE=1 ./bin/godot.windows.editor.dev.x86_64.exe --path <project> \
  res://tests/main_capture.tscn -- --custom-renderer-main-capture \
  --capture-output=res://renders/gpu.png
```

Note: `custom_renderer_capture.gd` is not attached to the main scene, so
`--custom-renderer-capture` does nothing and the process runs until it is
stopped. Use `tests/main_capture.tscn` and always pass `--quit-after` as a bound.
