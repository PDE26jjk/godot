# 04 Forward+ 主流程：render_forward_clustered.cpp

> 主要源码：`servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp`（下文简写 `FC`）、`servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.h`（简写 `FCH`）。行号对应本仓库（**4.8.0-beta**，`custom-renderer` 分支）当前状态。

## 在管线中的位置

- 上游：`RendererSceneRenderRD::render_scene()`（见第 03 章）把剔除结果打包成 `RenderDataRD`，填好 `RenderSceneDataRD`（相机矩阵、视口尺寸等），再调用纯虚函数 `_render_scene(RenderDataRD *, const Color &)`。
- `RenderForwardClustered::_render_scene()`（`FC:1782-2674`）是 Forward+ 的**全部**场景绘制编排：SDFGI 更新、聚簇、深度 prepass、阴影、不透明、天空、透明、SS 效果（含 4.8 新增的 SSCS 接触阴影）、时间升采样，最后调 `_render_buffers_post_process_and_tonemap()`（见第 12 章）。
- 你的 `CustomSceneRenderer`（`modules/custom_renderer/render_base_color.h:56`）覆写的正是 `_render_scene`。这意味着从这一行开始的所有 GPU 工作（阴影、聚簇、prepass、天空、合成器效果回调、后处理）都由你接管；基类在 `render_scene()` 里做的准备工作（渲染缓冲创建与配置、`RenderSceneDataRD` 填充、反射探针/体素 GI 的外部循环）仍然照常发生。

## 常量与枚举

| 名称 | 值 | 位置 | 含义 |
|---|---|---|---|
| `SCENE_UNIFORM_SET` | 0 | `FCH:64` | 全局资源集（灯光缓冲、贴花、lightmap、LUT），所有 pass 共用 |
| `RENDER_PASS_UNIFORM_SET` | 1 | `FCH:65` | 每个 pass 的资源集（场景 UBO、实例缓冲、阴影图、屏幕纹理…） |
| `TRANSFORMS_UNIFORM_SET` | 2 | `FCH:66` | 骨骼 / MultiMesh / 粒子的变换缓冲 |
| `MATERIAL_UNIFORM_SET` | 3 | `FCH:67` | 材质 uniform set |
| `SDFGI_MAX_CASCADES` | 8 | `FCH:71` | |
| `MAX_VOXEL_GI_INSTANCESS` | 8 | `FCH:72` | 同时影响场景的 VoxelGI 上限 |
| `MAX_LIGHTMAPS` | 8 | `FCH:73` | |
| `MAX_VOXEL_GI_INSTANCESS_PER_INSTANCE` | 2 | `FCH:74` | 每个几何实例最多配对 2 个 VoxelGI |
| `INSTANCE_DATA_BUFFER_MIN_SIZE` | 4096 | `FCH:75` | 实例缓冲最小元素数（按 2 的幂增长） |
| `FADE_ALPHA_PASS_THRESHOLD` | 0.999 | `FC:55` | 可见范围淡出的 alpha 低于此值时强制进入透明队列 |
| `PRELOAD_PIPELINES_ON_SURFACE_CACHE_CONSTRUCTION` | 1 | `FC:53` | surface cache 一建立就进入管线预编译队列 |

**`RenderListType`**（`FCH:78-85`）：

| 列表 | 用途 |
|---|---|
| `RENDER_LIST_OPAQUE` | 不透明（同时负责填充 MOTION / ALPHA 两个列表） |
| `RENDER_LIST_MOTION` | 需要写运动矢量的不透明物体（升采样开启时与 OPAQUE 分两次绘制） |
| `RENDER_LIST_ALPHA` | 透明物体，按远→近排序 |
| `RENDER_LIST_SECONDARY` | 阴影、材质烘焙、UV2、SDFGI、粒子碰撞高度场等"副 pass"复用的列表 |

**`PassMode`**（`FCH:201-211`）：`PASS_MODE_COLOR`、`PASS_MODE_SHADOW`、`PASS_MODE_SHADOW_DP`（双抛物面）、`PASS_MODE_DEPTH`、`PASS_MODE_DEPTH_NORMAL_ROUGHNESS`、`PASS_MODE_DEPTH_NORMAL_ROUGHNESS_VOXEL_GI`、`PASS_MODE_DEPTH_MATERIAL`（烘焙）、`PASS_MODE_SDF`。

