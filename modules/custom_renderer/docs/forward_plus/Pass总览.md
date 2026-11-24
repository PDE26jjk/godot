# Forward+ 全部 Pass 总览：调用条件与资源

> 主源码：`servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp`（下称 FC）。行号对应本仓库当前状态（**4.8.0-beta**，含 SSCS 接触阴影等 4.8 改动）。顺序即 `_render_scene()`（FC:1782）内的真实执行顺序。

## 前置开关（决定哪些 Pass 会跑）

在 `_render_scene` 开头计算，后续 Pass 全部引用它们：

| 开关 | 条件 | 位置 |
|---|---|---|
| `using_voxelgi` | 剔除出的 `voxel_gi_instances` 非空 | FC:1953 |
| `using_sdfgi` | 环境开启 SDFGI 且调试模式≠UNSHADED | FC:1958 |
| `using_ssr` | 环境开启 SSR 且 `!transparent_bg`（透明背景直接告警禁用） | FC:1962 |
| `using_ssil` | 非反射探针 && 环境开启 SSIL | FC:1920 |
| `using_ssao` | 非探针 && 环境开启 SSAO（**4.8 起不再要求手动开 prepass，反而会强制 prepass，见下**） | FC:1914 |
| `using_sscs` | 项目设置 `rendering/lights_and_shadows/contact_shadow/enabled` 且本帧有允许接触阴影的阴影灯 | FC:1916,1969-1970 |
| `motion_vectors_required` | 调试运动矢量 / 合成器效果要求 / 非探针且 TAA / 非探针且升采样 | FC:1886-1896 |
| `using_upscaling` | `scaling_3d_mode` == FSR2 或 MetalFX Temporal | FC:1864-1883 |
| `using_motion_pass` | `rb_data` 有效 && `using_upscaling` | FC:1921 |
| `using_sss` | 本帧有材质用 SSS 且质量≠禁用；透明背景禁用 | FC:2046-2051 |
| `using_separate_specular` | `using_sss` 或合成器效果要求 | FC:2053-2057 |
| `draw_sky` / `draw_sky_fog_only` | 背景模式为 SKY；或 CLEAR_COLOR/COLOR 且有雾 | FC:2102-2160 |
| `reverse_cull` | 相机 basis 行列式 < 0；探针恒为 true | FC:1917-1918,1936 |

深度 prepass 模式三档（FC:2008-2040）：
- `PASS_MODE_DEPTH_NORMAL_ROUGHNESS_VOXEL_GI`：`using_voxelgi`
- `PASS_MODE_DEPTH_NORMAL_ROUGHNESS`：SSR/SDFGI/SSAO/SSIL/SSCS 任一开启，或合成器效果要 roughness，或调试法线缓冲，或 `scene_state.used_normal_texture`
- `PASS_MODE_DEPTH`：其余

**4.8 变化**：`force_depth_pre_pass = used_opaque_stencil || using_ssao || using_ssr || using_sscs || using_ssil`（FC:2198）——开任何屏幕空间效果都会**自动强制深度 prepass**；prepass 项目开关改为缓存在 `scene_shader.depth_prepass_enabled`（FC:2199）。

## Pass 列表（按执行顺序）

### 1. SDFGI 区域更新 `_update_sdfgi()`
- 条件：`sdfgi_update_data != nullptr` 且渲染缓冲挂了 `RB_SCOPE_SDFGI`（FC:1283-1310）。
- 资源：每个待更新区域调 `SDFGI::render_region()`（内部走 `_render_sdfgi` pass）；`update_static` 时再跑 `render_static_lights()`。空帧缓冲（`framebuffer_create_empty`，见 `_render_sdfgi` FC:3203-3290），只写 albedo/emission/aniso/geom_facing 四张 image。

### 2. 天空 radiance 更新（Setup Sky）
- 条件：`draw_sky || draw_sky_fog_only`，或天空被用作反射/环境光源（FC:2149-2180）。
- 资源：`sky.setup_sky()` → `update_radiance_buffers()`（cubemap→octahedral radiance）→ 需要时 `update_res_buffers()`（半/四分之一分辨率背景）。产出 `radiance_texture` 供 set1 binding3。

