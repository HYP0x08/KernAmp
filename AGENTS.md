# AGENTS.md

面向在本仓库工作的 AI 编码代理（Claude Code、Codex 等）的项目说明。基础版，后续按需补充。
`CLAUDE.md` 通过 `@AGENTS.md` 引用本文件，内容只维护在这里。

## 项目是什么

KernAmp：在电脑上以指令级模拟 Motorola **DSP56720**（DSP56300 家族，24 位定点），直接运行
Kemper Profiler 自己的 DSP 固件来出声，并封装为 VST3 插件。不是建模，而是原固件在模拟芯片上跑。

- 公开仓库：`github.com/HYP0x08/KernAmp`（2026-12-07 起公开）。本项目是 Andre Zaiats 的
  [Zamphenom](https://github.com/andrezaiats/zamphenom) 的 fork，2026-12-07 改名 KernAmp（插件 ID 换成 `'Kern'` / `'KAmp'`，
  配置目录换成 `KernAmp/`，读不到时读旧的 `Zamphenom/config.json`；环境变量前缀 `KERNAMP_`）。文件头保留原作者的版权行。
  下面的记录里 2026-12-07 之前的日期属于改名前，那时的名字、路径（`vst/Zamphenom`、`zamphenom_*`、`ZAMPHENOM_*`）已统一替换。
  2026-12-09 至 2026-12-11 工作副本里曾改名 Verner（插件 ID `'Vrnr'` / `'Vern'`），从未提交或发布；2026-12-11 所有者决定改回 KernAmp，
  因为改动要贡献回这个项目：目录、文件、类 / 命名空间、环境变量、插件 ID 都回到 HEAD 的写法。在那几天里存过设置的 `Verner/config.json`
  仍作为最后一个回退被读取（`GetVernerConfigPath`；路径里的旧名字是有意写的）。
  **这是在没有 Mac / 宿主构建的情况下做的**：改回后的构建、`KernAmp.vst3` 加载都没验证。

- 语言：C++17（引擎/插件），Python 3 标准库（`tools/` 下的固件/音色工具）
- 构建：CMake ≥ 3.15
- 许可证：GPLv3（随 dsp56300 引擎）
- 目标固件：**14.2.1 / 14.2.2**（MK1 CPUV2 程序；MK2 用同一套 DSP 程序）；内部 DSP 采样率固定 44.1 kHz

## 硬性边界（必须遵守）

1. **BYOF / BYOR**：仓库不得包含任何 Kemper 固件、DSP 段文件（`.p24`）、音色（`.kipr/.krig`）、
   rig stream（`.stream`）、音频采样。`.gitignore` 已拦截，别绕过，也别在代码里内嵌这些数据或其常量。
2. **仓库是公开的；导入 kaos.bin 时从用户自己的更新包推导 18 个 DSP 段文件**（`update/DspSegments`，所有者 2026-12-07 决定
   公开这一步：用户只需要 kaos.bin）。这是有意识的取舍：上游 Zamphenom 出于法律风险刻意没做这一步（kaos.bin 谁都能从官网下载，
   有了它不需要拥有设备也能运行固件），风险由所有者承担。代码只解析用户提供的更新包，**不得内嵌固件内容或由它算出的数据**。
   不接受修改第三方程序（如 Rig Manager）的补丁工具。维护者本机的 `research/` 和其他未跟踪的本机文件不在仓库里：
   **提交前看 `git status`，只提交自己改的文件，不要 `git add -A` / `git add -f` 把本机文件带进来**。
   ROM 类数据（固件、段文件、解包内容、音色、演出、音频）在任何情况下都不入库（`.gitignore` 已拦截）。
3. **禁止 `-ffast-math`** 及任何破坏定点位精确（bit-exact）的编译选项/改动。
4. 动到信号通路的改动，必须说明如何验证（与真机 A/B、听感测试等），"能编译"不够。

## 目录结构

| 路径 | 内容 |
|---|---|
| `core/` | `KemperCore`：引擎封装层（启动、rig 注入、`renderBlock`、SPINSKIP、JIT 调度）。`KemperCoreC.*` 是给 FFI（Python ctypes 等）用的 `extern "C"` ABI，产物 `libkempercore_c` |
| `engine/dsp56300/` | **已修改的** dsp56300 模拟器 fork，直接 vendored 在仓库内（无 git submodule）。含 `dsp56kEmu`（核心）、`dsp56kBase`、`asmjit`、`vtuneSdk`、`disassemble`、`dsp56kTestRunner` |
| `vst/KernAmp/` | iPlug2 插件（APP + VST3）。`KernAmpConfig.*` 保存用户选的段目录/rig 路径；`tests/smoke.cpp` 为无 DAW 的冒烟测试 `kernamp_smoke` |
| `vst/bootstrap.sh` | 按固定版本拉取 iPlug2 + VST3 SDK 到 `vst/iPlug2/`（不入库） |
| `examples/render.cpp` | 最小端到端示例 `kernamp_render`：启动 → 加载 rig → 渲染 WAV → 每个 TDM slot 输出一个 WAV |
| `tools/` | `kaos_decode/unpack.py`（解混淆更新包）、`extract_dsp_bootstrap.py`（只取两个启动加载器）、`kipr2stream.py` + `kipr.py` + `kwire.py`（`.kipr` → ARM→DSP 消息流） |
| `dsp_segments/1421/MANIFEST.md5` | 18 个段文件的校验清单（只有清单，没有文件） |

## 运行时数据流

1. 从 `segDir` 读取 `segNN_<P|X|Y>_<hexaddr>_<N>w.p24`（每字 3 字节大端），写入 P/X/Y 内存；
   地址 ≥ `0x30000` 为共享 RAM，同时镜像到 P/X/Y。
2. 复位、设置时钟（24.576 MHz EXTAL，PCTL `0x2B60C2`），PC 跳到 `entry = 0x802`（快速启动捷径；
   另有 REALBOOT 路径重放启动 ROM 流）。
3. rig stream 经 `loadRig()` 排队，由 `feedRigBytes()` **按帧节流**推入 SHI FIFO（字节高位对齐 `<<16`，
   消息间隔 `msgGap`/`msgGapSmall`）。一次性塞入会比真机快 ~15 倍并导致固件状态失步。
4. 输入音频走 ESAI RX（单声道 24 位，填满所有 slot）；输出从 ESAI TX 采集，**主立体声 = slot2/slot3**
   （slot0 是 DirectOutput 干声，slot1 近似噪声底）。
5. 参数实时修改：把 NRPN 编码成 SysEx（func `0x0B` WriteSingle），经 `sendSysEx()` 注入。

## 关键约定 / 易踩的坑

- **固件版本相关常量**：`spinSkip = {0x893}` 只适用于 14.2.1（8.0.6 是 `0x89f`），不要混用。
- VST 和 example 的已验证配置：`jitAfterFrame = 8000`、`instrPerFrame = 44000`、`msgGap = 200`、
  `msgGapSmall = 40`。`jitAfterFrame` 不能小于约 5000：固件在第 2800–4600 帧左右运行一个启动期"链接器"
  （P:$19F2），通过 X 写入改写共享 RAM 里的代码，JIT 不跟踪这种写入，之前编译好的代码块会过期，结果每个音色都比
  解释器低约 1.1 dB。`jitAfterFrame <= 1` 会在 rig 加载后切换到 JIT，恰好破坏随后的 NRPN 消息；
  `instrPerFrame` 低于 44000 会产生可闻失真。改这些值需要重新做音频验证。
- **输入是两路 ADC**：固件只读 RX0，但把 TDM 的 slot 0 和 slot 1 当作同一个吉他输入的两路 ADC，slot 1 的增益
  低 24 dB（÷16），由输入包络控制的交叉淡化在信号变大时从 slot 0 切到 slot 1。`KemperCore` 的 RX 回调必须送
  slot 0 = 采样、slot 1 = 采样 / 16、其余 slot 为 0。所有 slot 送同一个值会让输入级变成随电平变化的扩展器，
  只送 slot 0 会在输入约 −6 dBFS 以上时让主通路静音。
  2026-12-28 起输入可以比 24 位满幅大（最多 +24 dB）：slot 0 像真 ADC 一样削顶，slot 1 从**没削顶**的采样算（真机那一路还有 24 dB 余量）。
  24 位以内的输入结果不变（`dsp_bench` 4 个音色 5 s 逐字节相同）。
- **吉他输入的模拟级（`vst/KernAmp/InputStage.h`，2026-12-28）**：用户拿同一个音色和 Profiler Player 做 A/B，经 USB 录的 DI 在 KernAmp 里要加
  11–12 dB 才有同样的失真，这是对方听到的唯一差别。以前宿主采样直接当 ADC 数据（宿主满幅 = slot 0 满幅）。实测固件把吉他输入送到 USB / S/PDIF 的 DI
  时经过一个一阶搁架：低频 −12.04 dB（÷4），高频 −19.9 dB，689 Hz 处 −13.03 dB；MK1（测 S/PDIF）/ MK2 / Stage MK2 / Player 型号值、14.2.1 / 14.2.2、
  −50 到 −10 dBFS 都一样。推断真机在 ADC 前有模拟高频提升（预加重），固件再压回来（没有看过电路）。所以平直的 DI 直接喂进去，低频少 12 dB、高频少 20 dB，
  又小又暗。`InputStage` 是它的逆滤波器，三条宿主输入路径都经过它（`GuitarWord`）；Return 不经过：固件那一路是平直的（实测 +6.02 dB）。
  在插件里做，不在 `KemperCore` 里：`dsp_bench` / `rack_e2e` / `kernamp_render` / C ABI 仍是原始 ADC 电平，旧的基准数据不变。
  - 验证（`research/di_level_probe`，实录吉他 4 s）：固件自己的 USB reamp 输入（USBAudioMode = 1，X:$3A008 环）和"DI → InputStage → 吉他输入"
    的主输出相差：init 音色峰值 −40 / −20 / −6 / −1 dBFS 时 −55 / −63 / −63 / −63 dB，Engle Safe Age −51、5150 Heavy −54、6505 #2 −37 dB（−12 dBFS）；
    同一输入重复两次本身就差 −58 dB。电平偏 1 dB 时是 −19…−32 dB；两路 ADC 一起削顶（−1 dBFS）时 −20 dB。
    `input_stage_test`（不需要固件，CI 跑）：输入级 + 固件频响 ±0.001 dB 平直、余量、NaN / inf。**没有和真机重新 A/B，没有听感测试**；core1 没有模拟，
    它到 USB 之间若还有增益这里看不到（反馈的 11–12 dB 和低频的 12.0–12.2 dB 一致）。
  - **Clean Sens**：真机录出的 DI 随音色的 Clean Sens（1156）1:1 变化，放大器的失真不变；固件的 reamp 通路按当前音色的 Clean Sens 补回来，KernAmp 不补
    （ENGL Morse Lead 是 −4.7 dB，DI 要另加 4.7 dB，补上后差 −56 dB）。基准是 Clean Sens = 0 dB 时录的 DI。
  - 主机参数 "Kemper Input Level"（`kInputStage`，默认开，不可自动化），工程状态版本 6；版本 ≤ 5 和无版本的旧工程恢复成关，声音和存的时候一样。
    开关在 DSP Info 页的 "Guitar input"（Profiler / raw，桌面和手机同一个视图），改动经宿主参数存进工程。
    验证：用最小 VST3 宿主（`research/vst3_state_probe`，SDK 的 hosting 代码，离线）加载构建出的 `KernAmp.vst3`，init 音色、实录吉他 −20 dBFS 峰值：
    44100 / 48000 / 47999 Hz（直通 / 重采样 / 线性回退）打开 −26.4 / −26.3 / −26.3 dBFS，关闭 −33.5 / −33.3 / −33.4；版本 5 / 3 / 无版本的状态恢复成关，版本 6 保持原值。
    App 界面测试命令 `savestate` / `loadstate` / `inputlevel`。真实 DAW 里没有试过。
- **解释器（`-int` / `jitAfterFrame = -1`）是正确性基准**；JIT 只为速度。JIT 模式下 hook 按基本块触发，
  不是按指令。
- **单指令 DO 循环体在寄存器里迭代**（2026-11-20，`JitConfig::doLoopBodyInRegisters`，引擎默认关，`KemperCoreConfig::jitLoopBodyInRegs`
  默认开）：箱体 FIR 的内层循环（P:$2CD8，`mac y0,x0,a x:(r0)-,x0 y:(r6)+,y0`，每个输出样本 510 次）原来占繁忙线程 52%：循环体块每次迭代
  跳回块开头，寄存器每次从内存读出、写回（arm64 每次迭代约 75 条指令）。现在这种块像 REP 一样在寄存器里跑完剩下的迭代（`JitOps::doLoopBodyInRegisters`，
  复用 `rep_exec` 拆出来的 `repLoopLC` / `repLoopCycle`），然后照旧做 do_end；块的进出和调度器之间的往返不变，所以中断 / 外设时序不变。
  只对不能改变循环的单字指令开（`JitBlock::loopBodyInRegisters`：无分支 / DO / REP / 栈 / LA / LC / SR 模式位写入，不读 CCR，不访问外设，
  且没有 maxDoIterations / doLoopExitOnPendingInterrupt）。验证：4 个音色（6505 #2、init、ENGL Morse Lead、SLO100，14.2.2 MK2，`dsp_bench`
  的 out.raw）与优化前**逐位相同**；Windows x64 版（wine）开 / 关逐位相同且等于 arm64；Crunch（14.2.1）JIT = 解释器 8 个 slot 全同；
  `multi_e2e` 通过；单元测试 `doLoopBodyInRegisters`（6 种计数，对比 C++ 算的和）、`doLoopBodyInRegistersEquivalence`（14 种循环体 × 5 种计数，
  开 / 关全部状态相同），并在默认打开的情况下跑过 arm64 Debug 与 x86_64 Debug（Rosetta）全部测试。现有测试里没有别的单指令循环体，覆盖主要靠这两个测试和真实固件。
  速度：原生 arm64 单实例 DSP 负载 20–22% → 14–15%（4.8 → 7.0 倍实时，加上 `renderBlock` 里两处每块检查改成内联判断后 7.2 倍）；wine 下的 Windows 版 27% → 21–22%。
- **箱体 FIR 的 C++ 内核、帧同步整步跳过、`renderBlock` 快速路径**（2026-12-11）：
  - FIR 内核（`JitConfig::doLoopMacKernel`，`KemperCoreConfig::jitMacKernel` 默认开，`KERNAMP_MACKERNEL=0 / 1` 覆盖）：`doLoopBodyInRegisters`
    遇到操作码 $f0d0d2（`mac y0,x0,a x:(r0)-,x0 y:(r6)+,y0`）时，整个循环交给 C++ 的 `callDspFirMacLoop`：用 int64 精确累加，
    56 位溢出时、非线性寻址（m0 / m6 ≠ $ffffff）或其他它不认的情况返回 0，照旧走 `repLoopLC`。单元测试 `doLoopMacKernelEquivalence`（开 / 关全部状态相同，15 种情况）。
  - JIT 的帧同步自旋跳过（`skipToFrameSync`）快进到外设事件本身，不再少一步（`DSP::setFrameSyncSkipFullStep`，`KemperCoreConfig::jitSkipFullStep`
    默认开，`KERNAMP_SKIPFULL=0 / 1` 覆盖），和 2026-11-20 解释器侧的 SPINSKIP 改动相同：每帧少约 1.8 次循环。
  - `renderBlock` 快速路径：稳定状态（JIT 已启用、没有调试范围 / PC 统计 / rig 注入 / post-exec 钩子 / SPINSKIP2、spinSkip 至多一项）时，
    循环里每次都要判断的不变量提到循环外；其余情况走原来的通用循环（`KERNAMP_NOFASTLOOP=1` 强制通用循环，用于对比）。
  - 验证（M1 Max，14.2.2 MK2，`dsp_bench` 10 s、块 512、3 次取最好；6505 #2、Value Crunch #1、Sold S+L+O crunch、High Watt crunchy）：每一步之后
    out.raw 的 MD5 都与改动前**逐位相同**；实时倍数 5.41 / 4.77 / 5.34 / 5.26 → 7.01 / 6.23 / 6.97 / 6.82（约 +30%）。`dsp56kTestRunner` 在 Linux x86_64 通过，CI 两个平台都跑了。
  - 测过、没有收益、已撤回（不在本次提交里）：`renderBlock` 里再跳过帧同步等待的 TFS 置位那一半（P:$891；JIT 自己的跳过已经停在事件上）；
    `isInterruptMasked` 里 IPR 字段改用查表（在噪声内）。
  - 测量工具：`dsp_bench` 打印每帧循环次数，`KERNAMP_PCHIST=1` 统计每次循环结束时的 PC，`KERNAMP_DISASM=<lo>-<hi>` 反汇编热点附近；
    `-DKERNAMP_PERIPH_STATS` 构建统计下一个外设事件由谁决定、帧同步跳过的情况（只用于测量构建）。计时只算预热和音色加载之后的部分。
    剖析（6505 #2，加载后）：每帧约 78 次循环，其中 24 次停在 P:$893 帧同步自旋（每个外设事件 / 中断一次），每帧 16 个外设事件（8 个 ESAI slot、8 个定时器）；
    快速路径之后 FIR 内核约 8%，ESAI 时钟 / execTX / execRX 约 10%，中断分派约 5%，其余是 JIT 代码。
- **MIDI CC / NRPN**（2026-11-20，所有者要求，依据所有者提供的《KEMPER PROFILER MIDI Parameter Documentation 14.2》）：音频线程 `ProcessMidiMsg` 把 CC 放进
  SPSC 环，UI 线程 `OnIdle` → `KernAmp::HandleMidiCC` → `RackEngine::HandleMidiCC`，和面板按键 / 旋钮走同一套模型写入（灯、LCD 弹出、UNDO、STORE 都跟着）。
  所有 MIDI 通道都收（真机默认 OMNI）。已做：16（A–REV 全部开关：有开着的就全关并记下，再按恢复那些）、17–20 / 22 / 24（模块 `[EnableParam]`，单元第 3 位，
  = 文档的 On/Off）、26 / 28（DLY / REV 关，不保留尾音：先发该槽 `StompMuteTail`（ActionController1，16098 起），再关；它发 1 是按名字推断的，
  听感没验证）、27 / 29（关，保留尾音）、30（TAP：1 = 按下、0 = 松开，单独的 0 = 按下 + 松开；进 DSP 自己的 TAP，按住 = Beat Scanner，见下文"TAP / Beat Scanner"）、31（调音器开 / 关，回到原模式）、
  33 / 34 / 35（旋转音箱快慢 = 类型 69 的模块参数 30；延迟无限 = 类型 145–166 的参数 95；延迟 + 混响冻结 = 类型 145–166 / 177–193 的 `Freeze`（ActionController2）；
  这三个按演奏操作写（`SetGlobal`，不算音色修改））、47（演出模式：预选演出）、48 / 49（演出模式：0 = 预选 ±1；1 = 先 ±1，按住 600 ms 后每 200 ms 再走一步，0 停（时间是推断的）；浏览：0 = 下 / 上一个音色，
  1 = ±5，2 = 下一组五个的第一个 / 上一组的最后一个）、50–54（演出模式：加载预选或当前演出的槽 1–5；浏览：当前五个一组里的第 n 个；值 0 忽略；
  按的是已经加载的槽 / 音色时 = Morph 键：1 按下、0 松开，见下文"Morph 键"）、10（Panorama，NRPN 515）、68–71（DELAY / REVERB 四个旋钮的参数）、72（GAIN，宿主参数）、73（`Global/MonitorOutputVolume`
  16285，插件没有监听输出，听不到）。7 位值按文档 CC 119 的映射（64 → 8192，127 → 16383，`RackEngine::Midi7To14`）。NRPN：CC 99 / 98 地址、6 + 38 或 119 值，
  文档的地址（页 × 128 + 号）就是模型的参数号（`rack_e2e` 核对了 A = 50、DLY = 60、REV = 61、On/Off + 3、Panorama 4/3），写法同 Rig Manager（< 16256 是音色修改）。
  **踏板**（2026-11-21，ARM 逆向，见 `research/AGENTS.md`）：ARM 的 `DSPOutFilter` 把 `Controller00x_ToDSP`（400001 / 400004 / 400007）以 **DSP 参数 1 / 4 / 7** 发出，
  所以 CC 1 / 4 / 7（哇音 / 移调 / 音量）= 写 DSP 参数 1 / 4 / 7（`RackEngine::sendPedal`，不进模型、不算修改；换音色和重新预热后按当前位置重发）。
  **Morph** 在 ARM 计算（`Parameter::GetMorphedValueRaw`：`a + (((b − a) × m + 0x2000) >> 14)`）：音色 func 8 块的后一半是 Morph 值（`KiprRig::morph`），
  CC 11 = 位置，CC 80 = Morph 键（1 按下 / 0 松开），按音色的 Rise / Fall（`RiseFallListTime`）渐变（`Idle` 推进）；有 Morph 值的参数按公式写 DSP，模型保留基础值；离散参数在中点切换（推断）；
  换音色回到 0。验证：`research/pedal_probe`（参数 7：−80 / −32 / −24 dBFS；哇音重心 1012 → 1601 Hz；移调 108 → 221 Hz）、`research/morph_probe`
  （D'Lux 65 Vib：8 个值与公式逐个相同，CC 80 用 2.02 s，Rise 2.0 s）、`rack_e2e`（CC 7 −64.8 dB、踏板不算修改、换音色后保持）。
  **踏板联动**（2026-11-21，系统设置 "Pedal Links"，从 PanelLogic / SystemMIDI / Stomps.xml 的逻辑引擎表读出）：SYSTEM 页第 2 页的 4 个开关
  WahPed > Vol / WahPed > Pitch / MorphPed > Wah / MorphPed > Pitch（`System/MIDI/VolumePedal_to_Wah` 18944、`PitchPedal_to_Wah` 18945、
  `Morph_to_Wah` 18176、`Morph_to_Pitch` 18946，固件默认 0 / 0 / 1 / 1）。它们是 ARM 端设置（≥ 16384，不发给 DSP），由 `RackEngine::m_link` 保存
  （模型换音色时清空，`rigChanged` 用 `Receive` 写回显示；不算音色修改、不进 UNDO：`PanelModel::ForgetEdit`），存进 `config.json` 的
  `pedalLinks`（"0011"，所有实例共用，像设备设置）。规则：CC 1 另外写 DSP 参数 4（WahPed > Pitch）/ 参数 7（WahToVolumeRouting =
  音色里**没有开着的哇音效果** 且 WahPed > Vol 且 非（WahPed > Pitch 且 有开着的踏板移调效果））；Morph 位置另外写参数 1 / 4（MorphPed > Wah / Pitch）。
  哇音效果 = 类型 1–10、12（PedalMode > 1）、116，且模块开着；踏板移调 = 类型 11、13。两对互斥（打开一个关掉另一个）：Vol ↔ MorphPed > Wah，
  Pitch ↔ MorphPed > Pitch。ResetVolumePedal：WahToVolumeRouting 由真变假时，若音色的 `Patch/VolumePedalRange`（581）< 8192 且音量 < 4096，
  音量设为 4096（逻辑表里是 "VolPedRangeIsNotPositive And Volume lt 25p"，阈值按名字推断）。验证：`rack_e2e`（默认值、CC 11 带动 1 / 4、互斥、
  WahPed > Vol 时 CC 1 0 输出 −64.8 dB、Wah Wah 开着时 CC 1 只是哇音、关掉后又是音量、ResetVolumePedal、SYSTEM 页软键切换）。真实踏板没试过。
  **Looper**（2026-11-21）：Looper 整个在 DSP 程序里，ARM 只转发按键。NRPN 16088–16094（ProfMIDI2.xml 的 `looperkeys`：
  `UI/KeystateFLB_1..5_Looper`、`KeystateFLB_BANK_UP_Looper`、`Global/LooperStopAndErase`，DSP 处理函数 P:$5D8B0…$5DB80）就是文档的地址
  125/88–94（Rec/Play/Overdub、Stop、Trigger、Reverse、Half Speed、Cancel Overdub、Erase），按下 = 1、松开 = 0。CC 81 / 82（Looper Start / Stop）=
  前两个键（`RackEngine::looperKey`）；NRPN 125/88–94 直接转发（这些号不在 ProfMIDI.xml 里，`HandleMidiNrpn` 单独处理）。按键不是状态：
  不进 `m_dspWrites`（新引擎从空 Looper 开始，`releaseEngine` 把状态复位），也不算音色修改。**长按**：按下时 DSP 置 X:$1B99 = 344，每 64 帧块减一；
  松开时计时器还没到 0 就忽略（短按），到 0 了才执行长按动作（例如首次录音中长按后松开 = 结束录音、开始播放）。实测阈值 21900 / 22100 帧之间
  （344 × 64 = 22016；逐步加大按下到松开之间渲染的帧数测出）。所以按下和松开间隔超过 0.5 s 就是长按，这是固件行为，不是 bug；App 的界面测试
  在机器很忙时（一步 > 0.5 s）会因此"多走一步"。DSP 回报 `System/LooperState`（15914：0 Empty、1 Stopped、2 Trigger、3 Overdub、4 Playback、
  5 First Recording，文字取 System.xml 的 `LooperStateList`）和 5 个键的灯（15904–15913，Looper1low/up…），插件在 LCD 弹出 "Looper = <状态>"
  （`RackEngine::LooperState`，界面测试 dump 有 `looper` / `lcd.popup` 两行）。SYSTEM 页加了 Looper Volume（16308）和 Looper Loc.（16309：
  Input = 录到的是干声、回放时经过音色；Output = 录处理后的声音，默认）。顺带修了 `FirmwareUi` 的列表解析：`[entry, 文字, 属性, 值]` 形式的条目
  以前被跳过（这类列表整个是空的，LooperStateList 就是这样）。验证：`research/looper_probe`（6505 #2：录 2 s 220 Hz，输入静音后回放 −18.4 dBFS、
  停止 −86 dB、再播放、叠录 330 Hz 后回放里 330 Hz −22 dB（之前 −104）、Stop + Erase；Location = Input 时回放经过功放）；`rack_e2e`（CC 81 同一
  tick 按下 + 松开 → 录音且 LCD 显示、再按 → 输入静音时 −23 dBFS 回放、live 换音色后继续播放、CC 82 → Stopped 且静音、NRPN 125/94 清空 → Empty）；
  App 界面测试 `cc 81 1` / `cc 81 0` 经过音频线程到 DSP。没有接真实踏板 / Remote，Trigger / Reverse / Half Speed / Cancel 只是转发、没单独测；
  引擎重建（设置变化、宿主停用再激活）会丢掉循环。
  **Morph 键**（2026-11-21）：CC 80 和"再按一次当前槽 / 音色"的 CC 50–54 都走 `RackEngine::morphButton`：音色的 `Patch/MorphSwitchMode`（16658，
  Off / On；音色文件里没有时取固件默认值 0）On = 按住生效（按下渐变到 Morph 声音、松开回来），Off = 每按一次切换、松开不管。以前 CC 80 总是 1 = Morph、
  0 = 基础声音（相当于 On）。出厂 363 个音色都没存这个参数。
  **TAP / Beat Scanner**（2026-11-21，反汇编 + `research/AGENTS.md`）：TAP 键在 DSP 里：`Global/Tap`（16002，ProfMIDI2.xml）按下 1 / 松开 0，
  DSP 自己测间隔并回报 `Patch/Tempo`（512）；按住时 DSP 开 Beat Scanner（回报 `Global/BeatDetectionActive` 16086 = 16383，松开 = 0），按听到的拍子
  不断回报速度（132 bpm 的点击声：3 s 130.1、10 s 131.8）。插件的 TAP 键和 CC 30 不再自己算速度（`tap()` 只在跟随宿主速度时用：只移动拍点），
  改为 `dspTap`；最后一次按键 3 s 内（或按住、扫描中）DSP 回报的速度算音色修改，并在 LCD 显示。面板 TAP 键是按下 + 松开（鼠标按住不做
  Beat Scanner）。16002 和 Looper 键一样不进 `m_dspWrites`。验证：`research/tap_probe`（5 次 0.6 s 的按键 → 99.44 bpm）；`rack_e2e`（面板 TAP 4 次
  400 ms → 149.6 bpm、CC 30 4 次 500 ms → 120.1 bpm、CC 30 按住 2 s → 16086 开、松开关）；App 的 `cc 30` 经音频线程。
  **效果键 I–IIII**（CC 75–78，2026-11-21，ProfMIDI.xml `modmatrix1–4` "Remote I..IIII" + Matrix.xml + PedalLogic.xml）：每个键是音色里的一个
  ModMatrix 槽（NRPN 0x5200 + 32 (n−1)：Source，然后 4 组 Type / Modifier / NRPN）；设备上的分配宏（`MatrixSetSlotN` →
  `Setup::ModMatrixAssign(slot, source, …, target)`）把 Source 写成 0x5100 + n−1（`UI/KeystateFLB_STOMP_n`，Remote / Stage 的效果键），目标从
  `ModMatrixTargetNRPNs`（模块开关、Rotary Speed、Freeze、Infinity、固定效果）里选。Type：0 Off / 1 Simple；Modifier：0 Thru / 1 Toggle（固件默认
  1 / 1）。插件（`RackEngine::effectButton`）：Source ≠ 0 时，Toggle = 每次按下把目标取反，Thru = 目标跟着键（按下 1、松开 0）；模块和固定效果开关
  算音色修改，Freeze / Infinity / Rotary 是演奏操作（`SetGlobal`）；LCD 弹出 "Effect Button II = Delay On, …"。**这两种模式的含义是按名字推断的**
  （真正的按键处理在 ARM 原生代码 `Pedals::PedalMatrix` 里，没追完）。**没有分配时切换模块 A–D**（原始 Remote 的 I–IIII，推断）：手头 477 个音色
  （出厂 363 + PROFILING 2-0 Pack + 其他）没有一个存了 ModMatrix，所以实际几乎总走这条。验证：`rack_e2e`（CC 75 → A 开关；模拟分配
  II = DLY Toggle + DLY Freeze Thru：按下 DLY 翻转且 Freeze 1、松开 Freeze 0、再按 DLY 回来、之后静音输入无残留 −87.6 dBFS）；App 的 `cc 75`。
  **效果键、分配页和灯**（2026-11-21，`panel/EffectButtonsView`）：底栏有 I–IIII 四个键（单击 = 按下 / 松开，按住就是按住），
  右键（或 Alt / Ctrl / Cmd + 单击）打开该键的分配页（`RackEngine::OpenEffectButtonPage`，LCD 上的 `PanelModel::CustomPage`）：软旋钮 n 在固件的
  目标列表里选目标 n（Matrix.xml 的 `ModMatrixTargetList 8Stomps` 名字 + 按位置对应的 `ModMatrixTargetNRPNs`，`FirmwareUi::matrixTargets`，41 项，
  第 0 项 Clear），软键 n 切换它的 Thru / Toggle（文字取 `ModifierList`），模块键（A–D、X、MOD、DLY、REV）把该模块的开关加入第一个空目标或移除
  （设备上"按住效果键再按模块键"），EXIT 或其他键关闭。每次修改是一步 UNDO、算音色修改；Source 在有目标时写 0x5100 + n−1 的低 14 位（0x1100 + n−1：
  它的范围超过 14 位，设备怎么存进文件未知，非 0 即"已分配"），全部清空时写 0。灯（`RackEngine::EffectButtonLed`，固件的 FlbSlotOnOff）= 目标 1 的
  状态，颜色取那个模块的效果类型颜色；没有分配时 = 模块 A–D 的灯。**STORE**：音色文件里的参数块一直按"高位字节 + 14 位 id"读写，现在 `ParseKipr` /
  `kipr2stream.py` 把第一个字节当作 id 的第 14 位以上（所有现有文件都是 0，不影响）；`WriteKipr` 对文件里没有的 ModMatrix 单元追加完整的参数块
  （0x5200 + 32 k，13 个值，没改的取固件默认值），放在末尾的非 SysEx 数据之前。这些是 ARM 端参数，`rigPayload` 按 id 选单元，不会发给 DSP。
  验证：`rack_e2e`（分配页、DLY 键加入 / 移除、软旋钮 2 选到 "DLY: Freeze"、软键 2 = Thru、按 CC 76 后灯跟着、I 的灯 = 模块 A 的灯、STORE 后读回、
  存入的音色和不带效果键的同一音色 DSP 流相同）；C++ / Python 流仍逐字节相同；App 截图（底栏四个键、LCD 分配页）。界面测试命令 `fx <i> <0|1>`、
  `fxpage <i>`，dump 里有 `fx.led<i>` / `fx.page`。RM 怎么显示这些分配、设备写出的文件格式都没有对照过。出厂音色没有一个带 Morph 值。验证：`rack_e2e` 的 "MIDI CC / NRPN, knob reset"（模块开关 + LED、CC 16、CC 26 发 StompMuteTail、连续量、NRPN、TAP 每次按下算一次、
  CC 48 / 49 换音色）；App 界面测试 `cc <n> <v>` 走完整路径（CC 68、NRPN + 119、CC 72、CC 31）。真实宿主 / 真实踏板没试过。
- **双击旋钮还原**（2026-11-20，所有者要求）：面板上同一个旋钮 400 ms 内按两次（第一次没拧）→ `RackHost::KnobReset` → `RackEngine::ResetKnob`：参数回到
  **当前音色载入（或上次 STORE）时的值**（`PanelModel::LoadedValue`，`SetRig` 时记下，`ClearEdits` 时更新；是一次可 UNDO 的修改）；没有这个值的设备设置用
  固件参数定义里的默认值。GAIN / VOLUME（宿主参数）由插件按同样的规则还原。TYPE / BROWSE 不处理。面板的 `mDblAsSingleClick` 仍为 true（按键要连按），
  双击是在 `RackPanel::OnMouseDown` 里自己数的。验证：`rack_e2e`（DELAY MIX）、App 界面测试（DELAY MIX、GAIN 双击）。
- **宿主采样率转换**（2026-11-20，所有者要求"正规的 48 kHz 重采样器"）：DSP 固定 44.1 kHz（和真机一样）。以前非 44.1 kHz 的宿主走每块各自的线性插值
  （没有抗混叠，块边界取样钳位、每块 DSP 帧数忽多忽少）：48 kHz 下 10 kHz 衰减 2.7 dB、其余成分只低 18 dB，23 kHz 输入 −7 dB 折回。现在 `HostRate.{h,cpp}`：
  `Resampler`（流式多相 Kaiser 窗 sinc，有理比 L/M（48000→44100 = 147/160，上限 4096 相），通带到较低 Nyquist 的 0.885（19.5 kHz），阻带从较低 Nyquist
  起，90 dB）+ `HostRateBridge`（输入 2 路：吉他 + Return；输出 3 路：L、R、Send；输出 FIFO 先放 4 个零，块内 DSP 帧数可以是 0）。48 kHz 多 113 帧
  = 2.35 ms（88.2 / 96 kHz 2.3 ms，32 kHz 3.25 ms），**不报告给宿主**（`PLUG_LATENCY 0`，44.1 kHz 下 DSP 自身的 4.4 ms 也没报告）。不能化成小整数比的
  采样率仍走旧的线性插值。验证：`resampler_test`（不需要固件，Windows 版在 wine 下也跑过）48 / 88.2 / 96 / 32 kHz：通带 < 0.001 dB，其余成分 ≤ −104 dB，
  22.05 kHz 以上的输入 ≤ −99 dB，512 帧 / 随机 / 1 帧分块输出逐位相同、FIFO 不欠载、冲激位置 = 报告的延迟；真实引擎（winhost `SR=48000 DUMP=`，
  220 Hz 正弦 + 6505 #2）：谐波电平与 44.1 kHz 相差 ≤ 0.01 dB（旧版 0.85 dB），谐波以外 −59.6 dB（44.1 kHz −60.4 dB，旧版 −36.6 dB）。
  PROFILER 模式的 Send / Return 在 48 kHz 下也经过它（往返多约 4.7 ms）：48 kHz 的 App + `KERNAMP_PROFLOOP=1` 跑完一次 Classic Profiling（进入 Done，收到
  0x11/0x21/0x31）。没接过真实音箱。
- **SPINSKIP 一次快进到外设事件**（2026-11-20）：`renderBlock` 的帧同步空转跳过原来快进 `step-1`，每个外设事件因此要在这个循环里走两次
  （空转指令先在事件前多读一次状态寄存器，什么都不会变，下一次 exec 才跑外设）；P:$893 占全部返回的 35%（每帧约 87 次返回，其中约 30 次在这里）。
  现在快进 `step`：外设先跑，空转指令在事件之后读状态，指令计数和以前相同（那一次读由快进计数）。验证：4 个音色与改前逐位相同；Crunch（14.2.1）
  **不做 SPINSKIP 的解释器** = 新 JIT = 新解释器 = 旧 JIT，8 个 slot 全同；`multi_e2e`、`rack_e2e`（183 项）通过。arm64 7.2 → 7.3–7.9 倍实时。
  JIT 自己的 `skipToFrameSync`（jitops_jmp.cpp）仍是 step-1，没动。SPINSKIP2（8.0.6 用）也没动。
- **输出提前（`KemperCoreConfig::outputLookahead`，2026-11-19，默认 0 = 关，为以后的 "Live 模式" 准备，插件还没用）**：
  输入 → 主输出的固件内部延迟是 193 帧（4.38 ms）。固件的 ESAI 发送中断（P:$38/$39 快速中断，`movep y:(r7)+,x:M_TX2` /
  `movep x:M_RX0,y:(r7)+`）在 Y:$39000 的环上走（m7 = $BFF，每帧 16 字 = 8 个 slot 的 TX / RX 字对，192 帧 = 3 个 64 帧块），
  处理好的块写回原位，一整圈后才播放，写完到播放之间通常还有 116+ 帧。N > 0 时 `renderBlock` 的 outL/outR 在每个 TX 回调里
  直接从环里读 N 帧之后才会播放的 slot2/3：同样的样本，早 N 帧，只读、不改 DSP（Send、slot 捕获、`onTxFrame` 不变）。
  验证（`research/latency_probe`，14.2.1 / 14.2.2 × crunch_cab_on / 6505_2（中途换成另一个音色）× JIT / 解释器 × 宿主块
  16 / 64 / 100 / 512，另加 MK2 机型的音色流和 x86_64 JIT）：N = 64 全部逐位等于关闭时的输出平移 N 帧，延迟 193 → 129。
  更大的 N 在换音色前后会有几帧不对（固件那时写得晚，而且分两次写，提前读到的是一半的值）：MK1 音色流 100 通过、108 失败；
  MK2 音色流（插件默认）88 通过、96 / 100 失败。用 64，不要超过约 80。`lookaheadMismatches()` 统计提前给出、后来播放时不同的帧
  （开机后第一次加载音色开头的几十帧在 −126 dBFS，不算）。PROFILER 模式、Send（slot0，不平移）和更重的音色没测过。
  检查 P:$38/$39 是否为上述两条指令时，代码里写了这两条指令的编码（`0x07df62` / `0x075f68`）。
- **多实例**（2026-11-19）：每个插件实例有自己的引擎，在首次 `ProcessBlock` 时创建（不在构造函数里，避免宿主扫描时出问题）。
  以前同一进程只允许一个引擎（`g_engineOwned` 抢占），原因是"首个音色加载完、JIT 可以跳过帧同步自旋"的标志是全局变量
  `g_esaiFrameSyncJitLoaded`；现在是 `DSP::setFrameSyncSkipAllowed()`（每个 DSP 一份）。剩下的全局变量（`g_noScale`、
  `g_interruptsUseInterpreter`、`g_esaiFrameSyncSpinloopOpt`、`g_esaiSpinloopTfsOnly`、调试钩子）都是研究开关或所有引擎取同一值，
  插件不设置；**新增引擎状态不要再用全局变量**。验证：`multi_e2e <segDir> <unpack> <rigA> <rigB> <input.wav> [秒] [B 延迟 ms]`，
  两个引擎同时跑时各自输出与单独跑**逐位相同**（14.2.2 段文件、6505 #2 + SLO100 实测通过）。注意：把旧的全局标志放回去做反向
  对照，0–1500 ms 的各种错开时间下也没有出现差异，所以旧的单实例限制主要是保守做法；这个测试证明多实例没问题，但没能复现
  旧问题。`research/` 里的私有副本（`KemperCore.with_rxdiag.cpp`）还引用旧的全局变量。每多一个实例就多一个模拟 DSP 的 CPU。
- **线程**：`sendSysEx` 只在音频线程调用；UI → 音频走无锁 SPSC 环（调试面板）。引擎 warm-up 在后台线程。
- 自己驱动 DSP 的程序（不走 `renderBlock`）应使用 `setRxBuffer()`，不要用 `setNextRxSample()`：
  JIT 批量执行一次可能跨越多帧，单值输入会重复读取旧样本（表现为宽带噪声）。
- `KCRegisters`（`KemperCoreC.h`）必须与 `KemperCore::Registers` 字段逐一一致（原始内存拷贝）。
- `core/KemperCore.cpp` 被**三个目标分别编译**：`kempercore`（core）、`kempercore_c`（C ABI）、
  `kempercore_z`（VST）。改构建配置时三处都要考虑。
- C ABI 只按需扩展 `KemperCoreC.*`，不要为此改 `KemperCore.h`。
- 不要手改：`vst/KernAmp/generated/nrpn_table.h`（自动生成）、`engine/dsp56300/source/asmjit/`、
  `vtuneSdk/`（第三方代码）。
- **热路径上不许直接调 `getenv()`**：Windows 的 UCRT `getenv` 每次都加锁并转换编码，很慢。2026-11-19 FL Studio 上 CPU 爆掉，
  就是 JIT 切换寻址模式（`JITMODEWATCH`）、ESAI / 定时器 / HDI08 写寄存器时每次调用 `getenv`：Windows 版 DSP 负载 92%，改成
  `static const bool` 只读一次后 28%（macOS 不明显，因为那里 `getenv` 很快）。新增调试开关一律缓存。测速：`dsp_bench`
  （可交叉编译成 Windows 版，在 CrossOver 的 `wineloader` 下运行）。
- 引擎里有大量 `getenv()` 调试开关（`CORETRACE`、`DMALOG`、`INTWATCH` 等约 38 个），`KemperCore.cpp`
  里还有 `ESAI1TXCAP`、`REALSTATE`。它们是内部调试用，不要在前端代码依赖。
- 代码注释风格：长篇解释"为什么"（含排查经过和日期），改动时保留这些注释的信息量。

## 构建

```bash
# 示例程序（会顺带构建 core 和 dsp56300）
cmake -S examples -B build/examples -DCMAKE_BUILD_TYPE=Release
cmake --build build/examples --target kernamp_render -j

# core 静态库 + C ABI 动态库
cmake -S core -B build/core -DCMAKE_BUILD_TYPE=Release
cmake --build build/core -j

# VST（只在 Windows 上验证过）
./vst/bootstrap.sh
cmake -S vst/KernAmp -B vst/KernAmp/build -G "Visual Studio 18 2026" -A x64 \
  -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded -DCMAKE_SUPPRESS_REGENERATION=ON
cmake --build vst/KernAmp/build --config Release --target KernAmp-vst3
```

- **引擎的 Release 选项不带 fast-math**（2026-12-07）：`engine/dsp56300/source/base.cmake` 原来沿用上游 dsp56300 的 `-Ofast`（macOS，
  = `-O3 -ffast-math`）和 `/fp:fast`（MSVC / clang-cl），和硬性边界 3 矛盾，现在是 `-O3` / 不加 `/fp:fast`（只作用于 `dsp56kEmu` /
  `dsp56kBase` / `asmjit` 所在目录）。引擎的浮点只有 MIPS 统计和只写进日志的时钟值。验证（macOS，arm64 和 x86_64（Rosetta）各一套
  改前 / 改后构建）：`dsp_bench` 4 个音色（6505 #2、init、ENGL Morse Lead、SLO100 Rock，14.2.2，JIT，主输出 10 s）和 `profiling_probe`
  `RAWALL=1 NOISEDB=-20`（14.2.1，crunch_cab_on / 6505_2，解释器和 JIT，8 个 TX slot 2 s）共 16 组输出**逐字节相同**，DSP→ARM 消息
  日志也相同；机器码只有少数函数里的整数指令选择不同（x86_64 2 个函数，arm64 14 个）。Windows 的 `/fp:fast` 只做了 CI 编译和单元
  测试，没有逐位对比。注意：`dsp_bench` 打印的 frames / rig loaded at 每次运行都会变（预热线程的时序），不能用来对比两个构建。
  **CI 检查**：`.github/scripts/check-no-fast-math.sh <构建目录>` 在 configure 之后、编译之前读生成的工程文件（Ninja / Makefile / Xcode /
  VS），发现 fast-math 选项就失败；两个平台的 CI 都跑。Xcode 生成器会把 `-Ofast` 改写成 `GCC_OPTIMIZATION_LEVEL = fast`（工程里不再有
  `-Ofast` 字样），VS 把 `/fp:fast` 写成 `<FloatingPointModel>Fast`，脚本都认。和上游同步引擎时如果把这些选项带回来，CI 会挡住。
  VST3 SDK 的 `SMTG_PlatformToolset.cmake` 也会加 `-ffast-math` / `/fp:fast`，但只在 SDK 自己的 CMake 里用，插件的构建不调用它。
- 构建目录用 `build/` 或 `cmake-build-*`（已 gitignore）。
- macOS 上没有 `nproc`：用 `-j$(sysctl -n hw.ncpu)` 或直接 `-j`。
- Windows 并行构建需 `-DCMAKE_SUPPRESS_REGENERATION=ON`，否则 MSBuild 重生成规则会竞争报 `MSB4018/MSB8066`。
- **macOS**（2026-11-18，Apple clang 21）：arm64 上 `core`（`kempercore` + `kempercore_c.dylib`）、
  `kernamp_render`、`dsp56kTestRunner` 均可编译，单元测试全部通过；x86_64（交叉编译 + Rosetta）验证了
  `kempercore_c` 和 `dsp56kTestRunner`，测试全部通过。用真实固件端到端渲染已在 arm64 上跑通（Release 版
  AMP 阶段约 4.6 倍实时）。2026-11-18 引擎同步到上游之后：JIT（`jitAfterFrame = 8000`）和解释器在 Crunch
  音色（箱体开 / 关）上的原始输出**逐位相同**；Pea V 6505 #2 电平一致但不逐位相同（残差约 −43 dB，原因未查）。
  x86_64 的 JIT 未在端到端上重新对比。macOS 和 Windows 上的 VST 都没有用同步后的引擎构建过。
- **macOS 专有的坑**：`MmuArray` 在 macOS 上走 fallback（一个按需扩容的 vector，初始为 NULL），只有收到
  "P 内存被写"的通知才会扩容。`Memory::set()` 不发通知，所以凡是绕过 DSP 直接写 P 内存的代码（段文件预加载、
  诊断工具往 P 写桩代码等），写完都要调用 `dsp.clearOpcodeCache(maxAddr)`，否则 JIT 入口表是空指针，第一个
  中断就崩溃。`KemperCore::boot()` / `bootFromBuffers()` 已处理。
- **JIT 有两套后端**：`dsp56kEmu/jitops_*_x64.cpp` 和 `jitops_*_aarch64.cpp`，通用文件里的架构差异用
  `#ifdef HAVE_ARM64` 区分。
  - 改通用 JIT 文件（如 `jitops_alu.cpp`）时，只能用 `JitEmitter` 的跨平台封装（`test_()`、`jz/jnz`、
    `shr/and_` 等），不要直接调用 x86 专用指令（`test`、`je`、`cmovns`、`bt`……）。
  - AArch64 的逻辑立即数有编码限制（例如 `0x103` 无法编码），`sr_getBitValue()` 的目标寄存器必须是完整的
    64 位宽度（不要传 `r32(...)`）。
  - **修改 JIT 语义时，x64 和 aarch64 两边都要改**。
  - 引擎已和上游 dsp56300（8b731966）三方合并，累加器是**左对齐**的（56 位值放在 64 位的 bit 63..8，
    `g_aluShift` / `g_aluBitOffset` = 8）。按右对齐写的位位置（例如 bit 55 当符号位、`0x00ffffffffffff` 掩码）
    在这里是错的，必须加上偏移。
- `vtuneSdk` 只在 Windows 和非 Apple 的 Unix 上构建，因此各 CMake 用 `$<TARGET_NAME_IF_EXISTS:vtuneSdk>`
  链接它，不要改回无条件链接。

## 前面板（vst/KernAmp/panel/，2026-11-18）

- 插件界面是按 Rack 前面板布局自绘的矢量面板（`RackPanel`）。显示屏（416×96）和 LED 的内容来自 `PanelModel`，模型读取
  `FirmwareUi`：用户用 `kaos_unpack.py` 从**自己的**更新包解出的 `X/` 资源（ProfilerViews.xml 页面、ProfMIDI.xml 参数编号、
  Stomps.xml / Stack.xml（CBOR）效果器类型 / 颜色 / 别名、ProfilerDeviceTexts.xml）。配置里的 `fwDir` 指向解包目录。
  仓库里不放页面内容、颜色、字符串；只有少量查找键（参数路径、view id，和 `nrpn_table.h` 同类）。
- 插件可以直接加载 `.kipr` / `.krig`：`panel/Kipr.cpp` 是 `tools/kipr2stream.py` 的 C++ 移植，输出必须逐字节相同，改动其中一个时
  另一个也要改，并用 `panel_probe <unpack-dir> <rig.kipr> --stream out` 和 Python 的输出 `cmp`。
- 线程：面板只在 UI 线程运行；写入通过 SPSC 环交给音频线程（主机参数镜像的 NRPN 走主机参数）。`ReleaseEngine` 先清 `mReady`、
  让 `WarmCore` 中止、等 `ProcessBlock` 计数归零再销毁引擎；`RequestRewarm` 期间不允许新的 claim。
- 按键背光（`RackHost::ButtonLight`，规则在 `RackEngine::ButtonLight`）：真机上当前状态下能用的键才亮。模块键 / RIG 键总亮；
  软键有标签才亮；EXIT 在编辑页亮；ON/OFF 在打开的模块有开关参数时亮（空效果槽不亮）；PAGE 键按页码亮；还没接功能的键
  （SYSTEM、STORE、UNDO……）不亮。TAP 按音色速度（`Patch/Tempo`，NRPN 512，单位 1/64 bpm）每拍闪一次，敲击 TAP（2026-11-21 起由 DSP 测量，见上文"TAP / Beat Scanner"）按最近几次
  间隔设置速度。`rack_e2e` 有对应检查。
  **宿主速度同步**（2026-11-19，主机参数 `Tempo Sync`，默认开）：宿主给出速度时，`Patch/Tempo` 跟随宿主（像真机跟随 MIDI clock）：
  音频线程在 `DrainWrites` 之后直接发送（`RackEngine::SendHostTempo`，每个新引擎在音色加载后再发一次，离线渲染也有效），
  UI 的 `FollowHostTempo` 把模型同步过来、把手动改的速度改回去（`SetGlobal`：不算音色修改、不进 UNDO）。此时 TAP 只移动拍点，
  走带时 TAP 灯按宿主拍点（PPQ）闪。独立 APP 没有宿主，不跟随。还没验证 DSP 里速度同步的效果器（延迟 ToTempo）听感上确实跟着变。面板几何按 Rack 正面照片量出（1400×392 设计坐标），改了按键位置要同步
  `tests/uitest/panel_walkthrough.txt` 里的坐标。
- 音色页顶部两个软键标签是音色浏览器的筛选和排序（`RackEngine::BrowseList`）：标签取自 `Repository.xml` 的 `FilterList` /
  `SortList`（`FirmwareUi::listEntries`，按文件里的顺序）。排序代码成对出现：代码 / 2 = 名称、作者、日期、箱头 / 箱体、增益，
  偶数为降序。筛选里 My Rigs（需要机主名）和 Last Imported（需要导入记录）跳过。RIG 方向键和 BROWSE 按这个列表走。
  标签和效果链缩写用 m5x7 窄字体（CC0，`resources/fonts/m5x7*`），放不下时把空格压到 2 像素。
- 音色文件操作（`RackEngine`）：`WriteKipr` 只改参数值和字符串标签，其余字节原样保留（`panel_probe --roundtrip` 校验）。
  STORE 键：Replace（旧文件移到 `<音色目录>/Trash`）或 Store New Rig；音色页软键 3 Delete（先确认，移到 Trash）、软键 4
  Store Snapshot（`<音色目录>/Snapshots`）。按键 / 对话框文字从 profiler.bin 按 14.2.1 偏移读取（`ArmDisplay::UiText`）。
  UNDO / REDO 记录面板上的参数改动（同一参数 1.5 s 内的连续改动算一步）。`rack_e2e` 在临时目录里测这些操作，不碰原文件。
- **Rig Manager 资源库视图**（2026-12-11，所有者要求"像 Rig Manager 那样点文件夹切换"；只做了无界面部分的测试，界面本身没有构建）：左侧是资源库树
  （`panel/RigLibrary`：位置 = 导入 kaos.bin 导出的 `<fwDir>/Rigs`（"Factory Rigs"）+ 用户用 "Add Folder..." 加的文件夹，存进 config.json 的
  `rigLocations`，用 '|' 连接；右键已加的位置 = 从列表移除，不删磁盘上的任何东西；下面是子文件夹，跳过隐藏、Trash、Snapshots、Performances、Segments），
  点一个文件夹右边就显示它的音色。`RackEngine::SetBrowseFolder` 让"显示哪个文件夹"和"当前音色在哪个文件夹"分开：以前浏览器总是当前音色所在的文件夹，
  从别处加载一个音色就回不到出厂音色了。验证：`rig_library_test`（不需要固件）；`RigManagerView` 当时在 Linux 上无法编译（没有 iPlug2），
  要在 Mac 上构建并走一遍界面测试（`rigmgr`）。STORE / 快照 / MIDI 程序变更 / Import Folder 的目标文件夹现在是树里选的文件夹（`browseFolder()`），没有单独验证。
- **库视图里的收藏、文件管理、信息编辑、只换 Amp / 只换箱体**（2026-12-11，所有者要求；后端有测试，`RigManagerView` 的界面部分只在 Linux 上用 iPlug2 头文件做过语法检查，**没有在 Mac 上构建、没走过界面测试**；2026-12-28 在 Mac 上补了一部分，见本节末尾）：
  - **收藏**：`Patch/Tag/Favourite` **不是开关**，出厂 363 个音色里 176 个存的是机主姓名（固件 Shared.xml 注释："MyRig handling: Patch/Tag/Favourite set to owner name"），以前把任何非空值当收藏是错的。现在文件里只有文字正好是 "1" 才算收藏，原文放在 `RigInfo::owner`；KernAmp 自己的收藏列表存进 `config.json` 的 `favouriteRigs`（'|' 连接的完整路径），`RackEngine::ToggleFavourite / IsFavourite`，列表第一列是星，筛选 Favourites 用它。
  - **文件管理**（`RackEngine`：`RenameRigFile`、`EditRigFileInfo`（名称 / 作者 / 注释，字符串 id 1 / 2 / 4，文件里没有该字符串时拒绝而不新增）、`CopyRigFile`（复制 / 移动 / 同文件夹复制 = 重名自动编号）、`TrashRigFile`、`NewRigFolder`）：改动前的旧文件进 `<文件夹>/Trash`，从不直接删。出厂文件夹（`<fwDir>/Rigs`）里拖出去一律是复制。视图里：右键音色 = 菜单（Use as Amp / Cabinet、Edit Info、Rename、收藏、Duplicate、Copy / Move to Folder、Move to Trash），Cmd / Ctrl 点击加减选，Shift 点击选范围，拖到左侧文件夹 = 移动（Alt = 复制），Delete 键 = 进 Trash，右键文件夹 = New Folder / 从资源库移除（只移出列表，不删文件）。
  - **Amp / 箱体分开**（`Kipr.cpp` 的 `ComposeRig`，`RackEngine::UseRigPart`）：amp 部分 = 字符串 0x10–0x1B、blob 0x10/0x11/0x21、参数 1280 + 17664–17673、func-6 单元 1280；箱体部分 = 字符串 0x20–0x2E、blob 0x20/0x31/0x41、参数 1536 + 17920–17929、func-6 单元 1536（依据 ProfMIDI.xml）。音色里其余部分（Tonestack 1408、输入 1152、效果、名称）不动。组合是按事件键**就地替换**，不改顺序，结果作为不存盘的预览音色加载（`preview:<n>`，换音色无缝），所以只有 Store New Rig；面板上还没存的改动不会带进组合。验证：`kipr_compose_test`（合成音色 + 用 `<音色目录>` 参数跑 363 个出厂音色：363 个"自己换自己"逐字节相同，363 个交叉组合的 amp / 箱体 / 其余各块都对）；`kernamp_render` 渲染：干净音色换成 6505 #2 的 amp 后电平 −20.3 dBFS、质心 1793 → 2374 Hz，只换箱体 −18.4 dBFS / 703 Hz（只是确认声音确实变了，没有和真机 A/B）。`rig_files_test`（不需要固件）测收藏 / 编辑 / 重命名 / 复制移动 / Trash / 新建文件夹。
  - **列选择、IR 文件夹与 IR 箱体、Finder 拖放**（2026-12-11，所有者要求；**只在 Linux 上测过无界面部分，iPlug2 / KernAmp.cpp 没在 Mac 上构建过，界面没点过**）：
    - 列：右键列标题 = 列菜单（`RigManagerView` 的 `kCols`：前 5 个是原有的，其余是 Rig Manager 列菜单里文件真的存了的：Amp Manufacturer / Model / Model Year / Location、Channel、Pickup、Artist、Cab Manufacturer / Model / Location、Speaker Manufacturer / Model、Configuration、Mic Model / Mic Position、Comment；Name 不能隐藏）。额外列的排序键 = 10 + 文件字符串 id（`RigInfo::str`，`SetRigSort` 放宽到 ≤ 140）。显示的列存进 `config.json` 的 `libraryColumns`（排序键用 ',' 连接，空 = 默认 5 列）。Quality / Liquid Amp Model / My Rating 不在文件里，Instrument 是数字（Patch/Category1），都没做。
    - IR 文件夹：左侧树在音色位置下面有 "IMPULSE RESPONSES" 小节（`LibraryNode::ir`，路径为空的一行是标题），"Add IR Folder..." 加文件夹（`config.json` 的 `irLocations`），保留文件夹结构，只列 .wav（`ListIrFiles`）；IR 列表列：名称 / 长度 / 采样率 / 声道（`ReadWavInfo` 只读头）。点击或 ↑↓ 载入，拖到 CABINET 块也行；"Kemper Cabinet" 按钮回到 Kemper 箱体。
    - IR 箱体（`IrConvolver.{h,cpp}`，纯 std）：零延迟分块 FFT 卷积（块 128：第一块直接做，其余块在频域用 overlap-save，半谱），放在主输出、DSP 之后、`AccumulateOutput` 之前（三条路径：44.1 kHz 快速路径、重采样路径、线性回退），PROFILER 模式不处理（右输出是 Send）。IR 载入时重采样到宿主采样率（`Resampler`，去掉群延迟）、截到 1 s（最后 20 ms 余弦淡出）、按白噪声功率增益归一到 1（所以 IR 之间电平大致相当，和 Kemper 箱体之间不对齐）；单声道 IR 两个声道共用，立体声 IR 左 / 右分开。载入时 Kemper 箱体（NRPN 1538）关掉并记下原值，清除时恢复；换音色后（同一 IR）箱体若又开了会再关一次（`EnforceIrCabinet`，只在音色路径变化时）；在库里选"Use as Cabinet"会先清掉 IR。UI 线程建好滤波器经原子指针交给音频线程（`mIrPending` / `mIrRetired`，旧的在 UI 线程释放，音频线程不分配、不释放）；宿主采样率变化时在 `OnIdle` 里重建。工程状态版本 5（参数后面追加 IR 路径；新实例取 `config.json` 的 `irSelected`，工程状态里的覆盖它）。换 IR 的瞬间没有交叉淡化（会有一个小爆音，推测，没听过）。
    - 验证：`ir_convolver_test`（不需要固件）：与直接卷积对比（长度 1…5000 抽头 × 块 1…4096，最大差 < 1e-9）、零延迟（delta IR 恒等、延迟 delta 恰好延迟）、立体声 / 单声道 / Reset / 就地处理、8 种 WAV 格式（8/16/24/32 位整数、32/64 位浮点、扩展头）、IR 载入的电平 / 淡出 / 48 → 44.1 kHz 重采样（delta 落在 100 ms 处 ±1 个样本）、静音 IR 被拒绝；1 s 立体声 IR 占 Linux aarch64 单核约 8 %。`rig_library_test` 加了 IR 文件夹扫描。**没做**：Mac / Windows 构建、界面点击走查（`rigmgr`）、拖放（Finder 拖入的 `OnDrop` 没有坐标，落到当前显示的文件夹）、真实宿主里听 IR、与 Kemper 箱体或真机的 A/B。
  - **2026-12-28 在 Mac 上第一次点过**（独立 App，合并后的代码）：树里切换文件夹、点一下加载音色、星标写进 `favouriteRigs`、排序、打开 IR 文件夹、加载两个 IR、
    换另一个 IR、"Kemper Cabinet" 恢复（恢复后电平和原来只差 0.04 dB）。**两个自己生成的 IR 比 Kemper 箱体响 5.8 / 11.5 dB**（不是真实箱体 IR，只说明电平没有对齐）。
    **星标、排序箭头、子文件夹箭头以前在所有平台上都看不见**：代码画的是 ★ ▲ ▼ ▸ 字符，而界面字体 Roboto 没有它们；现在是图形（`panel/ListMarks.h`）。
    界面文字里用 Roboto 之外的符号之前，先查字体里有没有。没点过：右键菜单、拖放、列菜单、改名 / 移动 / 删除（只有 `rig_files_test`）、Windows、真实宿主。
  - **Kemper 箱体 profile 不能从 IR 生成**（blob 0x31 是 profiler 自己的 profile 数据，不是 FIR），所以 IR 是单独的卷积级。
- Rig Manager（`panel/RigManagerView`，底栏按钮打开，盖在面板上）：列出音色目录（与 `BrowseList` 同一筛选 / 排序），可搜索，
  点一行加载，上下键切换，Esc 关闭。UI 测试脚本支持 `rigmgr` / `key up|down|esc`。
- 其余按键：TYPE 按固件 `ClassicTypes`（96 种）切换效果，新效果用固件声明的参数默认值；COPY / PASTE 以模块的 ProfMIDI unit 为单位
  （音色页 = 整个音色），粘贴是一步 UNDO；LOCK 记下打开模块的参数，换音色后重新写入；STOMPS / STACK / EFFECTS 切换
  `Effects/StompEffects/Mute` / `Stack/Mute` / `Effects/Mute`（576–578）。**这三个 "Mute" 参数 1 = 区段生效、0 = 旁路**（所有音色文件
  都是 1；Stack/Mute = 0 时输出低约 25 dB）。SYSTEM / QUICK 的页面定义（ProfilerGUI*.xml）不在更新包里，暂不亮。
- 模式旋钮：TUNER 发 `Global/Tuner/TunerSelected` = 1（16080），DSP 按 TunerMute（启动流里是 1）自己静音（实测 −69 dB）；LCD 上的音高
  是插件自己对输入做的 YIN 检测（DSP 的调音结果走 SHI 发给 ARM，KemperCore 目前不收 DSP→ARM 的数据）。OFF：LCD 熄灭、插件输出静音。
  PROFILER 见下一条。
- 机型：音色流的第一条消息是 `Global/DSPHardwareModel`（NRPN 16135），MK1 Head/Rack = 2，MK2 = 4（MK2 Head/Rack 也跑 CPUV2 程序，DSP
  程序两代相同）。插件默认 MK2（配置 `model`，DSP Info 页可切换，会重新预热）；`kipr2stream.py --model` 默认 MK1，保持旧基准。
  14.2.2 上实测：Profiling 2.0 音色 100 Hz 以下 +3.7 dB、100–250 Hz +1.2 dB（高分辨率箱体响应），出厂音色基本不变。
- **PROFILER 模式（Classic Profiling，2026-11-19）**：测量和计算全在固件的 DSP 程序里，插件只做 ARM 那部分（`RackEngine`
  的 Profiling 状态机）：进入模式发 ProfilerArmed、Start / Abort（StopStart）、Refine / Finish（PostProfiling）、Distorted / Clean、
  监听 Kemper / 参考音箱；收 DSP 回报的状态码（文案取固件 Profiling.xml 的 profilinglist）、Return Level、新 profile 的音箱参数
  （记为音色修改）和 4 个 524 字节 blob（0x11/0x21/0x31/0x41，和音色文件里的格式相同）。STORE 把 blob 写进 .kipr（`WriteKipr` 的
  `blobs` 参数，只替换文件里已有的 blob 事件）。软旋钮 1 = Return Level。
  - 引擎接口：`KemperCore::setProfilingIo(ret, send)`：Return → RX slot2，TX slot0（Direct Out / Send）→ send；
    `readDspToArm()`：读固件的 SHI 发送环（DSP→ARM），`RackEngine::AfterRender` 在音频线程搬进 SPSC 环，`Idle` 里解帧。
  - 插件 I/O 保持立体声：PROFILER 模式下**右输入 = Return，右输出 = Send**（Send 不乘输出增益），左输出 = 主输出（监听）。
    没有加额外总线，免得改变已有工程的总线布局。
  - 验证：`profile_e2e <segDir> <unpack> <rig.kipr>`：Send 经"假音箱"（直通 / 5 kHz 一阶低通）回到 Return，各做一次 Profiling
    （约 43 s 音频，arm64 约 8.5 s），状态码 7、4 个 blob、存成新音色再加载，两个 profile 的频响差：5 kHz −2.6 dB、10 kHz −5.9 dB
    （理论 −3.0 / −7.0），2.5 kHz 以下 ±0.5 dB。**没有接过真实音箱**：真机 Send / Return 的模拟电平、HAL 增益请求（16324 等，
    目前只记录不执行）、Refine 的实际效果都没验证。Return 不能削波（固件报码 3）。
  - Profiling 2.0（MK2 native mode）不提供（2026-12-07 查明原因）：它不在设备里算。Rig Manager 在电脑上经 MK2 的 USB 音频
    （"Native Audio Mode"）放测试信号、录 Return、计算 profile，再把结果（Rev4 blob 和参数）发给设备；USB 编辑器断开时 ARM 中止它。
    DSP 收到 16079 = 1 + Start 后不启动自己的测量状态机（P:$51DDC，X:$4F1E7 保持空闲），只把输出级改成干净的 ×2 透传（X:$7EC，
    P:$18B8），Send（TX slot0）的源换掉：实测 ESAI0 所有输入 slot 都给噪声时 Send 为 −300 dB。所以模拟器里它静音是正确的，缺的是
    电脑端那一半。私有研究记录在 `research/profiling_mode.md` §6.1。
- **SYSTEM / QUICK 键**（2026-11-19）：设备上这两个页面编在 ARM 程序里（ProfilerGUI*.xml 不在更新包），所以由 `FirmwareUi::addPanelViews`
  用固件已有的参数拼出两个页面（标签是我们写的，范围 / 显示规则 / 值列表仍取固件，只列出当前 ProfMIDI 里有的参数）：
  SYSTEM = 影响声音的全局设置（Master Tune、Space、Pure Cabinet、各输出音量、Tuner Mute……，3 页），QUICK = 跨模块的常用音色参数
  （Rig Volume、Definition、Clarity、Power Sagging、Pick……，3 页）。按键时 LCD 反馈：STOMPS / STACK / EFFECTS 显示 On / Bypassed，
  UNDO / REDO 显示改回的参数和数值，ON/OFF 显示模块开关，TAP 显示速度。值太宽放不下时用单倍字号。
- **音色文件里的 func 8 参数块**（2026-11-19 修复）：带 Morph 的音色会把 DLY / REV（7680 / 7808）存成 func 8：和 func 2 一样的
  参数块，但带 220 个值（前 110 个是参数，后 110 个是 Morph 目标值）。以前 `Kipr.cpp` 和 `tools/kipr*.py` 只认 func 2，这种音色
  加载后整个延迟 / 混响槽丢失（类型为空）。现在取前一半；`WriteKipr` 只改前一半，Morph 部分原样保留。PROFILING 2-0 Pack 里
  D'Lux 65 两个音色是这种格式，修复后尾音比 EFFECTS 旁路时高 20 dB。仍未发送：640–680 的 fixed effects 块（Python 版同样不发，
  研究记录里追加它们输出变化 ≤ 0.2 dB）、func 6 事件（含义未知）。
- **速度上限**：Patch/Tempo 是一个 14 位值，单位 1/64 BPM，固件范围 1280–16383 = 20–256 BPM。宿主速度 > 256 时只能夹到 256。
- **VST3 里的界面缩放**：`PLUG_HOST_RESIZE 1`，`OnParentWindowResize` 把宿主给的窗口尺寸换算成固定布局的缩放比例，
  `ConstrainEditorResize` 保持 1400:440。以前是 0，iPlug2 的 `onSize` 返回 kResultFalse，宿主把窗口改回去，Size 菜单只在 App 里有效。
  用 VST3 SDK 的 editorhost（`cmake --build <vst3sdk 构建目录> --target editorhost`）验证过。
- **Rig Manager 网络设备**（2026-11-19，`vst/KernAmp/net/`，协议见 `research/rm_net/PROTOCOL.md`）：插件应答 RM 的 UDP 5727 发现
  （子网广播、每秒重发一次，只在 RM 的 POLL 到达的那个网卡上应答），TCP 5727 GateKeeper + protocol3（CBOR：tag 1 参数、tag 2
  设备管理、tag 3 音色管理）。身份随 MK1 / MK2 设置：MK1 = TYPE 1 / KRDiUWFA8jz，MK2 = TYPE 6 / RPDiUWFA8jz。音色列表 = 音色文件夹，
  元素数据 = .kipr 的 KTrk 主体，哈希 = 该主体的 SHA-1（每个 32 位字按小端打印、大写）。**默认关闭**（2026-11-19，所有者要求）：底栏 "RM Link" 按钮按实例手动打开，不存进工程；每个进程只有一个设备，在另一个实例里打开
会把它从原来的实例接管过来（原实例自动变成 Off）。原因：插件会多开；而且 RM 每连上一次设备就在侧栏 "Autobackup" 里写一份备份
（`~/Library/Application Support/Kemper Amps/RigManager/Backups/<序列号> - <时间>R2.db`，这是 RM 自己的行为，推测对真机也一样）。
  **发现应答和真机一致**（2026-12-28）：平板版 RM 列出了 KernAmp，但 Connect 是灰的，也从不发起 TCP 连接。对照 14.2.2 ARM 程序的
  `broadcastAnnounce`（0xA077F6C8），以前的应答缺 `MGR2`（X/Versions.xml 的 "iOS Compatibility GUID"）、`APPR=PROFILINGAMP`、`SYNL=1`，
  `SWVS` 发的是整个版本号（真机只发构建号，例如 `68644`），还多一个真机没有的 `SWVR`。现在标签、取值、顺序都和真机相同（FSET / LICN 不发：
  真机也只在有的时候发）。改后所有者的平板连上并同步完 362 个音色（哪一项让按钮变灰没有单独确认；改后的应答没有再和桌面 RM 跑过）。
  **平板版 RM 和桌面版的两处不同**（2026-12-28，手机上抓包）：
  （1）上一个 / 下一个音色按钮发 `[1, 49, 0]` / `[1, 48, 0]`，即 CC 49 / 48：tag 1 里小于 128 的号是 MIDI CC（ProfMIDI 没有这么小的参数号），
  `RmLink` 现在交给 `KernAmp::HandleMidiCC`（以前当成未知参数丢掉，按了没反应）；CC 选了新音色后，后面的消息等它加载完再处理。
  （2）连接期间每 0.5 s 发一个单独的 `c0`（心跳）：以前被当成 tag 0 的开头，紧跟着的消息被丢掉，空闲 16 s 后嵌套超过解码深度、**我们主动断开**；
  现在在 `RmSession::OnBytes` 里跳过。验证：`rm_net_test`（1000 个心跳、分两段到达的 CC）；Mac 上的 App + 模拟平板的脚本（同步、下一个 / 上一个、
  同一时刻连按 3 次、心跳后再按、CC 31 调音器开关），每次都换到浏览顺序里正确的音色并报给对方。所有者在平板上试过（会话 6 分多钟没断）：换音色（按钮和直接点列表）、Gain、噪声门、EQ、Pure Cabinet、
  模块 A 的开关和音量、主 / 监听音量、Morph 滑杆。Morph 滑杆发 `[1, 11, 0..16383]`（14 位），所以踏板和旋钮类 CC 在 `RmLink` 里按 14 位换算，开关类按原值。
  平板还发过一次 `[1, 32512, 8]`（Actions/Execute 8），含义没查到，只记日志。平板上的存储 / 改名 / 删除、演出没有试过：那次会话后音色目录没有改动。
  桌面 RM 4.3.13 默认忽略网络设备（macOS / Windows 版都是），所以这个功能对普通用户不可用，是实验性的；仓库不提供修改 RM 的方法
  （硬性边界第 2 条）。已在真实 RM 上验证：发现、握手、初次同步、音色列表、插件端换音色上报、文件夹增删同步。只用模拟客户端验证：RM 加载 / 存储 /
  删除音色、RM 编辑器改参数。
  **RM 预览不在设备上的音色**（2026-11-20，所有者报告"Rig Exchange 的音色点了没反应"）：双击 Rig Exchange / 本地库的音色时，真实 RM 发的是
  **tag 2 的 loadPatch** `[1, "rig", 音色 KTrk 字节]`（≤ 8 KB；更大的分块：`[1, "rig"]`、`[1, 字节]`…、`[true]`，每条回 `[0x70, true]`），以前回"不支持"丢掉
  （二进制里还有 tag 3 的 `[8, 1, 字节, 名称]`，走同一路径）。
  现在 `RackEngine::PreviewRig` 把它当成不存盘的音色播放（路径 `preview:<n>`，和 `perf:` 一样不是文件：浏览器保持原文件夹、不写配置和工程；
  照常走无缝换音色），STORE 只有 Store New Rig（存进当前音色文件夹）；对话框里没有标签的软键不再关掉对话框。`rack_e2e` / `rm_net_test`
  有检查；**真实 RM 4.3.13 上验证过**：双击两个 Rig Exchange 音色（3793 / 3897 字节），插件 LCD 显示该音色、引擎保持 ready，RM 给它
  打上耳机图标、编辑器显示它的数值、出现 "Store Rig in Profiler"。分块形式只在 rm_net_test 里测过；RM 的 "Store Rig in Profiler" 没点过（会写进音色文件夹）。
  **设备管理 tag 2**（2026-11-19，PROTOCOL.md 4.4，从二进制读出、未和真实 RM 跑过）：RM 的 "Backup PROFILER" 完全在 RM 端用同步
  缓存生成，不走设备，所以只要同步完整（音色、演出、MIDI 分配、命名轨道）。**固件更新一律拒绝**：`[2]` 立即回 `[0x70, false]`，
  不接收也不保存任何固件字节；没有先被接受的恢复起始消息时，数据块一律拒绝并复位。"恢复备份"（`[2, "Backup.<扩展名>"]`）接受，
  只写到**新文件夹** `<音色文件夹>/Restored Backup <日期时间>/`（原文件 + 音色 .kipr + 演出覆盖层 + MIDI 分配），从不覆盖已有文件；
  既不是 SQLite 也不是 tar 的内容（例如固件）拒绝且不写任何文件。每条排队的消息只回一个 `[0x70, bool]`。恢复在网络线程上执行，
  不持后端的锁（UI 线程的 `RmLink::Idle` 不会等它）。
  **MIDI 分配**（2026-11-19，PROTOCOL.md 4.3）：RM 只读（`[0x42, 128 个 u]`，只用于它的备份，没有写入命令）。设备端存在音色文件夹的
  `MIDI Assignments.txt`（`<程序号 1..128> TAB <音色文件名>`，`panel/MidiAssign`）。插件现在收 MIDI（`PLUG_DOES_MIDI_IN 1`，VST3 多了
  一条事件输入总线）：Program Change 在音频线程只记下号码，UI 线程（`OnIdle`）经 `RackEngine::SelectRig` 换音色；没有这个文件时，
  程序号 n 选浏览顺序里第 n+1 个音色（不报给 RM）；有文件时只响应列出的程序号。PERFORM 模式下不响应。界面测试命令 `pc n`。
  **音色字符串**（2026-11-19）：RM 编辑器改名称 / 作者 / 注释等（tag 1 `[4, id, 文本]`）记为当前音色的修改
  （`RackEngine::SetRigString`），下次 STORE / 快照经 `WriteKipr` 写进 .kipr（只替换文件里已有的字符串，非 7 位字符变 '?'），
  换音色时丢弃。RM 列表里改名推断走 `[4, 1, id, 音色]` 替换：文件内容更新、**文件名不变**（id 由文件名而来），旧版进 Trash。
  **演出**（2026-11-19，格式从 RM 二进制读出，PROTOCOL.md 4.2；同步已和真实 RM 4.3.13 跑过：`rm_server` MK2 + 出厂演出库，RM 日志 25 / 23 / 24 = 125 / 125 / 625 项后 Sync completed，同步库里 7 个示例演出 + 118 个未命名的默认演出、35 个有音色的槽、顺序 6 5 3 4 1，与 factory.db 一致；RM 端存储 / 选槽仍只用模拟客户端测过）：RM 固定 125 个演出，演出 id 就是 1..125，
  槽的 track id = (演出 id − 1) × 5 + 槽号 + 1（和 F/factory.db 相同）。设备端的演出库 = `panel/PerfBank`：factory.db（只读）
  加上音色文件夹里的覆盖层 `Performances/<id>.kipf`（RM 存的整个演出）和 `Performances/order.txt`（顺序）；面板的 PERFORM 模式读
  同一个库，编号和 RM 一致。空演出 / 空槽报 RM 的特殊哈希 `9D3CA95B…`。列表 25 必须是 1..125 的排列（短整数），否则 RM 丢演出。
  RM 不会删除演出（delPreset 不认 23/24/25），清空的槽也不发送。**设备端改动报给 RM**（2026-11-19，已从二进制确认格式、还没和真实 RM 跑过）：后端记下 RM 拿到的每个演出 / 槽的哈希（RM 自己存的
不回送），盘上变了就发 `[0x60, 23, id, 哈希]` / `[0x60, 25, 槽 track id, 哈希]`，清空的槽用空哈希（RM 随后要 `[13, id]`，回空字节）；
顺序没有通知消息，下次连接才同步。**面板 STORE 演出槽**：PERFORM 模式下 STORE 把当前槽（含面板改动和 RM 改的字符串）写回演出覆盖层，
旧的 .kipf 进 `Trash/`；.kipf 文件里的演出不写。RM 存演出 / 改顺序后，面板立刻刷新；当前槽跟着它的演出走（按 bankId），槽里的音色变了且
没有未存改动就重新加载（`RackEngine::PerformancesChanged`）。**RM 的演出命令**（tag 1）：32512 = 21/22/20 切 Browse/Perform/Profiling；
100701 / 100702 选演出位置 / 槽；100750 / 100751 + 32512 = 11 把当前音色存进指定演出槽（`StoreRigToSlot`）；14（移动）、10 只记录。
"位置从 0 数"是推断，全部写进 RMLOG。**RM 编辑器启动和编辑缓冲**（2026-11-19，真实 RM 截图验证）：RM 同步结束（最后一个列表请求 `[1, 24]` 之后安静 1 s，
`RmSession::InitialSyncDone`）后才报告当前状态：先 `[0x62, 23, 上次演出*5+槽]`（Browse 模式也发，RM 的编辑器要知道一个演出槽才启动），
再 `[0x62, 1, 音色 id]` 和模式（SysEx）。RM 随后写 `RigEditor/Enable`（102528）= 1，插件把当前音色的全部参数按 `[2, 起始号, 值...]`
批量发过去，换音色后再发；以前 RM 编辑器要转一下模式旋钮才启动，效果器槽全显示 empty。模式变化必须用 SysEx（function 01）报告，
`[1, 16381, v]` RM 的主程序不认（但连接库的编辑缓存只认 `[1, ...]`，所以两种都发）。PERFORM 模式下（真实 RM 截图验证）：
`[1, 100702, 槽]`、`[1, 16000, 1]`、参数、`[1, 16000, 0]`，然后才发 `[0x62, 23, ...]`（前后用 100701 = 另一个有效位置（127 不行，位置 1 不补全）/ 当前位置让 RM 从自己的库里
补全另外 4 个槽），见 PROTOCOL.md。PROFILER 模式：RM 的 Profiling 助手写的 16067 / 16068 走插件自己的 Profiling 流程
（`RackEngine::ProfilingFromRemote`），设置项直接设；Profiling 2.0 拒绝。测量成功后（以及每次 Refine 结束后）把 4 个 profile blob 以 `[5, 0x11/0x21/0x31/0x41, 数据]` 发给 RM：
RM 收到 4 个 blob 才算 Profiling 成功（只看状态码 7 不够）。2026-11-19 用模拟点击在真实 RM 里点 Start Profiling → OK → Refine Profile →
Finish 全部走通（插件内部 Send→Return 回路）。RM 编辑器里改参数（拖 Bass）、双击加载音色也在真实 RM 上验证过；RM 自己加载的音色
同样要插件推参数（不推则编辑器显示 "Amplifier off"）。**16381 只认 0 = Browse / 1 = Perform**（以前发 2 / 3，RM 一直忽略）。PerfBank 的写入在进程内加锁、
写前重读该演出文件，UI 线程和网络线程各自的 PerfBank 不会互相覆盖。RM 选演出槽 `[8, 23, id, 文本, 槽]` → 加载 `perf:<位置>/<槽>`，
  回 `[0x62, 23, id×5+槽]`。注意：RM 改了顺序后，已加载的 `perf:<位置>/<槽>` 指向新位置上的演出。
  `KERNAMP_NO_RIGMANAGER=1` 彻底禁用（按钮也无效），`KERNAMP_RMLOG=<文件>` 记录收发。测试：`rm_net_test`（不需要固件数据）、`rm_server`（无界面设备）。
  **Windows**（2026-11-19）：Windows 版 VST3 也有 RM Link。平台差异全部在 `net/RmSocket.{h,cpp}`（Winsock、`GetAdaptersAddresses`）和
  `net/RmPortable.h`（dirent / `mkdir` / `localtime_r` 的替代）里，`RmServer.cpp` 没有 `#ifdef`，macOS 走的仍是原来的调用。
  `RmSocket.h` 不能包含 winsock2.h（`RmLink.h` 会被 `KernAmp.cpp` 包含，那里 iPlug2 已经包含了 windows.h），直接调 socket API 的 .cpp
  要**最先**包含 `net/RmSocketApi.h`。Windows 上的取舍（详见 `RmSocket.h` 头注释，依据 MSDN "Using SO_REUSEADDR and SO_EXCLUSIVEADDRUSE"）：
  TCP 监听**不设** `SO_REUSEADDR`（在 Windows 上它允许第二个进程绑定同一个监听端口，"一台机器一个设备"就失效了），也不设
  `SO_EXCLUSIVEADDRUSE`（端口要等接受过的连接全部消失才能重新绑定，关掉再打开 RM Link 会失败一阵）；默认绑定已经能让第二个进程得到
  WSAEADDRINUSE。UDP 用 `SO_REUSEADDR` 代替 `SO_REUSEPORT`：只有 RM 也用 `SO_REUSEADDR` 绑定 5727 时两者才能在同一台 PC 上共存；RM 先以
  默认方式绑定时我们会失败（RM Link 显示错误），我们先绑定而 RM 不共享时 RM 会失败。`SO_SNDTIMEO` 在 Windows 上是 DWORD 毫秒（不是
  timeval）；关闭 `SIO_UDP_CONNRESET`；`WSAStartup` 每进程一次、不调 `WSACleanup`。`rm_server --ifaces` 列出发现会用的网卡并做一次
  回环 UDP 收发（端口 0，不碰 5727）。验证：交叉编译的 `rm_net_test.exe` 和 `rm_server.exe --ifaces` 在 CrossOver 的 wine 下通过（wine 的
  socket 是映射到 macOS 的，**不能**说明 Windows 的绑定 / 广播语义）；wine 下没有跑过发现（`udpLoop`）、`RmLink` 和加载 VST3 本身。
  路径：后端用 `/` 拼路径并按整串比较，Windows 上 RackEngine 用 `\`，所以 `RmLink` 交给后端的路径一律经 `BackendPath`、交给 RackEngine
  的经 `RackPath`（`RmPortable.h`；POSIX 上不变），否则插件端换音色时 `IdForPath` 永远是 0、RM 收不到。**没有在真实 Windows 上验证**：
  与同机 RM 共用 UDP 5727、多个共享端口的套接字是否都收到广播（MSDN 只对组播作保证；各网卡的回复套接字也绑在 5727 上但从不读取，
  如果 Windows 把广播 POLL 交给它们而不是通配套接字，之后的 POLL 就看不到了，每秒的信标仍会发）、TCP 独占、宿主里的 Windows 防火墙提示、非 ANSI 代码页字符的音色名（文件 API 用 A
  版本，和插件其余部分一样）。wine 把 macOS 的 utun（VPN，/30）也报成可广播网卡，真实 Windows 上 VPN 网卡可能同样被列入（只在 RM 的
  POLL 从那里到达时才会应答）。Windows 版 RM 4.3.13 同样默认忽略网络设备。
- **旋钮位置跟随数值**（2026-11-19，所有者要求）：有数值的旋钮（GAIN、VOLUME、NOISE GATE、MASTER VOLUME、DELAY / REVERB 四个、
  4 个软旋钮、PROFILER 页的 Return Level）帽上有指示线，位置 = 参数值（−135°…+135°），随换音色、翻页、宿主自动化一起动。
  TYPE / BROWSE 仍是自由转动的步进旋钮。**VOLUME 现在镜像 Rig Volume（Patch/Volume，NRPN 513，主机参数 kRigVol）**，跟着音色走；
  插件自己的输出增益只剩主机参数 "Output"。
- **引擎重建后保留面板改动**（2026-11-19，所有者报告"导出时延迟又开了"）：VST3 宿主离线导出前后都会停用再激活插件
  （`OnActivate(false)` → `RackEngine::Release`），下一块音频重新预热引擎，而预热只喂音色文件生成的 rig 流，面板上的改动
  （例如关掉的 DLY）没有发给新引擎：导出和导出后的播放都是开着的，面板仍显示关。现在 `Flush` / `sendNrpn` 记下经环发给 DSP 的
  每个 NRPN 的最后值（`m_dspWrites`，不含 16067 / 16068 这类命令），`Release` 把它交给 `warm()`，在 rig 流加载完、18000 帧稳定期之后、
  ready 之前重发；环里和 `m_unsent` 里还没送出的写入同时清掉（最新值已在重发列表里，留着会在重发之后送达，环满时还是旧值）。
  必须在稳定期之后：紧接 rig 流发送时，Soft Egg 的 Spring Reverb 关掉后和经环关掉的引擎一直差 −34 dB。
  `Configure`（设置变化、重新预热）仍从文件开始，清空记录；换音色走 `ChangeRig`（见下一条），只清掉旧音色的参数（< 16000），保留全局设置。
  `rack_e2e` 的 re-warm 部分（`--rewarm-only` 单独跑）验证。
  真实宿主里的导出没有测过；宿主若在导出时用旧的 state 调 `setState`，`UnserializeState` 会按旧 state 重建，这条路径没有改。
- **效果器颜色表只有 183 项**（类型 0–182）：Ionosphere Reverb（183）、Spring Reverb（193）没有颜色，LED 永远不亮（`rgb > 1`
  才亮），页面却显示 On。`FirmwareUi::colorOf` 对表外类型取同一个 `*ColorSet` 集合（Stomps.xml，例如 ReverbColorSet）里表内成员
  最多的颜色。这是根据数据推断的，ARM 程序怎么处理表外类型没有反汇编确认。
- **Rig Manager 视图 "Import Folder..."**：`RackEngine::ImportRigFolder` 把所选文件夹（含子文件夹，跳过隐藏目录和 Trash / Snapshots）
  里能解析的 .kipr / .krig 复制进当前音色文件夹；同名同内容跳过，同名不同内容存为 "<名字> 2"，源文件夹只读。`rack_e2e` 有对应检查。
- **PROFILER 页的 Send / Return 电平表**：音频线程 `MeterProfilingIo` 记峰值，页面显示 dBFS；Return 没信号时直接提示接线。
  测试开关 `KERNAMP_PROFLOOP=1`：插件内部把上一块的 Send 回送成 Return（宿主采样率路径，含重采样）。2026-11-19 在 48 kHz 的 App 里
  这样跑完一次 Classic Profiling（码 7）。所有者实际使用时卡在 Return −16.0 dB（DSP 收不到 Return），是接线 / 路由问题。
- **界面缩放**：配置 `uiScale`（"auto" = 1.3 倍并按屏幕缩小，或固定比例），底栏 "Size..." 菜单 50%–200%，立即生效，所有实例共用。
  界面测试命令 `scale <比例>` 只改窗口不写配置。注意：界面测试里换音色会把当前音色写回用户的 `config.json`，测完要恢复。
- **换音色不重建引擎**（2026-11-20，所有者要求"切音色不卡顿"）：以前每次换音色都销毁引擎、重新预热（本机约 1.5 s 静音）。真机不会断：
  手册 "Rig Change Crossfade Time" 写明 PROFILER 在 Browse 和 Performance 模式下都在新旧音色间交叉淡化，DLY / REV 尾音延续（spillover）。
  现在 `RackEngine::Idle` 换音色（面板、PERFORM 槽、RM、MIDI 程序变更）调 `ChangeRig`：把启动流的最后一个 patch 帧切出来
  （`RigChangeStream`：16097 lamport 递增、16000=1、音色内容、16000=0、之后 < 16000 的单值和 blob 0x41；不发 16004 / 16133 / 16080 /
  16282 / 16003 这些启动期全局量，免得换音色时把用户的全局设置改回去），作为环里的一个标记（`kRigMarker`，流本身在 4 个槽里）按顺序交给
  音频线程，追加到正在运行的引擎的 SHI 队列。固件自己完成交叉淡化。标记送出时 `m_engineGen` 加一，所以宿主速度（同一块）和主机参数
  （下一块，`SyncChangedParams` 重新取基线）在新音色之后重发。实测（`research/rigswitch_probe`，14.2.2，MK2 流，3 对音色）：没有空档，
  切换后约 75 ms 载入完成，接着约 60–100 ms 过渡；约 100 ms 起与全新预热的引擎相差 −45…−50 dB，1 s 后 −60…−67 dB，之后 −105 dB 以下；
  A→B 与 C→B 的结果一致到 −106 dB；JIT 与解释器表现相同（不是 JIT 旧代码问题）。最坏块：128 帧缓冲 1.1–1.9 ms（预算 2.9 ms），
  32 帧缓冲有一块 1.1 ms（预算 0.73 ms，不换音色时最坏块本来也有 1.4–1.7 ms）。`rack_e2e` "rig change into the running engine"：
  2–3 s 后与重新预热的同一音色相差 −55.5 dB，宿主速度重发，PERFORM 换槽也不重建；App 里用程序变更测过：状态一直是 ready，每 100 ms 都有声音。
  **退回重新预热**的情况：引擎还没就绪、段文件 / 固件目录 / 机型变化、不是 .kipr、环或槽满，以及音色里**没有流能带上的 profile**
  （既没有 0x11/0x21/0x31，也没有旧格式 0x10/0x20；`RackEngine::profileSent`）：那样切过去会留着上一个音色的 amp / 箱体，而且用启动流
  加载过这种音色的引擎，之后的 patch 帧也一直差 −17 dB，所以它之后的那一次换音色同样重新预热（`m_liveOk`）。真实宿主里、真机 A/B 都没做过；
  DLY / REV spillover 没有单独测。
- **旧格式 profile**（2026-11-20，所有者要求修 ENGL Morse Lead）：旧版 OS 存的音色把 profile 放在 bank 0x10 / 0x20（ENGL Morse Lead：
  两个 1065 字节、首字节 01 的 blob），不是 v3 的 0x11/0x21/0x31/0x41。以前 `BuildRigStream` 和 `kipr2stream.py` 只发 0x31/0x11/0x21/0x41，
  **这些音色一直是不带自己的 amp / 箱体数据加载的**。真机的 ARM 会把 0x10/0x20 转发给 DSP（`research/mk2_vs_mk1.md` 1.1，DSPOutFilter），
  DSP 在 patch 帧结束时转换（P:$324D），再把 v3 blob 回报给 ARM（DSPInFilter 收下 0x11..0x41、忽略回来的 0x10/0x20）。现在两个流生成器
  都在 0x31/0x11/0x21 之后发 0x10/0x20（两者输出仍逐字节相同，MK1 / MK2 都对过）。实测（`research/oldblob_probe`）：DSP 回 16097 = 131、
  4 个 524 字节、首字节 03 的 v3 blob、16097 = 0（标准音色和不带 blob 时只回 16097 = 0）；输出和不带 blob 时差 −2 dB（完全是另一个声音：
  40–150 Hz 少 6 dB，5–10 kHz 多 7 dB）；把 DSP 回报的 v3 blob 放进流里再加载，频谱形状相同、整体高 1.1 dB，对齐电平后残差 −36 dB
  （剩下的电平差推测是 DSP 同时回报的参数，ARM 会一起存进音色）。`RackEngine::onDspValue` 现在只在测量 / 精修等结果时（Measuring /
  Collecting / Refining）把 16097 开头的 blob 突发当成新 profile；换音色引起的转换回报以前会被当成"新 profile"（标记音色已改、发给 RM）。
  旧格式音色现在也能 live 换音色（6505 → ENGL −99 dB，ENGL → 6505 约 −42 dB，相对信号）。转换后的 v3 blob 没有写回音色文件
  （`WriteKipr` 只替换文件里已有的 blob 事件）。真机上同一个音色的声音没有对比过。
- **Live 模式**（2026-11-19）：底栏 "Live" 按钮 = 主机参数 "Live Mode"（存进工程、不可自动化）。打开后主输出提前 64 帧
  （`KemperCore::setOutputLookahead`，从固件的发送环形缓冲读：固件延迟 193 → 129 帧，4.4 → 2.9 ms，`research/latency_probe` 验证逐位平移），
  每个音频块按参数设置、立即生效（切换那一下输出跳 64 帧）。预热期间不开（开机后第一次加载音色时环写得晚）。DSP Info 显示提前量和
  自检的不一致帧数（应为 0；例外见下：2026-11-20 查明，不一致**不是提前读取的问题**：固件偶尔把已经算好、排队待放的一段输出
  重新渲染一遍（块调度错相约 3 块后复位，`research/ringlead_probe`：正常每 64 帧写 128 个字、落在播放前 120–184 帧；事件时一次写满 0–191 帧，
  再补两块错相的），普通输出在那一刻也有一次波形跳变，Live 模式只是晚 64 帧碰到同一个跳变。解释器 = JIT，关掉 spin skip、改 instrPerFrame
  都不变；6505 #2 + 每秒循环的吉他干声（rack_e2e 的输入）严格每 176512 帧（4.003 s）一次，同一段录音连续播放 30 s 一次也没有：由输入触发，
  推测是测试输入每秒一次的硬接缝落在块网格的特定相位上。固件为什么重新调度没查），状态栏显示 LIVE。总延迟 = 宿主输入缓冲 + 2.9 ms + 宿主输出缓冲（+ 声卡）；dsp_bench 在 32 / 64 帧缓冲下
  20 s 没有超时块。工程状态升到版本 4（多了这个参数；旧版本只读 10 个参数，后面是 VST3 的旁路标志）。没在真实宿主里听过。
- **面板灯光与配色**（2026-11-19，所有者要求）：LCD 下面 4 个软旋钮改成和 GAIN 一样的 11 颗绿色 LED 环（随数值点亮，去掉了刻度线）。
  面板上所有绿色统一到一个色相（`RackPanel.cpp` 的 `kGreenHue` = 156°，`green(饱和度, 亮度)`）：以前印刷区 154–162°、DELAY / REVERB 区和
  RIG 十字几乎是灰色、LED 环是偏黄的 132°。灯光模拟 PWM 调光：LED（模块灯、旋钮环）、按键背光、LCD 背光各一组，亮度随一个慢拍频加少量抖动
  变化（深度 16% / 12% / 8%，`pwm()`），编辑器打开时约 30 帧/秒重画；`KERNAMP_NO_FLICKER=1` 关闭。只看过静态截图，闪烁的观感和
  重画的 CPU 开销还没在宿主里看过。
- **旋钮数值提示**（2026-11-19）：前面板的数值旋钮（GAIN、VOLUME、NOISE GATE、MASTER VOLUME、DELAY FEEDBACK / MIX、
  REVERB TIME / MIX）转动时，LCD 中部弹出参数名 + 数值（`LcdState::popup`，`RackEngine::ShowKnobValue`，数值走固件显示规则
  `FirmwareUi::formatValue`），最后一次转动 1.5 s 后消失；BROWSE 显示下一个音色名；音色主页上的 4 个软旋钮（主页只显示名称）
  也弹出。编辑页的软旋钮数值本来就显示在名称下面，不弹。它不是对话框，不拦截软键。
- **工程状态**（2026-11-19，`KernAmp::SerializeState`）：magic `ZPH2` + 版本 + 本实例的音色路径 + 面板修改（`PanelModel::Edits()`，
  即 STORE 会写的值）+ 主机参数。重开工程时每个实例加载自己的音色，再把修改按非 UNDO 的"修改"重新写入（经环形队列，引擎加载
  音色后送达）。没有 magic 的旧状态（9 个 double）照旧读取。`config.json` 只作为新实例的默认值。新引擎的主机参数基线取音色自己的
  值（`mRigValue`），所以工程里与音色不同的 GAIN 等会在引擎就绪时发出（以前会显示 70% 实际仍是 50%）。`rack_e2e` 用第二个引擎
  模拟重开工程（残差 −88 dB）；`SerializeState` / `UnserializeState` 本身只做了编译，还没在宿主里实际保存 / 重开过。
- 底栏（2026-11-19；2026-12-07 加回 Segments...）：Import kaos.bin... / Segments... / Rig... / Rig Manager / DSP Info / Size... / Live
  + 状态行（引擎状态、`OS <版本> <机型>`、DSP 负载和 MIPS、跟随宿主时的速度；没配置时提示下一步该点哪个按钮）。NRPN 调试发送器已去掉。
  "Segments..." 换一个段文件目录（导入时取不到段文件才需要；`KernAmp::SetSegmentFolder`：目录里要有 `seg*.p24`，否则不改；
  界面测试命令 `segments <dir>`）。
  底栏按钮的动作要经
  `SplashClickActionFunc`：`IVButtonControl` 从按下到点击动画结束一直显示"按下"，自定义动作不启动动画就会一直是橙色。
- DSP Info 页（底栏按钮）：固件版本、DSP 构建日期（X/Versions.xml）、段文件 MD5、引擎设置、实时帧数 / MIPS / DSP 负载 / 寄存器。
  实时值由音频线程在两个 block 之间快照（seqlock），UI 不直接碰运行中的核心。
- 旋钮都是无限位编码器（和真机一样）：旋钮帽随手转动，标记不代表数值；TYPE / BROWSE 按格步进。
- Windows VST3 可以在 macOS 上交叉编译：`vst/cmake/WindowsCrossClangCl.cmake`（clang-cl + lld-link + `xwin splat` 的 MSVC CRT / SDK，
  需要接受微软许可），生成器用 Ninja；iPlug2 配置时会下载 WebView2 / WIL，要设代理环境变量。产物是静态 CRT 的 x64 DLL，只依赖系统 DLL。
  这条路径只做了构建和导出检查，没有在 Windows 上实际加载过。
- PERFORM 模式（`panel/Performances`、`panel/MiniSqlite`）：演出库来自用户解包目录的 `F/factory.db`（只读 SQLite 读取器，表
  perflist / perfs / perfslots / perftracks：演出名和槽名是 perfdata 里的字符串事件，槽音色是 perftracks 里的音色事件流）和音色目录
  里的 `.kipf`（KThd + 6 个 KTrk：演出本身 + 5 个槽）。槽音色用 `perf:<序号>/<槽>` 当作 rigPath 加载，不写进配置。RIG 上下 / BROWSE
  切演出（防抖），左右切槽。更新包里有两个同名 `F/factory.db`（3.3 MB：363 个出厂音色 + 示例演出；1.1 MB：空白 Bank）：
  `kaos_unpack.py` 现在把重名组件存成 `<名字>.2`，以前的解包会被后一个覆盖，需要重新解包。
- 一步导入（`update/`）：底栏 "Import kaos.bin..." 解密拆包用户自己的更新包（`KaosPackage`，`tools/kaos_unpack.py` 的 C++ 移植，
  两版输出逐文件相同，`kaos_probe` 可对比），写到配置文件旁的 `Firmware/<版本>/`，再把 `F/factory.db` 的 363 个出厂音色导出成
  `.kipr`（`Rigs/`），从 `CPUV2/profiler.bin` 提取 18 个 DSP 段文件（`Segments/`，`update/DspSegments`：解析 ARM 映像里给 DSP 的
  加载记录，入口必须是 P:$802），设好 segDir / fwDir 和起始音色。提取失败（未知版本）时，`Segments/` 里用户放好的文件照样用；
  都没有且还没有可用的 segDir 时，`OnLoadUiDataClicked` 接着弹出目录选择。`kaos_probe --import` 做同样的事（不需要插件）。
  2026-12-07 核对：14.2.1 提取结果与 `dsp_segments/1421/MANIFEST.md5` 18 个全部一致；14.2.2 与之前的段文件逐字节相同。
  注意 `.gitignore` 忽略所有名为 `firmware/` 的目录，代码目录不要用这个名字。
- Windows 字体：iPlug2 在 Windows 上找字体资源时会去掉名字首尾各一个字符（rc.exe 把引号存进资源名），llvm-rc 不存引号，
  交叉编译版因此找不到 Roboto、除 LCD 外没有文字。现在 Roboto 也编进二进制，资源加载失败时从内存加载。
- `kTreble` 原来发 1413，实测 1413 是 Stack/Tonestack/Middle，已改为 1414。**箱体开关是 1538**（`Stack/Cabinet/[EnableParam]`，2026-11-19 实测：Crunch 关箱体后 5 kHz 以上 +18~+35 dB、
  100 Hz 以下 +4.8 dB）；1536（Type）和 1537（"Enabled"）都不改变输出。面板 CABINET 的 ON/OFF 一直用的是 1538；主机参数
  `kCabinet` 以前发 1536、没有作用，现在发 1538 并和面板双向同步。工程状态升到版本 3：旧工程（版本 ≤ 2 和无版本格式）里存的
  Cabinet 值不是用户的选择，恢复时改用音色自己的值，免得旧工程的箱体全被关掉。
- **Windows：多个实例在播放时界面点不动**（2026-11-20，所有者报告：宿主正在播放时加载插件，可能要两个以上实例，面板还在动但完全点不了）：
  原因（在 CrossOver / wine 里复现，真实 Windows 上没跑过）：iPlug2 在 Windows 上默认用 VSYNC 线程，每次垂直消隐给每个编辑器窗口 `PostMessage(WM_VBLANK)`；
  Windows 取消息的顺序是"发送的消息、投递的消息、输入、WM_PAINT、WM_TIMER"，投递的消息排在鼠标 / 键盘前面。一个窗口时，晚了的 vblank 会被跳过，
  队列偶尔会空出来；两个以上编辑器窗口在宿主的同一个 UI 线程上、每次重画又比一个 vblank 周期长（PWM 灯光让整块面板每秒重画约 30 次，播放时模拟
  DSP 占满 CPU）时，每次重画期间下一个 WM_VBLANK 已经到了，队列里总有投递消息，点击永远轮不到。`OnIdle` 也靠 `SetTimer`（WM_TIMER）驱动，所以按这个
  推断，卡住时状态栏的 DSP % / MIPS 会停止刷新，而灯光还在闪。`research/winhost`（极简 Windows VST3 宿主：N 个实例各开编辑器窗口、
  一个线程按实时节奏处理音频且走带、旁路线程用 SendInput 发 F24 键量送达延迟）在本机 wine 下：VSYNC 版 1–2 个实例正常，**3 个实例时键盘输入 5.7–8.2 s 才送到、
  100 ms 的 WM_TIMER 每 2 s 只到 0–1 次**；改后 3 个实例 36–58 ms、9–13 次。门槛随重画速度变（慢机器 2 个就够）。
  **改后能开几个**（2026-11-20，同一 wine，M4，x64 JIT 经 Rosetta，6505 #2 默认音色，只统计所有实例都出声之后：winhost 报 `silent 0`；
  引擎预热时没声音也会显示 100% 实时，之前据此得出的"12 个也行"是错的）：同一线程串行（`THREADS` 不设，相当于同一轨道串联）1 个实例占该线程
  约 31%，2 个 61%，3 个 93%：最多 3 个。每实例一条线程（`THREADS=1`，相当于不同轨道）：6 个稳定（最忙线程 45–49%），8 个 71–109% 实时（爆音），
  10 个 36–46%。8 个编辑器同时打开时界面线程也接近满（定时器 11–15/20）。过载时界面仍能点（按键 10–44 ms）。原生 arm64 的 `dsp_bench`：
  单实例 DSP 负载 20–22%（4.5–4.9 倍实时），超过 100% 的块是偶发的，不是周期性的。剖析（`sample` + `DSP56K_PERF_JIT=1` 的 perf map，
  macOS 上需要 `-DDSP56K_USE_PERF_JIT_PROFILING` 自己编）：繁忙线程 52% 在 P:$2CD8 的单指令 DO 循环（箱体 FIR 的
  `mac y0,x0,a x:(r0)-,x0 y:(r6)+,y0`，每个输出样本 510 次）；JIT 每次迭代约 75 条 arm64 指令，大部分是寄存器从内存读出再写回，
  因为循环体块的回跳落在块开头的寄存器加载之前。`renderBlock` 本身 12%。这个循环已优化（见上文"单指令 DO 循环体在寄存器里迭代"），
  优化后同样的测试：串行 3 个 78%、4 个 93% 实时（仍不够）；每实例一条线程 8 个稳定（最忙线程 55–70%），10 个不够（界面线程也满，定时器 7–9/20）。
  优化后的剖析：FIR 循环 25%，`renderBlock` 本身 17%，外设模拟（ESAI 时钟、中断）约 15%。
  界面（2026-11-20，原生 arm64 App，`Draw()` 里临时计时）：每帧面板 0.3 ms、LCD 2–4 ms、按键 0.3 ms、旋钮 1 ms。LCD 贵是因为音色名太长在滚动时
  每 60 帧有 20–38 帧要重建 1664×384 的点阵纹理：填充 0.41 ms（改成按行生成后 0.10 ms，逐字节相同）+ 上传 1.25 ms + Metal 生成 mipmap 后同步等 GPU
  约 2.3 ms（`vst/patches/iplug2-nanovg-mtl-mipmap-nowait.patch` 去掉这次等待）。改后面板 + LCD 每帧 1.2–1.5 ms（原来 2.5–4.6 ms）。
  只有打开的编辑器才画；DAW 里通常只开一两个，所以这只对同时开很多窗口时有意义。
  点不动问题的处理：Windows 目标定义 iPlug2 自带的 `IGRAPHICS_DISABLE_VSYNC`（`vst/KernAmp/CMakeLists.txt`，
  放在目标上，因为 `IGraphicsWin.cpp` 是 INTERFACE 源文件、不包含 config.h），改用 WM_TIMER 重画：队列空了才产生，输入总是先处理。交叉编译时
  `IGraphicsWin.cpp` 的编译命令里有这个定义。所有者同时报告 Windows 上"移动窗口时面板按钮跳动、消失又出现"：wine 里拖动窗口录屏（MOVE=1）两个版本都看不到，
  wine 的窗口合成和 Windows 的 DWM 不同，这个没有结论。如果仍然卡住而状态栏还在刷新，原因在别处（下一个嫌疑：`OnDisplayTimer` 里 DPI 变化
  → `SetScreenScale` → 宿主改尺寸 → `OnParentWindowResize` → `Resize()` 会 `ReleaseMouseCapture()`）。
- **独立 App 在单声道输入上不出声**（2026-11-20，所有者的 MacBook Pro 一直停在 "loading engine..."）：iPlug2 的 App 宿主总是按插件的 2 路输入去开
  输入设备，RtAudio 遇到通道不够的设备（MacBook 内置麦克风、单输入声卡）直接拒绝开流，只打一条 debug 信息；没有音频块，引擎永远不预热。
  `vst/patches/iplug2-app-input-channels.patch`（`bootstrap.sh` 在固定版本检出后自动打，已打过就跳过）：输入通道 = min(插件, 设备)，设备没有的
  输入给静音。插件自己的状态栏在 3 s 内没有音频块时显示 "waiting for audio"（App：提示检查 Preferences > Audio），不再一直 "loading engine..."。
  验证：本机没有单声道输入，用临时版本把输入限制成 1 路：开流成功、引擎就绪、有声音（临时改动已撤回）；真机 MacBook 还没试。
- macOS：`cmake -S vst/KernAmp -B <b> -G Xcode` 可构建 APP 和 VST3（arm64，2026-11-18）。bootstrap 需要能访问 GitHub。
  iPlug2 的 post-build 会把 VST3 复制到 `~/Library/Audio/Plug-Ins/VST3/`。Windows 上新面板未构建过。
- 显示屏数值：参数定义（范围 `[min,max,center,default]`、显示规则、值列表）从 CBOR / 纯文本资源读取（`FirmwareUi`）。
  显示规则的算法在 `panel/ArmDisplay.cpp`，按 14.2.1 ARM 程序的显示类（`Access::LogicEngine::Display::*`）重写：Ten、Percent、
  Degree、Decibel、FxMix、TimeMs、Tempo、Scale、Distance、Valuetable（43 张分段线性表）。这些表和格式字符串**不在仓库里**，
  运行时从用户解包目录的 `CPUV2/profiler.bin` 按 14.2.1 的固定偏移读取，读之前校验特征字符串；版本不符时退回 0–10 近似值，
  并在 LCD 上加 `~`。固件给的格式字符串只交给内置的小格式化器（只支持 %s / %f / %d / %%），不直接传给 printf。
  核对方法：`panel_probe <unpack-dir> --fmt <参数路径> <值>...`。

## Linux 版（vst/KernAmp/linux/，2026-12-28）

- 所有者要求：在装了完整 Linux 的手机（Motorola Edge 40 Pro，SM8550，Arch Linux ARM，Wayland + PipeWire）上跑，以后用 Type-C 扩展接 USB 声卡
  在户外用。做成独立 App：引擎、面板、插件类和 macOS / Windows 是同一份源码，`linux/` 只替换 iPlug2 没有 Linux 版的部分
  （窗口 = SDL3 + GLES3 + NanoVG，竖屏时面板转 90°，多点触控；声音 = ALSA / PipeWire；MIDI = rawmidi）。构建和配置见 `vst/KernAmp/linux/README.md`。
  iPlug2 的改动在 `vst/patches/iplug2-linux.patch`（只动 `OS_LINUX` 分支）。0.2.0 起 CI 出 arm64 安装包（见"打包与发布"）；没有 Linux VST3，也不是安卓应用。
- **必须 `-fsigned-char`**（整个工程）：ARM Linux 的 `char` 默认无符号，WDL 编译不过；加上后引擎输出仍和 Mac 逐位相同。
- 位精确：手机（GCC 16，aarch64）和 Mac（clang，arm64）的 `dsp_bench` 输出逐字节相同（14.2.2，6505 #2 / SLO100 Rock / ENGL Morse Lead / BE100 Heavy，各 10 s）；
  `dsp56kTestRunner`、`resampler_test` 在手机上通过；`kaos_probe --import` 的 18 个段文件与 Mac 上的 MD5 相同。
- **核心**：Cortex-X3 约 4 倍实时，A715 / A710 约 2.9 倍，**A510 只有 0.6 倍**。所以音频线程固定在最快的核，其余线程不上小核（`UseBigCores`）。
- **降频**：X3 大部分时间空闲，schedutil 把它降到约 1.1 GHz，直到音频线程占满约 80%：64 帧一块，按实时节奏中位 70%，最坏 107–213%（连续渲染时中位 23%，
  所以只测吞吐量看不出来）。`uclamp.min` 没用：线程一睡就失效，频率跟着每块来回跳，尾部更差。有效的是抬高该核的 `scaling_min_freq`（1.59 GHz：中位 44%，
  最坏 59%）。`ClockFloor` 在出声期间抬高（2026-12-28 起手机扬声器也是），退出时恢复（原值记在 `$XDG_RUNTIME_DIR/kernamp.clock`，崩溃后下次启动恢复）；
  写权限来自 `kernamp-tmpfiles.conf`（装到 `/etc/tmpfiles.d/`，给 audio 组），没有它也能跑，只是余量小。
- **启动时被内核杀掉**（2026-12-28，已修）：手机扬声器输出时一半以上的启动在引擎刚就绪时退出（内核日志 `RT Watchdog Timeout (hard)`）。预热期间没有声音可算，
  X3 降到 595 MHz；一出声每块要 6.5 ms（一块 5.3 ms），音频线程再也睡不着，而它作为实时线程连续运行时主频不升，200 ms 后按 `RLIMIT_RTTIME` 被杀。
  现在第一块之前就抬高最低频；另外超时先收信号、退回普通调度，约 1 秒后恢复实时。这个保护以前就有但没生效，四个坑写在 `AudioIo.cpp` 的 `OnXcpu` 前面
  （PipeWire 把软硬限制都设成 200 ms；rtkit 的 `SCHED_RESET_ON_FORK` 不能清；内核每次发信号都把软限制加 1 s；计时只在以实时身份睡下再醒来时清零）。
  验证：旧版 13 次启动被杀 9 次，新版 8 次启动 0 次；不抬频、人为卡 150 ms 三次也没被杀，最后仍是实时调度。
- **ALSA 重启**：两路流 link 之后只对播放端调 `snd_pcm_prepare` 不够：一次 xrun 之后每次重启都在 0.5 ms 内又 xrun，20 次后设备被关掉重开。
  对录音端也调一次就好了（实测每次重启一次成功）。推断的原因：ARM 上没有映射控制页，alsa-lib 自己缓存读指针，只有对该句柄的调用才复位。
- **自动加缓冲**：10 s 内 4 次 xrun 就多一个 period（最多 8），本次运行内有效。默认 64 × 3，44.1 kHz（不经过重采样）。
- **实时优先级和防挂起**：经 rtkit（RR 20）和 logind Inhibit。两者都要求进程属于用户的登录会话：从 SSH 直接启动拿不到，测试时用
  `systemd-run --user`。手机空闲 5 分钟会挂起，所以防挂起是必须的。
- **手机布局**（2026-12-28，所有者选的"横屏触控布局"，`panel/TouchPanel`，设计坐标 1400 × 630，1 单位约 0.11 mm）：原来的机架面板缩到手机上，
  小按键只有约 2.4 mm。现在：模块键一排（MENU、A–D、AMP / EQ / CAB、X、MOD、DLY、REV）、大 LCD（顶部四个标签 = 软键，触摸区是 LCD 上半部）、
  GAIN / NOISE GATE / VOLUME / MASTER 在两侧、四个软旋钮正对 LCD 的标签、RIG 键（PERFORM 模式变成演出 / 槽键）、一排常用键、I–IIII / TAP / TUNER。
  MENU 只替换 LCD 下面两排（设备页面、区段旁路、COPY / PASTE / LOCK、模式、Live、导入等）。DELAY / REVERB 的四个旋钮没有放（在 DLY / REV 页里）。
  `TouchPanel` 继承 `RackPanel`（旋钮、LCD、灯的画法共用，`panel/PanelArt.h`），桌面版的面板不变。每根手指单独跟踪（`mod.touchID`）；旋钮上下或左右拖都行。
  效果键分配页：MENU → "I-IIII ASSIGN" 打开 I 的页面，再点别的效果键就换到那个键的页面（触摸屏没有右键）；和桌面版一样只在 Browse 模式可用。
  手机上的音色列表是单独的 `panel/TouchRigList`（桌面版 `RigManagerView` 是给鼠标用的音色库：文件夹树、右键菜单、IR 箱体，手机上没有这些），拖动滚动
  （带惯性，右边缘是可抓的滚动条），手指抬起且没移动才加载。
  惯性速度按最近 100 ms 的位移算：同一帧里会一次收到好几个移动事件，按相邻两次算会把每次甩动都算成最高速。
- **Speed Test**（2026-12-28，所有者要求；`linux/SpeedTest.*`、`SpeedTestView.*`，MENU 里）：把一段吉他录音放进当前音色，逐块计时，给出结论。
  所有者要求**必须用实录**，不用合成声；录音不入库（硬性边界 1），读用户自己的 `~/.config/kernamp/guitar.wav`，没有就只显示提示。
  没有声卡时也按 64 帧一块处理，和插声卡时的条件一致。前 3 秒单独统计：程序启动后第一次出声时有单个 290–430% 的块
  （同一次运行里测第二遍，开头就没有；推断是 JIT 第一次编译这些代码路径），声卡路径上会断音一次。这个启动停顿没有修：预热时先喂一段信号可以避免，
  但会改变引擎的初始状态，没做。实测（1971 Mars Golub Crch，实录，12 s）：虚拟声卡 64 × 3 典型 40%、最慢 56%、前 3 秒后 0 次断音；扬声器 256 帧（15 s）典型 46%、最慢 71%、0 次。
- **音频设置页**（2026-12-28，所有者要求；`linux/AudioSettingsView.*`，MENU > Audio...）：输出设备、声卡块大小 / 块数 / 采样率 / 吉他输入口、手机输出块大小，
  点一下立即重开音频（引擎和音色不动）并写进 `audio.conf`（保留文件里的其他行）。声卡按 `hw:<id>` 记，拔插后不变。ASIO 只有 Windows 有，ALSA 直连就是它在 Linux 上的对应，
  插 USB 声卡时默认就是。**手机自己的扬声器不走直连**：驱动的 period 最少 480 帧（10 ms）、至少 2 个，比 PipeWire 慢（PipeWire 256 帧时 `delay` 832 帧，读了一次），
  而且直连会绕过系统音量。手机输出实测（`--speed-test 12`，对照 `pw-top` 的 ERR）：256 帧 0 次断音（默认）；128 帧断 1 次，勉强；64 帧 ERR 每秒涨约 100，
  程序自己的计数（`pw_time` 跳变）却是 0，所以界面不提供 64。
- **全屏**（2026-12-28）：窗口必须走 Wayland。桌面（Denial 0.7.12）没有 `fifo-v1`，SDL 3 因此默认退回 X11，而 X11 窗口的全屏请求没有生效（`denialctl windows --json`
  显示 `x11: true, fullscreen: false`），状态栏和手势条盖在面板上。`main.cpp` 把 `SDL_HINT_VIDEO_DRIVER` 设为 `wayland,x11`。
  看真实屏幕用 `grim`：程序自己的截图（`SaveScreenshot`）里没有系统状态栏，所以之前没发现。
- **延迟显示**（2026-12-28，所有者要求）：状态行 `OS <版本> <机型>` 后面的 `Delay`，只有 Linux App 有（插件不知道宿主的缓冲）。= 输出缓冲 + DSP（4.4 / Live 2.9 ms）
  + 重采样（48 kHz 时 2.3 ms），不含声卡转换器；各部分在 MENU > Audio...。声卡的缓冲 = 实际块大小 × 块数；手机输出取 PipeWire 报的 `pw_time.delay`
  （256 帧时 736 帧 = 15.3 ms，内核的 `delay` 推算约 672 帧）。都是算出来的，没有用麦克风或回路实测。
- **电量和 CPU**（2026-12-28，所有者要求：全屏盖住了系统状态栏；`linux/SystemStatus.*`、`SystemStatusView.h`，底部一行的最右边）：每核一条竖条 + `CPU` 总占用 + 电池。
  竖条是上一秒的忙碌时间占比，**不按主频折算**；按内核顺序排列，容量变化处留空，所以手机上最右边单独一条是音频线程所在的 X3。它和左边的 `DSP`（引擎占实时的比例）、`peak load`（最慢的块）是三个不同的数。
  电池扫 `/sys/class/power_supply`（`type=Battery`，跳过 `scope=Device` 的外设），没有就不画。在单独的线程里读（CPU 每 1 s，电池每 5 s）：高通的电量驱动每次读都问协处理器，平时约 0.7 ms，
  按驱动的写法最坏要等 1 s（没有实际遇到），界面线程还要处理 MIDI CC，不能等它。底部两段文字改用 `LineText`，放不下时以 "..." 结尾，不再互相重叠；声卡那段的文字缩短了。
  验证：`system_status_test`（假的 proc / sys，CI 的 Linux job 跑）；手机上用 `KERNAMP_STATUS_ROOT=<假目录>` 截图：充电、放电、30%、9%、无电池、运行中变化；全屏实拍；
  和 0.2.1 各跑 30 s（扬声器，输入静音）：都是 0 次断音，每秒最慢的块一样（31–48%）。没有实际拔过充电器，也没有接声卡看过最长的那行字（宽度是用同一字体算的）。
  `grim` 截 KernAmp 的全屏窗口时卡住过一次（以后加 `timeout`），另一次成功的那一轮有 1 次断音，不截屏时没有。
- 开声卡时先对输入、输出都问一遍采样率（`Pcm::Can`）再设置：先设了一边、另一边不支持时，snd-aloop 会锁在那个采样率上直到关闭，退回 44.1 kHz 也失败。
- **能调到多低**（虚拟声卡，`kernamp --speed-test 12`，每档一次）：输入到输出 = 块大小 × 块数 + DSP（193 帧，Live 模式 129 帧）。64 × 3：最慢 56%，前 3 秒后 0 次断音；
  64 × 2、32 × 3、32 × 2 都断音，被自动加到 4 块；加到 32 × 4（2.9 ms）后 0 次断音，但有 6 / 28 个块（共 12403）超过 100%，最多 119%（固件按 64 帧一块计算，
  32 帧时负载集中在其中一块，推断）。默认仍是 64 × 3。虚拟声卡自己有抖动，真实声卡可能更好，没测过。
- `PerfBank::OverlayStamp` 的初值不能是 0：libstdc++ 的 `file_clock` 从 2174 年算起，现在的时间是负数，和 0 取最大值永远是 0，Linux 上演出库的改动
  就发现不了（`rm_net_test` 4 处失败，2026-12-28 修）。
- 手机上跑过 `rm_net_test`、`multi_e2e`、`profile_e2e`（全部通过）和 `rack_e2e`（240 项通过，3 项失败；同一段录音、同一音色在 Mac 上也是这 3 项，
  底噪 −28.1 dB 相同，所以不是 Linux 的问题）。`rack_e2e` 只读 16 / 24 位 WAV，32 位的读成静音。
- 没有声卡时走 PipeWire（扬声器），**输入固定静音**：高增益音色接内置麦克风会啸叫。
- 该手机的内核没有 `CONFIG_SND_SEQUENCER`，MIDI 只能用 rawmidi（`MidiIn` 就是这么做的）。
- 不接声卡测 ALSA 路径：`modprobe snd-aloop timer_source=hrtimer pcm_substreams=1`，`audio.conf` 写 `device = hw:Loopback,0`，另一头用 `aplay` / `arecord`
  接 `hw:Loopback,1`（44.1 kHz S32_LE 双声道）。默认的 jiffies 时钟太粗，会不停 xrun；hrtimer 下 64 × 4 仍约每 10 s 一次，这是虚拟声卡的抖动
  （同时在同一个核上测的系统唤醒延迟最大 70 µs）。64 × 4 连续跑 6 分钟（音色 1971 Mars Golub Crch，
  循环吉他录音）：开头 20 s 内 2 次 xrun，之后 5 分多钟 0 次；最坏块 47–55%；最热的核约 63 °C，电池 35 °C，没有降频（室内、插着 USB 供电、锁屏）。
- **合并 PR #3–#5 之后重新验证**（2026-12-28，0.2.0）：4 个音色（6505 #2、SLO100 Rock、ENGL Morse Lead、BE100 Heavy，各 10 s）的 `dsp_bench` 输出，
  合并前的手机版 = 合并后的手机版 = 合并后的 Mac 版，逐字节相同；发布包用的 GCC 14（Debian）版在手机上（6505 #2、ENGL）、x86-64 的 JIT 在 Rosetta 下（4 个音色）也相同。引擎单元测试、`rm_net_test`、
  `multi_e2e`、音色库和 IR 的测试在两边都通过；`rack_e2e` 仍是 240 通过、同样 3 项失败。手机上从安装包装好后，全屏界面和 `--speed-test` 正常。
- **发热**：连续跑多核测试把手机跑到约 95 °C，X3 从约 4 倍实时降到 2.7–3.1 倍，A715 从 2.9 倍降到 1.7 倍；GCC 14 和 GCC 16 的版本在同一个核上一样快。
  测速度前先让手机凉下来，对比两个版本要在同一个核上交替跑。
- **没有验证**：真实 USB 声卡、Type-C 主机模式（手机的 USB 口平时是网络设备端，插声卡会断开 USB 上的 SSH）、真实吉他 / MIDI 踏板、手指触控。往返延迟没有实测。

## 打包与发布

- 每次打包都出 **macOS（universal，arm64 + x86_64）和 Windows x64 两个版本，各一个 zip**；0.2.0 起再加 **Linux arm64（手机用的独立 App）一个 tar.gz**。
- **Linux 包**（2026-12-28）：`vst/dist/linux/package.sh`，CI 在 `ubuntu-24.04-arm` 的 `debian:trixie` 容器里跑，本机可以用 colima / docker 跑同一个脚本。选 trixie 是因为
  SDL3 从它开始才有（3.2），生成的程序在它和更新的系统上能跑（用到的最新 glibc 符号是 2.38）；libstdc++ 静态链接。包里有 `install.sh`（装到 `~/.local`，先查缺哪些库）。
  SDL 3.2 没有 `SDL_SavePNG`，程序自己的截图在这个版本里存成 BMP 数据。这个 job 还跑 `rig_files_test`、`rig_library_test`、`kipr_compose_test`、`ir_convolver_test`、`system_status_test`。
- **GitHub Actions**（2026-12-07，`.github/workflows/build.yml`）：push 到 `master` / `ci/**` 和对 `master` 的 PR 时，
  先检查生成的工程里没有 fast-math 选项（见"构建"一节），再构建各平台，跑不需要固件的测试（`dsp56kTestRunner`：macOS 上 arm64 和 Rosetta 下的 x86_64，Windows 上 x64；
  `resampler_test`；`rm_net_test`），各打一个 zip，作为 Actions artifact 保留 30 天：
  `KernAmp-<版本>[-<短 sha>]-macOS-universal.zip`（KernAmp.vst3 + KernAmp.app + README.txt + LICENSE.txt）、
  `KernAmp-<版本>[-<短 sha>]-Windows-x64.zip`（KernAmp.vst3 + README.txt + LICENSE.txt）。推 tag `vX.Y.Z` 时再建 GitHub
  Release（两个 zip、一个 tar.gz + SHA256SUMS.txt；发布说明写在 `build.yml` 里，只在建 Release 时用一次，所以推 tag 之前要先改好；`vX.Y.Z-后缀` 是预发布；同一个 tag 重跑时只替换文件）。需要固件的端到端测试不在 CI 里。
  构建失败时 `.github/scripts/run-logged.sh` 把错误行写进 error annotation（不登录也能从 check-run API 读到）。
- **版本号**：`tools/set_version.py X.Y.Z` 同时改 `config.h`（`PLUG_VERSION_STR` / `PLUG_VERSION_HEX`）、`CMakeLists.txt` 和 `linux/CMakeLists.txt` 的
  `project()`、两个 Info.plist、`main.rc`；`--check [X.Y.Z]` 校验它们一致，CI 第一步用它核对 tag。2026-12-07 之前这几处是
  0.1.0 / 1.0.0 / 0.0.1，现在统一为 0.1.0。
- **图标**（2026-12-28）：`swift tools/make_icons.swift [预览.png]`（只能在 macOS 上、仓库根目录运行）画出图标并写三个平台的文件：
  `vst/KernAmp/resources/KernAmp.icns`、`KernAmp.ico`、`vst/KernAmp/linux/kernamp.png`。要改图标就改脚本再重新生成，不要手改这三个文件。
  图案是面板上的旋钮和 LED 环；64 / 28 px 以下画得更简单，不是缩小。以前三个平台都是 iPlug2 的占位图标（v0.2.1 及更早的包里还是它）。
- **macOS**：Xcode 生成器，`-DCMAKE_OSX_DEPLOYMENT_TARGET=10.15`（`std::filesystem` 要求 10.15；不设时 CMake 取构建机的系统版本，
  2026-12-07 之前本机的产物都是 minos 26.2，旧系统加载不了），`-DIPLUG_DEPLOY_PLUGINS=OFF`。Info.plist 的 `LSMinimumSystemVersion`
  也是 10.15。arm64 那一半最低总是 11.0（asmjit 的 `pthread_jit_write_protect_np` 警告只出现在 arm64，不影响 10.15）。CI 检查两个
  bundle 都含两种架构、minos ≤ 11，再做 ad-hoc 签名（`codesign --force --deep -s -`）。没有 Developer ID 签名和公证，用户要
  `xattr -dr com.apple.quarantine`。
- **Windows**：VS 生成器 + `-T ClangCL`（VS 自带的 clang-cl，和交叉编译用的是同一种编译器；clang-cl 忽略引擎的 `/GL`），静态 CRT，
  `-DCMAKE_SUPPRESS_REGENERATION=ON`。DLL 没有代码签名。
- zip 里的 `README.txt` 是 `vst/dist/README.txt`（`@VERSION@` / `@COMMIT@` 由 CI 替换），写给最终用户。
- **推 tag 就是公开发布二进制：代理推 tag 前必须先问所有者。** 本机仍可手动出包（上面的 Xcode universal 命令 + clang-cl 交叉编译，
  `ditto -c -k`，放 `build/dist/`），zip 不入库，也不要自行上传。

## 测试 / 验证

- CI 只跑不需要固件的测试（见"打包与发布"）。**引擎单元测试不需要固件**，改 `engine/` 后必须在本机跑一遍：
  ```bash
  cmake --build build/core --target dsp56kTestRunner -j
  ./build/core/dsp56300/source/dsp56kTestRunner/dsp56kTestRunner; echo $?   # 0 = 全部通过
  ```
  包含 Assembler / JIT / Interpreter / JIT Optimizer 四组测试，遇到第一个失败就退出。JIT 测试只覆盖本机
  架构，在 Apple Silicon 上可以 `-DCMAKE_OSX_ARCHITECTURES=x86_64` 交叉编译，再用 `arch -x86_64` 跑 x64 那一套。
- 端到端运行（`kernamp_render`、`kernamp_smoke`）**需要段文件（`kaos_probe --import <kaos.bin> <目录>` 从更新包生成）和 rig stream**，
  代理环境通常没有。没有这些数据时只能做编译检查，并如实说明未做运行验证。
- `rack_e2e` 只循环输入 WAV 的**第一秒**：仓库根目录的 `Guitar DI L.wav` 第一秒是数字静音，直接用会有 12 项"输出变化"检查失败
  （输出 −132 dBFS）。先截掉第一秒（从 1 s 开始取几秒）再用。
- 有数据时：
  `kernamp_render [-jit|-int] <segDir> <rig.stream> <input.wav> <outDir>`，
  看 stderr 的 `BOOT_PHASE / AMP_PHASE / TOTAL` ratio（>1.0x 表示快于实时）；
  用 `-int` 结果作为对照判断 JIT 改动是否改变了输出。
- **Python 工具**（`tools/`）可以只用固件更新包测试，不需要段文件。输出一律放到仓库外的目录：解包出的
  `X/*.xml` 不在 `.gitignore` 里，很容易被误提交。2026-11-18 用官方 **14.2.1.67566**（md5 与 README 一致）
  和 **14.2.2.68644** 两个更新包对比测试的结果：
  - `kaos_unpack.py`：两个版本都拆出 77 个组件，其中 68 个逐字节相同。不同的有 CPUV2/CPUV3 `profiler.bin`、
    `nanoboot.bin`、ESP 固件、`Versions.xml`、`buildinfo.xml`。`ProfMIDI.xml` 和 `F/init.kipr` 相同。
    组件名现在按帧结构解析（15 字节头 → 标签 → `0x00` → 名字）：以前是在头部里找可打印串，会把二进制头误当成名字
    （例如 14.2.1 的 `CPUV3/nanoboot.bin` 被命名为 `` `x:/ ``，14.2.2 的 `X/buildinfo.xml` 被命名为 `=.;'!`）。
  - `kipr2stream.py`：两个版本生成的 crunch.stream 完全相同（130 条消息 / 12326 字节）。
  - `extract_dsp_bootstrap.py`：按版本表自动识别 14.2.1 / 14.2.2，字数（790 / 1030）和加载地址（P:0x100）都要
    对上；都对不上时报错并以退出码 2 结束。两个版本的加载器**逐字节相同**，14.2.2 只是整体后移 +0x2A8
    （`CPUV2/profiler.bin` 正好增大了 0x2A8 字节，ARM 代码区基本是整体重新编译）。注意：这只是启动加载器，和引擎
    需要的 18 个段文件无关。
  - 需要能用 `pyexpat` 的 Python（`xml.etree` 依赖它）。某些 Homebrew Python 缺这个模块，会报
    `No module named expat`，换其他 Python 即可。
- 段文件校验：`md5sum -c dsp_segments/1421/MANIFEST.md5`（macOS 用 `md5 -r` 对比）。

## 研究记录：输出刺耳 / 几乎静音（2026-11-18 已解决）

**结论**（下面"排查经过"的内容按时间顺序保留，里面有些中间结论后来被推翻，以这里为准）：

1. **主因：引擎把 `move a,l:` / `move b,l:` 读成了原始值。** fork 为了"和解释器一致"，让长字传送不做缩放模式的
   移位和限幅（JIT 和解释器都这样改了）。固件的 biquad 在放大缩放模式（`bset #$b,sr`）下用 `l:` 保存双精度状态，
   状态因此少了一倍，滤波器全错，主输出低 40–70 dB。归一化以后听到的就是刺耳的运算残余。和上游 dsp56300
   （8b731966）合并后恢复正确语义，主输出：Crunch 箱体关 −75 → −28.5 dBFS，箱体开 −100 → −28.4，Pea V 6505 #2
   −90 → −21.6（Guitar DI −12 dB，解释器）。在合并后的引擎里单独把 `move a,l:` 改回原始读取，Crunch 又从 −22 掉到
   −50 dBFS，可见这一处是主因（只回退了 A；同时回退 A 和 B、以及上游其他修复各自的作用都没有单独测）。单独回退
   GT/LE 修复对电平没有影响。
2. **输入是两路 ADC**（slot 1 = slot 0 / 16），见"关键约定"。以前"输入 −6 dBFS 时塌陷"（A 线）和"箱体 / 金属音色
   电平异常"有一部分来自错误的输入喂法。扫描 slot 1 增益：只有 ÷16 时干声输出与输入严格线性（−40 到 0 dBFS 都是
   −18.9 dB）。
3. **JIT 比解释器低 1.1 dB**：原因是启动期链接器改写共享 RAM 里的代码，JIT 的代码缓存过期。在第 6000 帧左右清空
   一次已编译代码，或者从第 3000 帧以后才启用 JIT，结果都与解释器一致；在 rig 加载完成后才清空就太晚了，因为加载过程
   已经用过期代码算出了状态。现在的处理办法是 `jitAfterFrame = 8000`。引擎层面的正式修复（X/Y 写到已编译代码的
   bridged 地址时让对应块失效）还没做。
4. 测试工具（KemperCore）的 RX 回调以前会读到调用方缓冲区之外（解释器一次调用会跑完整个 DO 循环，启动链接器那个
   循环跑约 1800 帧），现已加边界检查。
5. 最终电平（正确的两路 ADC 输入，Guitar DI −12 dB）：Crunch 箱体关 / 开 −32.5 / −32.4 dBFS，Pea V 6505 #2
   −24.4 dBFS，干声 −54.4 dBFS。Crunch 的 JIT 与解释器逐位相同；x86_64 JIT（Rosetta）与 arm64 解释器也逐位相同。
6. 修复后的频谱：金属音色 6 kHz 以上能量约 0%（以前 10 kHz 以上占 56%），频谱质心约 200–650 Hz，输入加到 0 dB
   变化不大。300 Hz 正弦经 6505 #2 有明显的奇次谐波（H3 −15、H5 −20、H7 −14 dB），输入从 −30 到 0 dBFS 时输出
   电平几乎不变，说明功放级在正常失真。**还没有和真机做 A/B 对比**，音色（尤其是否偏暗）需要试听判断。
7. 遗留问题：
   - Pea V 6505 #2 在 JIT 下加载时仍和解释器有约 −43 dB 的残差（电平相同）。rig 加载完成后再启用 JIT 就逐位相同，
     说明 JIT 在这个 rig 的加载处理里还有别的分歧，`jitAfterFrame = 8000` 只解决了启动链接器那一处。
   - （2026-11-19 已解决：开关是 1538 `[EnableParam]`，见上文"箱体开关是 1538"。以下为当时的记录）箱体开关：VST 的 `kCabinet` 用的是 NRPN 1536，但它其实是 `Stack/Cabinet/Type`（0–3），开关是 1537
     `Stack/Cabinet/Enabled`。现在这两个参数追加到 rig 流后面都不改变输出（主音量 16256 有效），真机上可能由 ARM
     侧换箱体数据实现，还没查。

### 排查经过（历史记录）


README 里写的"箱体模拟只部分可用"，实测症状和排查进度如下（2026-11-18 起，出厂 Crunch 音色和
Profiling 2.0 音色都能复现）。

**症状**
- 箱体开时输出刺耳。按频段统计能量，10 kHz 以上：箱体关时 3.8%，**箱体开时 56%**，中低频几乎被清空。
- 用 300 Hz 正弦输入：箱体关时基波最强、谐波依次衰减；箱体开时最强分量是 21900 Hz（第 73 次谐波），
  基波低于 −40 dB。所有分量仍落在 300 Hz 的整数倍上，只是增益分布反过来了，也就是箱体的频率响应像被
  镜像了（f → fs/2 − f）。
- 箱体关（只有音箱头）的输出频谱正常，原作者和真机 A/B 验证过的也是这部分。临时的用法：用 NRPN 1536 = 0
  关掉内部箱体，在 DAW 里接箱体 IR。
- 个别高增益音色（如 Pea V 6505）在箱体关时主输出也几乎是静音（峰值约 −97 dBFS），听到的是被归一化放大的
  量化噪声。这个问题还没有单独查。

**已排除的方向（都有数据支持）**

| 嫌疑 | 结论与依据 |
|---|---|
| arm64 移植 / JIT | arm64 JIT、x86_64 JIT、解释器三者输出逐位相同 |
| 双核（Core1 没有模拟） | Core1 的程序里没有任何 `mac` / `mpy`，只负责 ESAI_1、S/PDIF、定时器和采样率检测，不参与音频计算 |
| 缩放模式（SR 的 S0/S1） | **尚未排除**。之前"开启 `noScale` 后输出不变"的测试是在 JIT 模式下做的，而 JIT 根本不检查 `g_noScale`，所以那次测试无效，需要用解释器重测 |
| 位反转寻址实现 | `agu.h` 的实现符合手册定义；关掉它（`aguBitreverse=false`）会改变输出，说明有代码在用它，但实现本身没错 |
| FFT 子程序（P:$2CE0，512 点基 2/4） | 用固件自己的准备函数（P:$2D79，在 L:$600 生成旋转因子）后单独调用，结果和 numpy 的误差约 1e-4。注意输入在 X/Y:$200，**输出在 X/Y:$400** |
| 箱体 FIR 系数 | P:$2CD3 的 FIR 从 Y:$3E98 读 510 个系数，频率响应是正常的箱体曲线（3 kHz 有峰、6 kHz 以上大幅衰减），箱体开关时完全一样 |
| FIR 输入数据 | 卷积用的线性缓冲区（X:$F2C 起）是平滑连续的信号，没有交替翻号 |

**重大修正（2026-11-18 晚些时候）：上面"频率响应被镜像"的结论是假象。** 测量了不做归一化的绝对电平以后发现，
**主输出几乎是静音的**：
- 用真实吉他干声（峰值 −6 dBFS、RMS −25 dBFS）测试，金属音色（Pea V 6505、Sold S+L+O 100、Hot Chili V5）的
  主输出（slot2）RMS 只有 **−91 到 −105 dBFS**；Soft Egg Clean 在 −18 dBFS 正弦输入下是 −110 dBFS。干声
  输出（slot0）正常。
- `render.cpp` 对每个 slot 单独做峰值归一化，等于把这种近乎静音的信号放大了 70 dB 以上，听到的是运算残余和
  量化噪声，所以刺耳，频谱也"像被镜像了"。**以后判断音质之前，先看绝对电平**（研究工具 `level_probe`）。
- 输入通道：只有 **RX slot 0 / 寄存器 RX0** 会影响输出。`KemperCore` 的 RX 回调把同一个采样写进了全部
  8 个 slot × 4 个寄存器，这会让干声输出变成多路叠加（大约高 16–25 dB），需要改成只写 slot0/RX0（尚未修改）。
- 主输出音量（NRPN 16256）是生效的，8192 → 16383 大约提高 12 dB，但开到最大仍然只有 −102 dBFS，所以信号
  是在音量级之前丢掉的。
- 有反常行为：用 −6 dBFS 正弦输入时，干声输出反而消失（−104 dBFS）；用 −18 dBFS 正弦输入时，静置越久主输出
  越低。推测存在某种会对输入做出反应的保护或门限机制，或者是时序 / 周期预算问题（`KemperCore` 的注释写着
  "cyclesPerSample = 2080"，换算是 96 kHz，需要核实真机的采样率配置）。
- 缩放模式：运行时统计显示只用到了"放大"（S1），而且只出现在 biquad 节点（P:$2092–$20CB、$21C1…）。
  用解释器**正确地**关掉缩放（必须直接设置 `dsp56k::g_noScale`）后，输出频谱明显改变，但这只说明缩放模式会
  影响结果，还不能说明它的实现有错。
- biquad 系数设计（P:$20F3 设计器和各类型子程序）经核对都是合理的滤波器，箱体开时只多出一个 72 Hz 高通。

**电平问题的进一步排查（同日）**
- **输入电平阈值**：输入单个时隙、300 Hz 正弦时，−40 到 −15 dBFS 范围内干声与输入成线性关系，主输出在
  约 −65 dBFS 饱和（音箱失真，正常）。**输入达到 −6 dBFS 及以上时，干声和主输出都会突然塌陷**（干声
  −104 dBFS）。真机不会这样，很可能是某处溢出 / 饱和的模拟有误。
- **金属音色几乎静音不是输入阈值造成的**：把吉他干声衰减 12 dB（峰值约 −18 dBFS）后，主输出仍然只有
  −95 到 −111 dBFS。
- **和 Profiling 2.0 格式无关**：14.2.1 固件自带的出厂金属音色（5150、6505、SLO100、BE100、Engl、Rectifier）
  也同样几乎静音，主输出 −90 到 −115 dBFS。
- **不是噪声门效果器造成的**：这些音色的 Stomp A 都是类型 58（Noise Gate 4:1，处于打开状态），但无论是追加
  单参数写入 6403 = 0，还是直接把加载参数块里的开关改成 0，电平都没有变化。
- 已确认正常的参数：Input Clean / Distorted Sense 都是 8192，噪声门强度为 0，主 / 监听音量为 8192，主输出
  音量生效。
- 用 Crunch 箱体关、−18 dBFS 正弦追踪各级缓冲区电平：第一级处理（X:$2364，由 P:$4F51 等写入）约 −35 dBFS，
  中间级约 −50 dBFS，输出块（X:$4C76F，由 P:$5AFC 原样复制）约 −73 dBFS，是逐级衰减的。
- 效果器槽参数块的布局：第 50–53 页对应 Stomp A–D，56 是 X，58 是 MOD，60 / 61 是 Delay / Reverb。每页第 0
  项是类型，第 3 项是开关。

**两条线的排查进展（带 PC 的写入追踪 + 区域电平对比）**
- **A：输入 −6 dBFS 时塌陷。** 对比输入 −18 和 −6 dBFS 两次运行，有一批前级缓冲区在 −6 时变成**全零**，
  包括输入软削波器（运行时代码 P:$4F2C–$4F52，就地处理 X:$2364 起的 512 个采样，`n6` = $200）、线性插值
  上采样器（P:$4AD0–$4B07，写 X:$2584）、调音器（音高检测器，P:$43F0–$45F0：72 个频带的滤波器组写
  Y:$3A90，峰值搜索后得到 `x:$1B62`，再经对数换算 `func_013f` 得到 `x:$1B63`，其余状态在 X:$1B5D–$1B80）。
  这些节点**收到的输入本身就已经是零**，所以塌陷发生在它们的上游，靠近 ESAI 接收端。PC 剖析显示，−6 dBFS
  时只是调音器里的若干代码块（$013F、$444A…$4558）不再执行，没有新增的代码路径，说明控制流没有变化，只是
  数据变成了零。下一步：找出存放原始 RX 采样的缓冲区（按数值精确匹配不可行，因为小数值会大量误匹配）。
  可以从 ESAI RX 中断向量对应的 ISR 入手，或者用独特的输入序列（比如线性斜坡）来做匹配。
- **B：金属音色几乎静音。** 不同音色的处理图布局不同，节点参数和状态区（X:$7xxx）的地址对不上，按地址比较
  会受干扰。可以确定的是，最终输出块 X:$4C76F（P:$5AEF 节点原样复制）中，6505 比 Crunch 箱体关低约
  17 dB，而 Crunch 箱体关本身就只有约 −74 dBFS。B 很可能和"全局电平偏低"同源，再叠加箱体 / 音色的衰减。
- **A 的结论：很可能不是 bug，而是输入电平校准问题。** ESAI 快速中断（P:$38/$39：`movep y:(r7)+,x:M_TX2`
  和 `movep x:M_RX0,y:(r7)+`）把原始 RX 采样存进共享内存 Y:$39001–$39BFF，−6 dBFS 时这里的数据完全正常。
  塌陷来自固件里一个**由输入包络控制的动态混合**：P:$55E9–$55FA 是包络跟随器（写 X:$2142）；P:$4FA1 把包络
  乘以 2；交叉淡化节点 P:$5607–$561E 对每个采样计算 k = 2 × x:(r6)，输出 x0·(1−k) 和 x1·k。等效下来
  k = 4 × 输入包络，所以输入峰值约 −6 dBFS 时 k 饱和，主路径被关掉，下游（削波器、调音器、上采样器……）
  全部变成零。这两个 2 倍是固件自己设计的，上采样器本身的增益也核对过，是正确的。推论：真机的模拟前端会把
  吉他信号缩放到 ADC 里更低的电平，所以**录音文件不能按原始电平直接喂进来**，需要先确定 Kemper ADC 的
  输入校准（真机的满量程对应多少输入电平）。
- **B：金属音色。** 在 −18 dBFS 正弦下，6505 #2 的输入级（包络 $5617 ≈ −23.6 dB、削波器 $4F51 ≈ −30 dB）
  和 Crunch 一样正常，所以 B 不是 A 的机制。按**写入者 PC** 比较（不受处理图布局影响），6505 独有的节点里：
  P:$221C 起的 biquad 级联（`bset #$b,sr` 放大模式，`#$40` = 0.5 配合 `a,x1` 实现大于 1 的反馈）输出约
  −90 dB，部分状态写入（$2248、$224C）全是零；P:$4137 全零；P:$4C0A 满幅饱和。**头号嫌疑仍是"放大"缩放
  模式的模拟**：缩放只出现在 biquad 节点里，而用解释器正确关闭缩放后输出明显改变。逐行对照手册目前没有找到
  确定的错误，需要一个可靠的参照，比如上游 dsp56300 的实现或手册原文，来核对缩放对寄存器间传送、舍入和
  限幅的具体影响。
- **Profiling 2.0 音色**：数据块和出厂音色不同（出厂是 4 个 524 字节的块；Profiling 2.0 是 553 字节和
  1921 / 2651 字节的块），但**并不是不兼容**。官方说明是 "MK1 以标准分辨率加载，需要 OS 14"，多出来的部分
  是 MK2 用的高分辨率数据。而且固件自带的 **50 个原生出厂音色全部同样几乎静音**（主输出 RMS −89 到
  −128 dBFS，用衰减 12 dB 后的真实干声测量），所以静音的根源在模拟器，与音色格式无关。
- **MK2**：MK2 / Stage 用的 DSP 程序和 MK1 **逐字节相同**（790 / 1030 字的启动加载器也一样）。两代机器共用同一块 DSP
  板和同一套 DSP 程序，区别只在 ARM 端，所以换用 MK2 固件不会改变模拟结果。
- 线索：ARM 固件里有 `updated f_dsp: ptcl=0x%06X, f_in=%dHz -> f_dsp=%dHz` 这样的日志字符串，说明真机的 DSP
  时钟（PLL / PCTL）是由 ARM 在运行时配置的，而模拟器用的是 PCTL 的复位值（$2B60C2）。目前看周期预算
  并不紧张，但这和真机的差异值得记下来。
- **与上游 dsp56300 的对比**（github.com/dsp56300/dsp56300；上游文件是 CRLF 换行，比较前要去掉 `\r`）：
  - 这个 fork 里没有 `g_aluShift`，所以是在上游 2026-08-19 的 "left-aligned ALU" 重构**之前**分叉的，大约在
    2026-08-17（0226e665）前后。之后上游对 `dsp56kEmu` 有 **206 个提交**，fork 都没有。
  - fork 相对分叉点改了 40 个文件、新增约 3500 行，其中大部分是诊断代码（`getenv` 开关和打印）；真正改变语义的
    大约几百行（EMA 取模、多重回绕、SM 饱和、Rep_Div、PCTL 解析、ESAI_1、DSP56720 外设、$30000 共享内存镜像、
    芯片 ID 等）。
  - 上游现在用 Motorola 官方模拟器 **sim56300** 的结果作为标准答案（`ccrGroundTruth`）。分叉之后、和本问题
    最相关的修复有：**65406f8f**（ADD / SUB / CMP 溢出从不设置 V，导致 LT / GE / GT 这类依赖 N⊕V 的条件判断
    出错）、**42611210**（逻辑运算后的 N 被前一条算术运算覆盖；放大模式下 E 位的掩码；NEG 溢出）、
    **56e2632d**（DO 循环结束时机）、**d26552ab**（放大模式下的限幅符号）、**fdd98fc5 / 8655350e**（AGU 取模
    边界）、**4858fd83**（外部存储器镜像）、**da2ff232**（JIT：DO 循环体修改 Mn / MR）。Kemper 的包络、限幅、
    削波代码大量使用 `tlt` / `tgt` / `iflt` / `blt`，高增益、强饱和的信号最容易产生溢出，所以这批 CCR 修复是
    "整体电平低、音色被扭曲"的头号嫌疑。
- **把上游的部分修复移植到解释器后，结果完全没变**：移植了 56e2632d（DO 循环结束时机）、42611210（延迟标志位
  不覆盖显式写入的标志、放大模式 E 掩码、NEG 溢出）、d26552ab（放大模式限幅符号）、fdd98fc5（AGU 有符号取模
  边界）、65406f8f 的 ADD / SUB / CMP 溢出标志。解释器模式下，Crunch 箱体开和 6505 #2 的主输出（−112.7 /
  −92.3 dBFS）连小数点后一位都没变，这一批可以排除。（这些修复只改了解释器，JIT 还没改，所以 JIT 单元测试里
  `sub()` 的 V 断言暂时不通过；该断言已按上游改成 V 置位。）
- **配置方向的排查也没有结果**：按 ProfMIDI.xml 给参数配上名字后，逐一检查了启动数据里所有音量、增益、灵敏度、
  输出源和电平相关的参数，值都合理（MainOutputSource = 9，DirectOutputSource = 2，Main / Monitor 音量
  8192 等）。追加 Volume0TunerEnable = 0、调音器关闭、TunerMute = 0、各种 Fixed* 固定效果器（噪声门、Pure
  Booster 等，原始启动数据里没有发送）的开关、静音、阈值后，主输出变化都不超过 ±0.2 dB。
- 运行时加载的代码（P:$4300 以后，不在任何段文件里）要用 `mem_dump P:<start>:<count>` 从运行中的内存导出
  再反汇编。
- 研究用的对比脚本：`compare_levels.py`（两次追踪逐区域对比电平和写入者 PC）。`sig_trace`、`node_probe`、
  `pc_profile` 都支持 `AMPDB` 设置输入幅度。DSP 程序是一张节点图（每个节点以 `debug` 字开头，从 `x:(r3)+` 读参数，
最后 `jmp (r5)` 跳到下一个节点）。计划用内存写钩子逐帧记录各地址的值，对比箱体开 / 关，找出第一个让
频谱变成镜像形状的节点。

**调试方法与踩过的坑**
- `g_memWriteHook` 只在解释器的 `DSP::memWrite` 里触发。JIT 即使打开 `memoryWritesCallCpp`，走的也是
  `Memory::dspWrite()`，**同样不会触发钩子**。要记录写入，必须用 `execInterpreter()` 驱动，并设置
  `irqInterpreter`，让中断处理程序也走解释器。
- `g_noScale`（`KemperCoreConfig::noScale`、`NOSCALE`）**只对解释器有效**。JIT 把缩放折算进了
  `transferSaturation24` 的移位里，不检查这个开关。很多诊断开关都有类似限制，用之前先确认它在当前执行模式下
  确实生效。
- DSP 按块处理音频（例如每 64 帧一块），大多数信号缓冲区每块只写一次，所以"每帧取一个值"看不到信号。要按
  "连续地址、写入次数相同"划分区域，再把写入流按时间顺序拼接起来还原信号。
- `DSP::execInterpreter()` 一次调用会执行完整个 `DO` 循环，所以按调用次数数出来的"指令数"偏小。要逐级对比
  中间结果，可以在 P 内存里打补丁插入 `rts`。
- `AGUWATCH` 等环境变量开关依赖 `g_dspFrameCount`，而这个计数器只有原作者的内部测试工具会更新，用
  `KemperCore` 驱动时它们不起作用。`PERIPHUNKLOG` 可用：它记录所有没被模拟的外设写入，目前只有初始化时的
  十几次。
- Release 版里 asmjit 的编码错误只打日志、不中断，会生成残缺的机器码，表现为卡死或乱码。遇到 JIT 异常时
  先用 Debug 版复现：会触发 `AsmJitErrorHandler` 的断言，并给出出错的指令。
- `lldb --batch` 在进程停下后不会执行后面的 `-o` 命令，崩溃时要执行的命令得用 `-k "bt"`。
- macOS 上崩溃的进程可能卡在 `UE` 状态（正在退出、不可中断），`kill` 不掉，CPU 占用为 0。这不代表程序
  卡死了，去 `~/Library/Logs/DiagnosticReports/` 看崩溃报告。
- 渲染输出的每个 slot 都单独做过峰值归一化：比较响度没有意义；采样值全是同一个数的整数倍，说明原始电平
  极低。
- 研究工具（PC 剖析、内存导出、FFT 探针、带开关的渲染器、分析脚本）和研究记录在维护者本机的 `research/`，**不在公开仓库里**
  （2026-12-07 起整个目录 `.gitignore`）。本文和代码注释里引用的 `research/...`（各种 `*_probe`、`rm_net/PROTOCOL.md` 等）都指这些本机文件；
  公开仓库里找不到是正常的。`core/KemperCore.cpp` 工作区里的 RXSLOTMASK / `debugFlushJit` 诊断代码标着 never commit：提交时去掉。

## 文档与代码不一致处（已知）

- `vst/KernAmp/config.h` 的 `PLUG_DOES_STATE_CHUNKS` 注释仍写 "v0: no params"，已过时（有主机参数，工程状态见上文"工程状态"）。
- `KemperCore.h` 头注释说 "No POSIX, no env-vars, no printf"，但 `KemperCore.cpp` 读取环境变量并有 `fprintf`。
- 代码引用了不在仓库中的东西：`vst/gen_nrpn_table.py`、`dsp/lod/<fw>/*.u32`、内部开发 harness。

## 提交规范

- 现有提交为 Conventional Commits 风格（如 `docs: ...`）。
- 小而聚焦的改动；贡献按 GPLv3 授权。