**`ColorPassFlags`**（`FCH:213-218`）：`TRANSPARENT = 1`、`SEPARATE_SPECULAR = 2`、`MULTIVIEW = 4`、`MOTION_VECTORS = 8`。

**`INSTANCE_DATA_FLAG_*`**（`FCH:275-296`，写进实例缓冲的 `flags` 字段，与 shader 必须一致）：

| bit | 标志 |
|---|---|
| 2 | `MULTIMESH_INDIRECT` |
| 3 | `FLAGS_DYNAMIC`（本帧有运动：变换改变 / 软件蒙皮 / 粒子 / 带运动矢量的 MultiMesh） |
| 4 | `FLAGS_NON_UNIFORM_SCALE` |
| 5 | `USE_GI_BUFFERS` |
| 6 | `USE_SDFGI` |
| 7 | `USE_LIGHTMAP_CAPTURE` |
| 8 | `USE_LIGHTMAP` |
| 9 | `USE_SH_LIGHTMAP` |
| 10 | `USE_VOXEL_GI` |
| 11 | `PARTICLES` |
| 12 | `MULTIMESH` |
| 13 | `MULTIMESH_FORMAT_2D` |
| 14 | `MULTIMESH_HAS_COLOR` |
| 15 | `MULTIMESH_HAS_CUSTOM_DATA` |
| 16-23 | 粒子拖尾步数（`PARTICLE_TRAIL_SHIFT = 16`） |
| 24-31 | 淡出 alpha（`fade_alpha * 255`） |

**`GeometryInstanceSurfaceDataCache::FLAG_*`**（`FCH:509-523`）：`PASS_DEPTH = 1`、`PASS_OPAQUE = 2`、`PASS_ALPHA = 4`、`PASS_SHADOW = 8`、`USES_SHARED_SHADOW_MATERIAL = 128`、`USES_SUBSURFACE_SCATTERING = 2048`、`USES_SCREEN_TEXTURE = 4096`、`USES_DEPTH_TEXTURE = 8192`、`USES_NORMAL_TEXTURE = 16384`、`USES_DOUBLE_SIDED_SHADOWS = 32768`、`USES_PARTICLE_TRAILS = 65536`、`USES_MOTION_VECTOR = 131072`、`USES_STENCIL = 262144`。

## 关键类型与数据结构

### `RenderBufferDataForwardClustered`（`FCH:93-176`）

挂在 `RenderSceneBuffersRD` 的自定义数据表里，键为 `RB_SCOPE_FORWARD_CLUSTERED`（`FC:287-295` 同时挂了 `RB_SCOPE_GI` → `RenderBuffersGI`）。**只有主视图有它，渲染反射探针时没有**（`FC:1799-1804`），代码里到处用 `rb_data.is_valid()` 区分这两种情况。

| 成员 | 说明 |
|---|---|
| `cluster_builder` | 本视口专属的 `ClusterBuilderRD`，在 `configure()` 里创建（`FC:151-167`） |
| `ss_effects_data` | SSAO / SSIL / SSR（4.8 加 SSCS）的缓冲与上一帧矩阵（用于重投影） |
| `fsr2_context` | FSR2 上下文（`ensure_fsr2`，`FC:93-97`） |
| `render_sdfgi_uniform_set` | 缓存的 SDFGI pass uniform set |

Forward+ 专属的命名纹理（都在 `RB_SCOPE_FORWARD_CLUSTERED` 上下文里，MSAA 开启时另有一份 `_MSAA`）：

| 纹理名 | 格式 | 用途 | 位置 |
|---|---|---|---|
| `specular` | `R16G16B16A16_SFLOAT` | 分离的高光通道（SSS 需要） | `FC:263-265` |
| `normal_roughness` | `R8G8B8A8_UNORM` | 深度 prepass 写出的法线 + 粗糙度 | `FC:271-273` |
| `voxel_gi` | `R8G8_UINT` | VoxelGI 的体素坐标 / 偏移 | `FC:279-281` |

