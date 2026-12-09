# ACDSee JXL 插件 — 开发交接记录（面向 AI / 接手开发者）

> **本文档的定位**：这不是一份面向终端用户的产品介绍，而是一份**工程交接记录**。它记录了本项目从零到可用的完整过程、做出的技术选择、踩过的坑，以及验证方法。目的是让后续接手的 AI 在执行类似工作时**不要重复走弯路**。

---

## 1. 现状速览（TL;DR）

| 项 | 值 |
|---|---|
| 成品插件 | `D:\code\AI\ID_JXL.apl`（2.3 MB，32 位，自包含） |
| llibjxl版本 | 0.12 |
| 许可证 | MIT（`LICENSE`） |
| 目标环境 | ACDSee 3.1 / Pro 5，32 位 |
| 支持范围 | 静态 JXL；动图仅首帧，按单页上报 |
| 体积 | 2.3 MB（`-s` + `--gc-sections`；**不能用 LTO，见 4.6**） |
| 性能参考 | 3200×2400 无损样本：全图打开 ≈0.35 s，256×192 缩略图 ≈0.54 s |
| 依赖 | 仅 Windows 系统 DLL（ADVAPI32/KERNEL32/msvcrt/SHELL32/USER32） |

导出函数固定为 8 个 `IDP_*`（`IDP_Init`、`IDP_GetPlugInInfo`、`IDP_ShowPlugInDialog`、`IDP_OpenImage`、`IDP_CloseImage`、`IDP_GetImageInfo`、`IDP_GetPageInfo`、`IDP_PageDecode`），一个都不能少、不能有修饰名。

---

## 2. 工作阶段摘要

| 阶段 | 做了什么 | 结论 / 产物 |
|---|---|---|
| 需求评估 | 根据已有的 WebP 代码库，判断 WebP 插件能否改文件名底色、能否显示 ZIP 内首图封面 | 底色可行（`ID_FormatInfo.color`）；**ZIP 封面不可行**（SDK 无接口，见 3.2） |
| 首版 JXL | 模仿 WebP 接口层，写出一份 jxl 插件，用 libjxl one-shot 解码 | 功能正确，但慢且大（7.2 MB） |
| 性能第 1 轮 | 接线程池、整数缩放、换 `jxl_dec` | ≈7× 加速，3.0 MB |
| 性能第 2 轮 | 延迟解码到 `PageDecode`、自适应线程、strip/gc-sections | 再提速，2.3 MB |
| Bug 修复 | 解决"进压缩包目录卡顿/闪退" | 签名前置嗅探 + 消除死循环 + 尺寸防护（见 6.1） |
| 文档 | 中英文 README、MIT LICENSE | 本文件 |

---

## 3. SDK / 架构层面的硬约束（别再重新验证这些死路）

### 3.1 接口就 8 个导出，是 IDP 解码插件
`plugin/ID_JXL.cpp` + `ID_JXL.def` 定义全部导出。SDK 头 `plugin/ID_PlugIn.h` 与 WebP 模板的 `ID_Plugin.h` **逐字节相同**，可直接复制。`__stdcall` + DEF 文件导出无修饰名。

### 3.2 ZIP/RAR 内首图封面：**做不到**
ACDSee 的 IDP SDK 里没有任何 archive / cover / thumbnail-provider 接口。封面由 ACDSee 核心决定，插件无法介入。**这个需求已经评估过两次，不要再花时间找接口。**

### 3.3 文件名底色由 `ID_FormatInfo.color` 控制
写入 `RGB(210,255,255)`。注意 ACDSee 会二次处理颜色：曾写入 `(255,255,227)`，界面显示 `(255,255,247)`。所以**显示值 ≠ 写入值属正常现象**，不要据此反复调色。

### 3.4 输出格式必须是 24 位、自下而上的 BGR DIB
`BITMAPINFOHEADER`（biHeight 为正）+ 4 字节对齐 stride。透明像素在解码时按 8 px 棋盘格（224/192）合成进 BGR。

### 3.5 ACDSee 会拿压缩包里每个文件调用所有插件的 `OpenImage`（关键！）
它按内容嗅探，**不看扩展名**。这意味着你的插件会被成千上万次地调用去识别根本不是本格式的数据。`OpenImage` 必须做到**非本格式时零成本快速失败**。这是 6.1 那个严重 bug 的根因，也是整个项目最重要的一条架构约束。

### 3.6 虚拟文件读取：`pfFillBuffer` 的语义
`ID_SourceInfo` 注释：`pfFillBuffer(pParam, dwPos, pdwNewPos)` 请求宿主把数据填充到字节位置 `dwPos`。WebP 模板的写法是传 `psi->dwLen`（当前完整长度）、要求 `dwNewPos == dwLen`。**这段逻辑本身没错**，不要怀疑它——真正的问题是它后面发生了什么（见 6.1）。

---

## 4. 编译与工具链避坑

前略；开始工程前问问ai要什么工具链

