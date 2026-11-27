# Indirect-Count Backend Validation

The public `RenderingDevice::draw_list_draw_indirect_count()` path was executed
on both available backends. Indexed and non-indexed tests submit a device-side
count of one and a matching indirect command. Each test renders to a 1x1
R8G8B8A8 target and verifies the readback pixel.

## Results

| Backend | Feature | Indexed Draw | Non-indexed Draw | Custom Stride | Result |
|---|---|---|---|---|---|
| Vulkan | available | pass | pass | supported | pass |
| D3D12 | available | pass | pass | rejected as unsupported | pass |

Validated failures:

- zero maximum draw count;
- command and count offset alignment;
- stride alignment and minimum stride;
- unsupported custom stride on D3D12;
- missing indirect buffer usage;
- command range and count range overflow;
- maximum device draw-count limit where finite.

Both backends execute the positive draw through the public interface. D3D12
uses its fixed native command layout and deterministically rejects a custom
stride.