帧缓冲获取函数（全部经 `FramebufferCacheRD::get_cache_multiview(view_count, …)` 缓存）：

| 函数 | 附件 | 位置 |
|---|---|---|
| `get_color_only_fb()` | color + depth（+ VRS 纹理） | `FC:170-184` |
| `get_color_pass_fb(flags)` | color、specular（若 `SEPARATE_SPECULAR`）、velocity（若 `MOTION_VECTORS`）、depth、VRS | `FC:186-213` |
| `get_depth_fb(type)` | depth、normal_roughness、voxel_gi（按类型递增） | `FC:215-245` |
| `get_specular_only_fb()` | 仅 specular | `FC:247-253` |
| `get_velocity_only_fb()` | 仅 velocity | `FC:255-261` |

注意：是否使用 MSAA 纹理由 `render_buffers->get_msaa_3d()` 决定，不传参；未开 MSAA 时 `color` 就是 `get_internal_texture()`、深度是 `get_depth_texture()`。

### `SceneState`（`FCH:306-458`）

| 成员 | 说明 |
|---|---|
| `ubo` | Forward+ 实现自己的 UBO（见下） |
| `uniform_buffers[]` | 每个视角 / pass 一个 `RenderSceneDataRD` UBO（懒创建，`FC:708-714`） |
| `implementation_uniform_buffers[]` | 与上对应的实现 UBO |
| `used_uniform_buffer_count` | 每次 `_render_scene` 开头清零（`FC:1783`），`_setup_environment` 取号递增——本质是**每帧复用的环形槽位** |
| `lightmaps[]` / `lightmap_ids[]` / `lightmap_has_sh[]` / `lightmap_buffer` | 光照贴图参数 SSBO |
| `instance_buffer[RENDER_LIST_MAX]` | `MultiUmaBuffer<1u>`，CPU 直接写、GPU 直接读的实例数据缓冲，每个渲染列表一份 |
| `curr_gpu_ptr[]` | 当前映射指针 |
| `lightmap_captures` / `lightmap_capture_buffer` | SH 捕获，上限 2048（`FC:5263` 附近） |
| `voxelgi_ids[]` | 本帧 VoxelGI 实例 RID |
| `used_screen_texture` 等布尔 | 统计本帧哪些特性被使用，决定是否需要屏幕 / 深度拷贝 |
| `shadow_passes[]` | 延迟执行的阴影 pass 描述 |

`SceneState::UBO`（`FCH:308-331`，绑定到 set 1 的 binding 1）：`cluster_shift`、`cluster_width`、`cluster_type_size`、`max_cluster_element_count_div_32`、`ss_effects_flags`（4.8 含 SSCS 位）、`ssao_light_affect`、`ssao_ao_affect`、`sdf_to_bounds[16]`、`sdf_offset[3]`、`sdf_size[3]`、`gi_upscale_for_msaa`、`volumetric_fog_enabled` / `inv_length` / `detail_spread`。

### `SceneState::InstanceData`（`FCH:346-403`）

每个绘制元素一条，float 构建下 **224 字节**：

| 字段 | 说明 |
|---|---|
| `transform[12]` | 当前三行四列（转置 3x4） |
| `compressed_aabb_position[4]` / `compressed_aabb_size[4]` | 仅当网格 `ARRAY_FLAG_COMPRESS_ATTRIBUTES` 时有值，否则单位 AABB |
| `uv_scale[4]` | 同上，顶点解压参数 |
| `flags` | `INSTANCE_DATA_FLAG_*` |
| `instance_uniforms_ofs` | 实例 uniform 在全局缓冲里的偏移 |
| `gi_offset` | lightmap slice / capture / VoxelGI 索引，含义随 flags |
| `layer_mask` | 可见层掩码 |
| `prev_transform[12]` | 上一帧变换（运动矢量） |
| `lightmap_uv_scale[4]` | |

### `SceneState::PushConstant`（`FCH:338-344`）

`base_index`（实例缓冲下标）、`uv_offset`（两个 half float 打包，仅 `PASS_MODE_DEPTH_MATERIAL` 用）、两个 MultiMesh / 粒子运动矢量偏移；若走 ubershader 路径，后面再跟 `PushConstantUbershader`（specialization + constants），push 大小相应变大。