### 3. 深度 Prepass
- 条件：见上 `depth_pre_pass`（FC:2204-2249）。
- 帧缓冲：`rb_data->get_depth_fb(type)`（FC:215-245）—— depth（`D32_SFLOAT` 系，含 MSAA 副本）+ 按模式加 `normal_roughness`（R8G8B8A8_UNORM）+ `voxel_gi`（R8G8_UINT）。
- 列表：`RENDER_LIST_OPAQUE`，`depth_pass_mode`；有 GI 可并行时先清深度再启动 GI 计算（FC:2205-2218）。
- MSAA 时按模式做 `resolve_gi` / `resolve_depth`（FC:2230-2245）。
- 深度写入 = 不透明材质的 shadow/depth 变体（`surface_shadow`/`shader_shadow` 或专用 prepass 变体）。

### 4. 合成器效果 PRE_OPAQUE
- 条件：`Compositor` 里挂了该回调类型的 effect（FC:2256-2257）。注意此阶段 resolved color/depth 尚不存在（FC:2246-2252 会告警）。

### 5. `_pre_opaque_render()`（FC:1581-1760，一个函数里串了多个子 pass）
按顺序：
1. **Cube 阴影**：每盏 cube-shadow 灯一个 `_render_shadow_pass`（"Render OmniLight Shadows" FC:1636）。前 6 pass 渲到 `get_cubemap()` 立方体深度，第 6 pass 结束后 `copy_cubemap_to_dp` 回blit 到阴影图集的双抛物矩形（FC:2884-2900）。
2. **方向光阴影**：先清一次方向光图集，再逐 pass 追加（平行决策 FC:1657-1661）。图集 = `direction_shadow_get_fb()`，PSSM 1/2/4 splits 对应图集矩形切分（FC:2752-2770）。
3. **位置光阴影**（spot + DP omni）：追加到图集四象限。接触阴影灯在本阶段收集（`render_shadows[i].pass == 0 && allow_contact_shadows`，FC:1622）。
4. 所有阴影 pass 共用 `RENDER_LIST_SECONDARY`：先 `_render_shadow_append` 只填列表+记 `ShadowPass` 描述（FC:2910-2984），`_render_shadow_process` 时统一 flush 实例缓冲并为每个 pass 建 uniform set（FC:2986-3001），`_render_shadow_end` 才真正逐个 `draw_list`（FC:3002-3011，无 barrier 连续提交）。
5. **GI 计算**：`render_gi = rb有效 && (using_sdfgi||using_voxelgi)` → `gi.process_gi()`（FC:1681），写 `RB_SCOPE_GI` 的 ambient/reflection 纹理与 VoxelGI 数据（per-view buffer slices）。
6. **SSAO/SSIL**：先 `downsample_depth()`（FC:1698-1701），再 `_process_ssao`（FC:1705）/`_process_ssil`（FC:1709）。各自条件见前置开关；缓冲挂在 `RB_SCOPE_SSAO` / `RB_SCOPE_SSIL`，最终图叫 `RB_FINAL`。
7. **SSCS（4.8 新增，屏幕空间接触阴影）**：`_process_sscs`（FC:1539-1572，调用点 FC:1713-1714）。逐接触阴影灯用阴影图集深度 + `surface_thickness` 生成，受每灯 `allow_contact_shadows` 与全局项目设置控制；缓冲挂 `RB_SCOPE_SSCS`。
8. **SSR**：`_process_ssr`（FC:1718），缓冲 `RB_SCOPE_SSR`（`RB_SSR`/`RB_MIP_LEVEL`/`RB_FINAL`，半分辨率时走 FINAL）。
9. **聚簇构建**：`cluster_builder->begin()`（FC:1730）→ 灯/贴花/探针缓冲更新（`update_light_buffers` FC:1746、`update_decal_buffer` FC:1747、`update_reflection_probe_buffer` FC:1741）→ `bake_cluster()`（FC:1752）。产出 `p_render_data->cluster_buffer/size/max_elements`（FC:1851-1853 已提前取句柄，这里才填内容）。
10. **体积雾**：环境开启时 `_update_volumetric_fog`（FC:1754-1758 → FC:1345-1420）；froxel 3D 纹理挂 `RB_SCOPE_FOG` 自定义数据。

### 6. 不透明 Pass
- 无条件（主 pass）。
- 帧缓冲：`get_color_pass_fb(opaque_color_pass_flags)`（FC:2313-2314）——motion pass 开启时剥离 MOTION_VECTORS 标志（即不绑 velocity 附件）；否则按 `color_pass_flags` 绑 color+specular+velocity+depth(+VRS)。
- 列表：`RENDER_LIST_OPAQUE` 按 128 位排序键排序（priority→shader→材质→几何→近远层）。
- 清屏：颜色清 `clear_color`（linear，SSS 时 alpha=0）；specular/velocity 附件清 0；深度仅在没有 prepass 时清（FC:2298-2321）。
- 绑定：set0 全局、set1 本 pass、set2 变换、set3 材质；push constant = `SceneState::PushConstant`。