### 4.4 windres：控件类名必须带引号
RC 文件里裸写 `BUTTON` / `STATIC` 会语法错误，要用 `CONTROL ..., "BUTTON"` / `"STATIC"`。

### 4.5 消除 `libwinpthread-1.dll` 依赖
libjxl 用了线程，默认会动态链接 pthread。链接参数加 `-static`（配合 `-static-libgcc -static-libstdc++`）把运行库全部静态进去，成品才能自包含。

### 4.6 **绝对不要用 `-flto`**
加 LTO 后链接失败：`undefined hwy::SupportedTargets()`——破坏了 libjxl 自带的 `hwy_list_targets` helper。已在 CMake 注释里标明。可安全使用的是 `-ffunction-sections -fdata-sections` + `-Wl,--gc-sections` + `-s`。

### 4.7 其他小坑速查
| 现象 | 原因 / 解决 |
|---|---|
| `snprintf` 未声明 | 补 `#include <cstdio>` |
| 冒烟测试找不到 `jxl_export.h` | 加 include 路径 `build/libjxl/lib/include` |
| `_imp__JxlXxx` 未解析 | 定义 `JXL_STATIC_DEFINE`（静态库无 `__imp__` 导入符号） |
| 带 alpha 的测试图编码失败 | `JxlEncoderInitBasicInfo` 后要设 `info.num_extra_channels = 1` |
| 无损纯红解出 B=18，以为颜色错了 | 是**有损**编码的 XYB 转换导致；改用 `uses_original_profile=JXL_TRUE` + `SetFrameLossless` 的无损测试，BGR 精确为 `(0,0,255)` |
| libjxl 0.13 的 `JxlEncoderAddImageFrame` 签名对不上 | 新版第一个参数是 `JxlEncoderFrameSettings*`，用 `JxlEncoderFrameSettingsCreate(enc,nullptr)` 取得 |

### 4.8 链接器 stdcall fixup 警告可忽略
`resolving _IDP_Xxx by linking to _IDP_Xxx@N` 这类警告是 DEF 导出配合 `__stdcall` 的正常现象，导出名仍是无修饰的，不影响功能。

---

## 5. 性能优化经验

按收益从大到小：

1. **接 libjxl 线程池**（最大收益）：用 `JxlThreadParallelRunner`，进程内按线程数（1..8）懒创建、复用 runner。单线程全量解码是最初慢的主因。
2. **把解码推迟到 `PageDecode`**：`OpenImage` 只解析头部（≈1 ms）。只有在这里才知道 ACDSee 要缩略图还是全图，才能选合适线程数——**全尺寸 8 线程，缩略图 4 线程**。
3. **整数缩放替代逐像素 double 采样**：分同尺寸直拷 / box 平均缩小 / 16.16 定点双线性放大三条路径。
4. **换 `jxl_dec` 而非完整 `jxl`**：解码插件不需要编码器，7.2 MB → 3.0 MB。注意 `jxl_dec` 不链接编码 API，冒烟测试要单独链完整 `libjxl.a` 才能生成测试图。
5. **`--gc-sections` + `-s`**：3.0 MB → 2.3 MB。
6. **缓存策略**：解码结果保留到下一次解码或 `CloseImage`，避免同一张图重复解码。用户明确要求"速度优先，占用其次"。
7. **全局串行锁 `g_decodeMutex`**：一个 runner 实例不能被并发使用，所以保留串行锁。副作用是多图并发解码会排队，但在 3.5 的修复后，非本格式文件根本不会走到解码，争用已大幅下降。**不要为了去掉这把锁而改动 runner 共享策略。**

---

## 6. 正确性 Bug 与诊断教训

### 6.1 最严重的一次："进压缩包目录卡顿，100+ 包闪退"

**现象**：装了本插件后，浏览含 ZIP/RAR 的目录极慢，超过 100 个包 ACDSee 直接退出；**连包里完全没有 JXL 的压缩包也卡**。用户没装本插件时一切正常，且**同时装了 WebP 插件却没这个问题**。

**我最初的诊断是错的**（务必记住）：我一度把 `pfFillBuffer` 本身当成主因，说"两边代码一样所以 WebP 也该卡"，逻辑上讲不通。用户追问后才重新核对，找到真相。

**真正原因**：两边 `pfFillBuffer` 代码确实逐字一致，差异在它**之后**的头部探测：

| | WebP（没问题） | JXL 旧版（卡死） |
|---|---|---|
| 数据 | 非拥有 `std::span`，**零复制**，`src_bytes_ = bytes` 只存指针 | `input_.assign()` **把整份文件复制进内存** |
| 探测 | `WebPGetFeatures()` 扫头部，不是 WebP 立即返回 | `JxlDecoderCreate()` + `ProcessInput()` 完整流程 |
| 异常 | libwebp 无死循环 | `parseHeader` 的 `for(;;)` 未处理 `JXL_DEC_SUCCESS`（枚举值 **0**），某些输入会**无限空转** |