### `RenderElementInfo`（`FCH:468-484`）

与 `elements[]` 等长：低 12 位 = `lod_index:8 | uses_softshadow:1 | uses_projector:1 | uses_forward_gi:1 | uses_lightmap:1`（直接取自排序键），`repeat` = 合批重复次数（上限 `MAX_REPEATS = 2^20 - 1`）。

### `GeometryInstanceSurfaceDataCache`（`FCH:504-570`）

每个"实例 × surface × 材质链"一条，由 `_geometry_instance_update()` 重建。

| 字段 | 说明 |
|---|---|
| `sort.sort_key1` / `sort.sort_key2` | 128 位排序键（见下） |
| `primitive` | `RSE::PrimitiveType` |
| `flags` | `FLAG_*` |
| `surface` / `material_uniform_set` / `shader` / `material` | 正常绘制用 |
| `surface_shadow` / `material_uniform_set_shadow` / `shader_shadow` | 阴影 / 深度 pass 用（可能是共享的默认阴影材质与 `shadow_mesh`） |
| `color_pass_inclusion_mask` | `COLOR_PASS_FLAG_TRANSPARENT` 或 `COLOR_PASS_FLAG_MOTION_VECTORS` 或 0 |
| `next` / `owner` | 单链表 |

排序键位域（`FCH:530-549`）：

- `sort_key1`（低 64 位）：`lod_index:8`、`uses_softshadow:1`、`uses_projector:1`、`uses_forward_gi:1`、`uses_lightmap:1`、`depth_layer:4`、`surface_index:8`、`geometry_id:32`、`material_id_hi:8`。
- `sort_key2`（高 64 位）：`material_id_lo:24`、`shader_id:32`、`priority:8`。

`RenderList::SortByKey`（`FCH:713-717`）先比 `sort_key2` 再比 `sort_key1`，所以不透明列表的实际顺序是：**priority → shader → 材质 → 几何 → surface → 深度层（由近到远，16 层）→ 标志位 → LOD**。同一几何 / 材质的重复元素因此相邻，可被合批成 instanced draw。透明列表用 `SortByReverseDepthAndPriority`（priority 相同则远者先画，`FCH:741-751`）。

### `GeometryInstanceForwardClustered`（`FCH:576-624`）

`RenderGeometryInstanceBase` 的 Forward+ 特化，剔除层为每个可见实例创建（`geometry_instance_create`，约 `FC:5041-5057`）。要点字段：`lightmap_instance` / `lightmap_uv_scale` / `lightmap_slice_index` / `lightmap_sh`、`gi_offset_cache`、`store_transform_cache`（粒子用世界坐标时为 false → 变换写单位阵）、`transforms_uniform_set`（骨骼 / MultiMesh / 粒子）、`instance_count`、`trail_steps`、`can_sdfgi`、`using_projectors` / `using_softshadows`、`prev_transform` 与 `transform_status`（`NONE` / `MOVED` / `TELEPORTED`）、`voxel_gi_instances[2]`、`surface_caches` 链表。

## 执行流程：`_render_scene()` 逐步

下面按 `FC:1782-2674` 的真实顺序列出。`RENDER_TIMESTAMP` / `draw_command_begin_label` 的名字就是 RenderDoc 等工具里看到的区域名。

### A. 准备阶段（`FC:1782-2007`）

1. `used_uniform_buffer_count = 0`（`FC:1783`）：回收本帧 UBO 槽位。
2. 取 `rb`（`RenderSceneBuffersRD`）与 `rb_data`（`RenderBufferDataForwardClustered`）；`is_reflection_probe = p_render_data->reflection_probe.is_valid()`（`FC:1793-1799`）。
3. 读取合成器效果标志：`ce_needs_motion_vectors`、`ce_needs_normal_roughness`、`ce_needs_separate_specular`（`FC:1808-1810`）。
4. `_update_sdfgi()`（`FC:1813`，实现在 `FC:1283-1310`）：渲染待更新的 SDFGI 区域并更新静态光。
5. 给 VoxelGI 实例分配渲染索引（`FC:1816-1819`）。
6. 选择聚簇构建器（`FC:1821-1846`）：
   - 反射探针：`light_storage->reflection_probe_instance_get_cluster_builder()`，并写入烘焙曝光。
   - 主视图：`rb_data->cluster_builder`；若有 SDFGI 则 `update_cascades()` → `pre_process_gi()` → `update_light()`；随后 `gi.setup_voxel_gi_instances()`（`FC:1842`）。