### 7. 运动矢量 Pass（可选）
- 条件：`using_motion_pass`（即 FSR2/MetalFX 升采样）且 MOTION 列表非空（FC:2335-2352；列表填充条件 FC:1176-1178——仅"动态"实例或材质声明需要运动矢量）。
- 不透明 pass 前，velocity 帧缓冲先被清成 `(-1,-1,0,0)`（FC:2327-2329）或 MetalFX 走 `motion_vectors_store`。
- 帧缓冲：带 velocity 附件的 `get_color_pass_fb(color_pass_flags)`，不清屏。

### 8. 合成器效果 POST_OPAQUE
- 条件：有 effect；若声明 `ACCESS_RESOLVED_COLOR/DEPTH` 则先做 MSAA resolve（FC:2349-2352）。调用点 FC:2361-2362。

### 9. 调试绘制（VoxelGI / SDFGI probes）
- 条件：调试模式为 `DEBUG_DRAW_VOXEL_GI_*` / `DEBUG_DRAW_SDFGI_PROBES`（FC:2366-2387）。画到 `color_only_framebuffer`。

### 10. 天空绘制
- 条件：`draw_sky || draw_sky_fog_only`（FC:2389-2399）。
- 帧缓冲：`color_only_framebuffer`，不透明 pass 之后用深度测试画（draw list 传 clear depth = 1.0，reverse-Z 下即最远，FC:2392）。sky shader 走 `sky.draw_sky()`。

### 11. MSAA 解析（不透明后）
- 条件分两组（FC:2401-2420）：
  - 颜色+specular：`used_screen_texture || using_separate_specular || 合成器 PRE_TRANSPARENT 要 resolved color`（FC:2403-2410）。
  - 深度：`used_depth_texture || used_normal_texture || using_separate_specular || 合成器要 roughness/resolved depth`（FC:2414-2419）。

### 12. 合成器效果 POST_SKY（FC:2422-2424）

### 13. SSS + 高光合并
- 条件：`using_separate_specular`（FC:2429-2438）；内部 SSS 再要求 `using_sss`（FC:2431）。
- 资源：`_process_sss` 用 blur 纹理（`allocate_blur_textures`）+ 内部颜色/深度；`merge_specular` 把 `specular` 纹理加回 `color_only_framebuffer`（FC:2438）。Canvas 背景模式下随后清空 specular（FC:2445-2453）。

### 14. 屏幕/深度纹理拷贝（供 shader `screen_texture` / `depth_texture` 读取）
- 条件：`scene_state.used_screen_texture || global_surface_data.screen_texture_used`（FC:2458-2466）与 depth 对应（FC:2469-2477）；拷贝目标挂 `RB_TEX_BACK_COLOR` / `RB_TEX_BACK_DEPTH`，绑定在 set1 binding25/24。

### 15. 合成器效果 PRE_TRANSPARENT（FC:2499-2500）

### 16. 透明 Pass
- 无条件（列表可能为空则无 draw）。
- 帧缓冲：`get_color_pass_fb(flags | TRANSPARENT，去掉 SEPARATE_SPECULAR 和 MOTION_VECTORS)`（FC:2512-2516）——透明不写 velocity、不单独写高光。
- 列表：`RENDER_LIST_ALPHA` 按 远→近 + priority 排序；不清屏（`DRAW_DEFAULT_ALL`）。
- UBO：`_setup_environment` 再取一个槽（`p_opaque_render_buffers=false`，FC:2507）。

### 17. 最终 MSAA 解析（FC:2522-2549）
- 条件：MSAA 开启。颜色+深度总是 resolve；velocity 仅当 TAA/升采样/合成器要运动矢量且存在 MSAA velocity。4.8 起合成器 POST_TRANSPARENT 也可申请 resolved depth。

### 18. SSIL/SSR 末帧拷贝
- 条件：`using_ssil || using_ssr` → `copy_internal_texture_to_last_frame`（FC:2551-2556），供下一帧重投影。

### 19. 合成器效果 POST_TRANSPARENT（FC:2561-2562）