ACDSee 对每个虚拟文件都调一次 `OpenImage`，JXL 旧版每次都复制整文件 + 建解码器 + 可能死循环，几百个文件就把 32 位进程压垮。

**修复三件套**（都在 `codec/` 和 `plugin/JxlPlugin.cpp`）：
1. `JxlDecoder::checkSignature()` 用 libjxl 的 `JxlSignatureCheck` 只读前 16 字节，在 `OpenImage` 里置于 `pfFillBuffer` **之前**；非 JXL 直接 `IDE_UnknownFormat`，不 fill、不分配、不建 decoder。
2. `parseHeader` 改成 64 步有限循环，**任何**未列举状态都退出；`JXL_DEC_SUCCESS` 不再落空。
3. 加上尺寸/长度上限：`MaxInputBytes=256MB`、`MaxDim=16384`、`MaxPixels=64MP`；`uint32→int` 前先校验；`pBuf` 空指针防护。

**元教训**：当用户说"A 有问题但 B 没问题、两边代码看起来一样"时，**不要停在"看起来一样"的结论上**，一定要逐行对比两条路径在差异点之后的完整行为。"代码相同"和"行为相同"是两回事。

---

## 7. 验证配方（改完代码照这个跑）

构建：
```sh
/d/code/AI/cmake-3.31.6/bin/cmake.exe --build /d/code/AI/JXLPlugin-main/build -j 4
```

导出与依赖检查：
```sh
/d/code/AI/mingw32/bin/objdump.exe -p build/bin/ID_JXL.apl | sed -n '/\[Ordinal\/Name Pointer\] Table/,+11p'
/d/code/AI/mingw32/bin/objdump.exe -p build/bin/ID_JXL.apl | grep "DLL Name"
```
应见 8 个 `IDP_*` 导出，且 DLL 依赖只有系统库。

功能冒烟（写一个临时 32 位测试程序，链接 `JxlDecoder.cpp.obj` + `libjxl_dec.a`/`libjxl.a`/`libjxl_cms.a`/`libhwy.a`/`libjxl_threads.a`/brotli，加 `-DJXL_STATIC_DEFINE`）：
- **颜色**：无损纯红 → BGR 必须是 `(0,0,255)`（有损测试会被 XYB 污染，别用）
- **透明**：alpha=0 区域 → 棋盘格 `(224,224,224)`
- **缩放**：请求 16×16 → 输出尺寸正确
- **签名拒绝**：JPEG/PNG/ZIP/RAR4/RAR5/GIF/BMP/随机数据 → `Invalid`
- **死循环回归**：4000 组畸形/截断/仅签名数据调 `setInput`，必须全部在毫秒级返回、无一挂起（修复前这里会挂）
- **真 JXL**：签名识别为 `Codestream` 或 `Container`

最终把 `build/bin/ID_JXL.apl` 复制到 `D:\code\AI\ID_JXL.apl`，删除临时 `bench/` 目录。

**集成验证依赖用户环境**：需要用户在真实 ACDSee 里用开启 `DEBUG_JXL_TRACE=ON` 重建的插件，在大量压缩包目录用 DebugView 观察——非 JXL 文件应只出现 `fast reject`，不出现 `pfFillBuffer`。CI/本地无法替代这一步。

---

## 8. 与用户协作的约定

- **速度优先，占用其次**——用户明确的性能取舍。
- About 窗口只显示 `Version 1.0.0`，**不写作者/版权行**。
- 图标由用户提供。
- 替换插件后提醒用户**清一次 ACDSee 缩略图缓存**，否则旧缩略图不会重算。

---

## 9. 文件地图

```
JXLPlugin-main/
├── CMakeLists.txt              # 顶层：C++20、输出路径、libjxl 选项、gc-sections（禁用 LTO 的说明）
├── LICENSE                     # MIT
├── README.md / README.zh-CN.md # 本文档（英/中）
├── codec/
│   ├── JxlDecoder.h            # 解码封装：签名枚举、上限常量、checkSignature
│   ├── JxlDecoder.cpp          # parseHeader/decodeImpl、线程池、整数缩放、棋盘格合成
│   └── CMakeLists.txt          # 链接 jxl_dec / jxl_cms / jxl_threads（PRIVATE）
├── plugin/
│   ├── ID_JXL.cpp              # 8 个 IDP_* 导出
│   ├── ID_JXL.def              # 无修饰导出表
│   ├── ID_PlugIn.h             # SDK 头（与 WebP 模板相同，勿改）
│   ├── JxlPlugin.h/.cpp        # 接口层：OpenImage 快速拒绝、自适应线程、About、图标注册
│   ├── dllmain.cpp             # 保存 hModule，退出清理单例
│   └── res/                    # resources.rc / resource.h / jxl.ico
└── build/
    └── bin/ID_JXL.apl          # 构建产物
```

第三方组件许可证：libjxl / skcms 为 BSD-3-Clause，Highway 为 Apache-2.0，Brotli 为 MIT；插件源码本身为 MIT。