7. 把 `cluster_buffer` / `cluster_size` / `cluster_max_elements` 写回 `RenderDataRD`（`FC:1851-1853`）。
8. `_update_vrs(rb)`（`FC:1855`）。
9. 判断升采样类型（`FC:1864-1883`）：FSR2 或 MetalFX Temporal（仅 Metal），否则 `SCALE_NONE`；`using_upscaling`。
10. 判断是否需要运动矢量（`FC:1886-1896`）：调试运动矢量、合成器效果要求、非探针且开启 TAA、非探针且升采样，任一成立即需要。
11. `scene_data->calculate_motion_vectors`、`directional_light_count = 0`、`opaque_prepass_threshold = 0.99`（`FC:1900-1902`）。
12. 局部默认值（`FC:1909-1921`）：`depth_pass_mode = PASS_MODE_DEPTH`、`reverse_cull = 相机基矩阵行列式 < 0`、`using_ssao`（FC:1914）、`using_sscs`（FC:1916）、`using_ssil`（FC:1920）、`using_motion_pass = rb_data 有效 && using_upscaling`（FC:1921）。
13. 反射探针分支（`FC:1923-1937`）：`screen_size` = 探针分辨率；颜色 / 深度帧缓冲取自 `LightStorage`；室内探针清空环境；`reverse_cull = true`；采样器用默认；标记需要探针管线。
14. 主视图分支（`FC:1939-1982`）：
    - 需要运动矢量 → `color_pass_flags |= MOTION_VECTORS`，`scene_shader.enable_advanced_shader_group()`。
    - 有 VoxelGI 实例 → `using_voxelgi`（`FC:1953`）。
    - 环境有效时：SDFGI（非 UNSHADED 调试，`FC:1958`）、SSR（透明背景的视口不支持，会告警并禁用，`FC:1962`）。
    - 全局开接触阴影时置 `using_sscs`（`FC:1969-1970`）。
    - `view_count > 1` → `MULTIVIEW` 标志，启用多视图 shader 组。
    - `color_framebuffer = rb_data->get_color_pass_fb(color_pass_flags)`（`FC:1982`），`color_only_framebuffer`，`samplers = rb->get_samplers()`（已含 mipmap 偏移）。
15. `emissive_exposure_normalization = -1`（`FC:1984`）。
16. `_setup_lightmaps()` / `_setup_voxelgis()`（`FC:1991-1992`，实现 `FC:1237-1275` / `FC:1230-1235`）。
17. `depth_prepass_uniform_buffer_index = _setup_environment(...)`，本次 `p_opaque_render_buffers = false`（`FC:1993`）。
18. `_update_render_base_uniform_set()`（`FC:1996`，见下文绑定表）。
19. `_fill_render_list(RENDER_LIST_OPAQUE, …, PASS_MODE_COLOR, using_sdfgi, using_sdfgi || using_voxelgi, using_motion_pass)`（`FC:1998`）——这一次调用同时填好 OPAQUE / MOTION / ALPHA 三个列表；随后 OPAQUE 与 MOTION 按 key 排序，ALPHA 按远→近 + priority 排序（`FC:1999-2001`）。
20. `_fill_instance_data()` 上传三个列表的实例数据（`FC:2004-2007`）。

### B. 决定 pass 配置（`FC:2008-2095`）