### 20. 时间性升采样 / TAA
- 条件：`using_upscaling || using_taa`（FC:2563-2646），三分支互斥：
  - FSR2：`ensure_fsr2`（FC:2567），输入 color+depth+velocity(+reactive 通道=internal color alpha)，输出 `RB_TEX_COLOR_UPSCALED`（FC:2575-2608）。
  - MetalFX Temporal（仅 Metal 编译）（FC:2612-2640）。
  - TAA：`taa->process()`（FC:2643-2644）。
  - 仅 TAA（无升采样）时不产生 upscaled 纹理，TAA 原地写回。

### 21. 聚簇调试绘制 `_debug_draw_cluster`
- 条件：调试模式为 `DEBUG_DRAW_CLUSTER_*`（FC:2650 → 实现 FC:1312-1343）。

### 22. 后处理与 Tonemap
- 条件：`rb_data` 有效（FC:2652-2654）→ `_render_buffers_post_process_and_tonemap()`（renderer_scene_render_rd.cpp）：glow、色彩调整、tonemap、FXAA/SMAA、debanding、3D 缩放（bicubic/FSR1）与最终 blit 到 render target。

### 23. 渲染缓冲调试 + SDFGI 调试
- 条件：各调试模式（FC:2657-2674）；`DEBUG_DRAW_SDFGI` 调 `sdfgi->debug_draw()`（FC:2671）。

## 辅助 Pass（不在 `_render_scene` 主流程内）

| Pass | 入口 | 条件 | 资源 |
|---|---|---|---|
| 反射探针渲染 | `render_scene()` 被以 `reflection_probe` 有效的方式调用 | 探针可见需要更新 | 探针 atlas 帧/深度缓冲；无 `rb_data`；`reverse_cull=true`；聚簇用探针自己的 builder（FC:1923-1937） |
| 烘焙材质 `_render_material` | RS `material` 报告/probe | 调用处决定 | 任意帧缓冲，`PASS_MODE_DEPTH_MATERIAL`，5 附件清 0（FC:3061-3121） |
| UV2 烘焙 `_render_uv2` | `bake_render_uv2` | 用户调用 | 同上 + 9 次偏移 wireframe 保守光栅化（FC:3123-3201） |
| SDFGI 体素化 `_render_sdfgi` | SDFGI 区域更新 | `sdfgi_update_data` 驱动 | 空帧缓冲 ×3 轴正交 pass，写 albedo/emission/aniso/facing image（FC:3203-3290） |
| 粒子碰撞高度场 `_render_particle_collider_heightfield` | RS 高度场更新 | 粒子碰撞体存在 | 单深度帧缓冲，`PASS_MODE_SHADOW`（FC:3013-3059） |

## Uniform Set 索引（所有场景 Pass 共用）

- **set0** `render_base_uniform_set`（FC:3292-3482，懒重建）：binding2 阴影比较采样器、3/4/5 omni/spot/area 灯 SSBO、6 反射探针 SSBO、7 方向光 UBO、8 lightmap 参数 SSBO、9 capture SSBO、10/11 decal 图集(srgb)、12 decal SSBO、13 全局 shader uniform、14 SDFGI UBO、15 默认采样器、16 best-fit normal、17 DFG LUT、18/19 LTC LUT、20 面光源图集。
- **set1** `_setup_render_pass_uniform_set`（FC:3484-3897，签名含 `p_is_multiview`，每 pass 重建，经 UniformSetCacheRD 缓存）：binding0 场景 UBO、1 实现 UBO（聚簇/SS 效果标志）、2 实例缓冲(dynamic SSBO)、3 radiance、4 反射图集、5 阴影图集、6 方向光阴影图集、7 lightmap×8+shadowmask×8、8 VoxelGI 纹理×8、9 聚簇缓冲、10/11 decal/投影采样器、12-23 常规采样器组、24 back depth、25 back color、26 normal_roughness、27 SSAO、28 GI ambient、29 GI reflection、30 SDFGI lightprobe、31 SDFGI occlusion、32 VoxelGI 缓冲 UBO、33 体积雾 3D 纹理、34 SSIL、35 SSR、36 SSR mip。
- **set2** 变换：骨骼 / MultiMesh / 粒子缓冲（`geometry_instance` 上的 `transforms_uniform_set`）。
- **set3** 材质：每材质 uniform。
- push constant：`SceneState::PushConstant`（ubershader 变体追加 specialization+cull_mode）。