21. 选择深度 prepass 模式（`FC:2008-2040`，仅主视图）：
    - 使用 VoxelGI → `PASS_MODE_DEPTH_NORMAL_ROUGHNESS_VOXEL_GI`（`FC:2012`）。
    - 否则若环境有效且（SSR、SDFGI、SSAO、SSIL、SSCS 任一开启，或合成器效果要 roughness，或调试法线缓冲，或有材质读屏幕法线）→ `PASS_MODE_DEPTH_NORMAL_ROUGHNESS`（`FC:2022`）。
    - 否则若调试法线或材质读屏幕法线 → 同上（`FC:2025`）。
    - 选好模式后取对应深度帧缓冲（`FC:2030-2037`），并准备清屏色（多出来的附件清 0）。
22. `using_sss`：`rb_data` 有效、非探针、本帧有材质用 SSS、质量非禁用（`FC:2046`）；透明背景视口禁用 SSS。
23. SSS 或合成器效果要求 → `using_separate_specular = true`，加 `SEPARATE_SPECULAR` 标志并**重新获取**颜色帧缓冲（`FC:2053-2057`）。
24. 预先创建 specular / normal_roughness 纹理，避免第一个带 SSS 的物体出现时卡顿。
25. SSS / 分离高光 / lightmap / VoxelGI → `enable_advanced_shader_group(multiview)`。
26. 累积全局管线需求位：`use_normal_and_roughness`、`use_lightmaps`、`use_voxelgi`、`use_separate_specular`。
27. `_update_dirty_geometry_pipelines()`（实现 `FC:4983-5012`）：若需求位变化则对所有 surface 重新预编译管线，否则只编译脏列表。

### C. 背景与天空准备（`FC:2102-2180`）

28. 根据背景模式决定清屏 / 加载 / 是否画天空（`FC:2102-2153`）：
    - `ENV_BG_CLEAR_COLOR` / `ENV_BG_COLOR`：`clear_color` 乘以背景能量与曝光归一化；若有雾则 `draw_sky_fog_only = true` 并把清屏色传给雾材质。
    - `ENV_BG_SKY`：`draw_sky = !transparent_bg`（`FC:2129-2130`）。
    - `ENV_BG_CANVAS`：把渲染目标纹理拷到 `color_only_framebuffer`（`FC:2132`），`load_color = true`。
    - `ENV_BG_KEEP`：`load_color = true`。
    - `ENV_BG_CAMERA_FEED`：什么都不做。
    - 无环境：`clear_color = p_default_bg_color`。
29. 只要画天空、只画雾、或天空被用作环境光 / 反射源 → `sky.setup_sky()`、`sky.update_radiance_buffers()`、取 `radiance_texture`、必要时 `sky.update_res_buffers()`（`FC:2149-2180`）。

### D. 深度 prepass（`FC:2183-2249`）

30. 读 MSAA 设置；计算各回调类型是否需要已解析的颜色 / 深度（`FC:2183-2194`）。
31. `force_depth_pre_pass = used_opaque_stencil || using_ssao/ssr/sscs/ssil`；`depth_pre_pass = (force || scene_shader.depth_prepass_enabled) && depth_framebuffer 有效`（`FC:2198-2199`）。**4.8 起开任何屏幕空间效果都自动强制 prepass**。
32. `base_specialization = default_specialization`，深度雾模式时置 `use_depth_fog`；`using_ssao` 已在 FC:1914 定义（不再依赖 prepass，而是反过来强制 prepass）。
33. 若做深度 prepass（`FC:2204-2249`）：
    - `needs_pre_resolve = _needs_post_prepass_render(...)`：若有 GI 计算可与 prepass 并行，则先清一遍深度帧缓冲再 `_post_prepass_render()` 启动 GI 计算（`FC:2205-2218`）。
    - 建 render pass uniform set，`_render_list_with_draw_list()` 把 OPAQUE 列表以 `depth_pass_mode` 画进深度帧缓冲（`FC:2224-2225`）。
    - MSAA 时解析深度（`resolve_gi` 或 `resolve_depth`）（`FC:2230-2245`）。

### E. 合成器效果 PRE_OPAQUE → 预不透明阶段（`FC:2246-2278`）

34. `PRE_OPAQUE` 合成器效果回调（`FC:2256-2257`）。
35. `_pre_opaque_render()`（`FC:2275`，见下文"预不透明阶段"）。
36. 若聚簇里有面光源 → `base_specialization.cluster_has_area_light = true`（`FC:2277-2278`）。

### F. 不透明 pass（`FC:2281-2352`）

37. `scene_data->directional_light_count` 写回，`opaque_prepass_threshold = 0`。
38. `_update_render_base_uniform_set()`（阴影 pass 可能改了采样器，`FC:2289`）。
39. `opaque_pass_uniform_buffer_index = _setup_environment(..., p_opaque_render_buffers = true, p_apply_alpha_multiplier = using_motion_pass)`（`FC:2291`）。
40. 建 render pass uniform set，带方向光阴影图。
41. 绘制（`FC:2298-2321`）：清屏色 alpha 置 0（SSS 依赖），额外附件清 0；若走 motion pass 路线则去掉 `MOTION_VECTORS` 标志并用不带 velocity 附件的帧缓冲（`FC:2313-2314`）；draw flag 为 `DRAW_CLEAR_COLOR_ALL | (depth_pre_pass ? DRAW_DEFAULT_ALL : DRAW_CLEAR_DEPTH)`。
42. 运动矢量初始化（`FC:2323-2334`）：MetalFX 路线调用 `motion_vectors_store->process()`；否则把 velocity 帧缓冲清成 `(-1, -1, 0, 0)`（`FC:2327-2329`）。
43. 若 MOTION 列表非空 → "Render Motion Pass"（`FC:2335-2352`）：以带 `MOTION_VECTORS` 的帧缓冲再画一遍 MOTION 列表（时间戳 `FC:2337`，rp uniform set `FC:2341`）。
43b. 说明：`using_motion_pass` 仅在升采样开启时为真；此时不透明物体被拆成"静态部分（不写 velocity）+ 动态部分（写 velocity）"，避免整屏写运动矢量。
43c. 仅在 `using_motion_pass` 为假时，所有需要运动矢量的物体才直接在不透明 pass 里写 velocity。

### G. 不透明之后（`FC:2349-2453`）

44. 合成器效果若要求已解析颜色 / 深度 → 先做 MSAA 解析（`FC:2349-2352`）；`POST_OPAQUE` 合成器效果（`FC:2361-2362`）。
45. 调试绘制：VoxelGI albedo / lighting / emission、SDFGI 探针（`FC:2366-2387`）。
46. 天空：`draw_list_begin(color_only_framebuffer, DRAW_DEFAULT_ALL, depth clear = 1.0f)` → `sky.draw_sky()`（`FC:2389-2399`）。
47. MSAA 时按需解析颜色（有材质读屏幕纹理、分离高光、合成器效果要求）、specular、深度（`FC:2401-2420`）。
48. `POST_SKY` 合成器效果（`FC:2422-2424`）。
49. 分离高光：先 SSS（`_process_sss`，`FC:2431`），再 `copy_effects->merge_specular()` 合回（`FC:2438`）；Canvas 背景模式要额外清一次 specular 以免拖影（`FC:2445-2453`）。

### H. 透明 pass 之前（`FC:2453-2500`）

50. 升采样开启时 `rb->ensure_upscaled()`（`FC:2453-2455`）。
51. 屏幕 / 深度纹理拷贝（`FC:2458-2466` / `FC:2469-2477`），条件见第 14 节（Pass总览）。
52. 合成器效果若要求已解析数据则再 resolve（`FC:2486-2496`）；`PRE_TRANSPARENT` 合成器效果（`FC:2499-2500`）。

### I. 透明 pass（`FC:2502-2521`）

53. `_setup_environment` 再取一个 UBO 槽（`FC:2507`），重建 ALPHA 列表 uniform set。
54. `transparent_color_pass_flags = (flags | TRANSPARENT) & ~SEPARATE_SPECULAR & ~MOTION_VECTORS`（`FC:2512-2514`），帧缓冲按此选取（`FC:2516`）；不清屏（`FC:2517`）。

### J. 收尾（`FC:2522-2674`）

55. 最终 MSAA 解析（`FC:2522-2549`）：颜色+深度总是，velocity 仅 TAA/升采样/合成器要求。
56. SSIL/SSR 末帧拷贝（`FC:2551-2556`）。
57. `POST_TRANSPARENT` 合成器效果（`FC:2561-2562`）。
58. 时间升采样三分支（`FC:2563-2646`）：FSR2（`FC:2567-2608`）/ MetalFX / TAA（`FC:2643-2644`）。
59. 聚簇调试（`FC:2650`）、后处理与 tonemap（`FC:2652-2654`）、调试绘制（`FC:2657-2674`，SDFGI 调试 `FC:2671`）。

## 预不透明阶段 `_pre_opaque_render()`（`FC:1581-1760`）

按顺序：
1. SDFGI `store_probes()`；分类阴影：cube / directional / positional（"Setup Shadows" `FC:1594`，分类循环约 `FC:1604-1615`）。
2. **接触阴影灯收集**（4.8 新增）：`render_shadows[i].pass == 0 && light_get_allow_contact_shadows()` 的灯记入 `p_render_data->contact_shadows`（`FC:1622`）。
3. Cube 阴影逐灯渲染（时间戳 `FC:1636`）；方向光图集先清一次再追加；位置光追加（平行决策 `FC:1657-1661`，begin/append/process/end `FC:1665-1690` 附近）。
4. **GI 计算**：`gi.process_gi()`（`FC:1681`）。
5. `_render_shadow_end()` 提交全部阴影 pass。
6. SSAO/SSIL：`downsample_depth`（`FC:1698-1701`）→ `_process_ssao`（`FC:1705`）→ `_process_ssil`（`FC:1709`）。
7. **SSCS**（`FC:1713-1714`，4.8 新增）。
8. SSR（`FC:1718`）。
9. 聚簇：`begin()`（`FC:1730`）→ 探针/灯/贴花缓冲更新（`FC:1741-1747`）→ `bake_cluster()`（`FC:1752`）。
10. 体积雾（`FC:1754-1758`）。

## 阴影 pass 细节（`FC:2709-3011`）

- `_render_shadow_pass`（`FC:2709-2898`）：方向光按 PSSM splits 切图集矩形（`FC:2752-2770`）；omni cube 前 6 pass 渲立方体深度、第 6 pass 后 `copy_cubemap_to_dp` 回blit（`FC:2884-2900`）；spot 单矩形；area 双抛物面。
- `_render_shadow_append`（`FC:2910-2984`）只填 SECONDARY 列表并记录 `ShadowPass`；`_render_shadow_process`（`FC:2986-3001`）flush 实例缓冲并补建 uniform set；`_render_shadow_end`（`FC:3002-3011`）无 barrier 连续提交全部 draw list。

## 辅助 pass

| Pass | 位置 |
|---|---|
| `_render_particle_collider_heightfield` | `FC:3013-3059` |
| `_render_material` | `FC:3061-3121` |
| `_render_uv2` | `FC:3123-3201` |
| `_render_sdfgi` | `FC:3203-3290` |

## Uniform Set（详见 Pass总览）

- **set0** `_update_render_base_uniform_set()`（`FC:3292-3482`）。
- **set1** `_setup_render_pass_uniform_set()`（`FC:3484-3897`，4.8 签名含 `p_is_multiview`；binding24 back depth `FC:3709`、binding25 back color `FC:3722`、binding34 SSIL `FC:3827`）。
- **SDFGI 专用 set** `_setup_sdfgi_render_pass_uniform_set()`（`FC:3899-4102`，binding24-27 为四张 image）。

## 几何实例与管线（`FC:4298-5238`）

- `_geometry_instance_add_surface_with_material`（`FC:4298-4432`）：由 shader 特性打 `FLAG_*`（alpha pass 判定 `FC:4330-4342`、`is_animated` → MOTION_VECTOR `FC:4346-4348`、阴影共享材质 `FC:4361-4374`）。
- `can_sdfgi` 判定（`FC:4640-4646`）。
- `_mesh_compile_pipelines_for_surface`（`FC:4811-4956`）与 `_update_dirty_geometry_pipelines`（`FC:4983-5012`）：全局需求位变化时全量重编译。
- `mesh_generate_pipelines`（`FC:5117-5171`）、构造函数（`FC:5238` 起：best-fit normal、DFG LUT、TAA/FSR2/SSEffects 实例化）。
