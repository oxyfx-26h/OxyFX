# OxyFX · 全局音效模块（ColorOS 16 / 一加 Ace 6 至尊版）

把 RawS Music 那套「播放器内音效」搬到系统层的骨架：**一个 AudioEffect（`libmyfx.so`）+ 给 `/odm/etc/audio_effects.xml` 做增量注入的 Magisk 模块**，14 个预设覆盖 QQ 音乐常见的调音风格。

> 状态说明（务必先看）
> - **v2.1.1（修复 v2.1.0 卡 0 秒）**：v2.1.0 虽然换成了 V3，但用的是无 `getInterfaceVersion` 声明的第三方 V3 头并动态链接平台 `effect-V3-ndk.so`；真机上 `queryEffect` 能返回名字，但 `createEffect` 卡死，播放器直接停在 0:00。v2.1.1 改为用 Android 16 冻结接口 **`--version=3` 自包含编译**（`IEffect::version=3`、`Flags` 无 V4 多出的 `notEligibleForSuspend` 字段、不依赖平台 `effect-V3-ndk.so` 的符号），`-Bsymbolic` 绑定本库符号；并清空构造函数里的文件/日志/锁操作，`createEffect` 只做纯内存构造，避免卡住 AudioFlinger 的 `createEffect_l()`。
> - **v2.1.0（根因修复：接口版本 V4→V3）**：Android 16 的 effect 服务只认冻结的 **`android.hardware.audio.effect-V3-ndk.so`**。此前 v1.5.x/v2.0.x 的 `libmyfx_aidl.so` 是用 Lineage-24（Android 17）的 V4 AIDL 头静态编译的：`IEffect=4`，且 V4 的 `Flags` 比 V3 多一个 `notEligibleForSuspend` 字段，binder 线格式和平台 V3 库对不上。结果就是 AudioFlinger 能看到 `OxyFX Global` 并 createEffect，但后续 open/setParameter/状态机全部对不上，链路静音或反复 create/remove。v2.1.0 改用 Android 16 V3 生成头重编，并动态链接平台 `android.hardware.audio.effect-V3-ndk.so`；日志恢复写到 logcat `OxyFXAidl`（同时尝试 `/data/vendor/audio/oxyfx_aidl.log` 等三个路径）。与 ColorOS 的 OReality / OplusAudioX / Oplus Spatializer **没有做替换或改写**，只是按平台 V3 契约挂到 music postprocess 链。
> - **v2.0.0（彻底重构 AIDL 效果库）**：不再继承 AOSP 的 `EffectImpl/EffectContext/EffectThread`（那套是 Lineage-24 / Android 17 的新版接口，且 `CommandId::START` 通知失败会直接不启线程、`setCommon` 还会 `LOG_ALWAYS_FATAL` 把效果服务整个打崩）。新库只实现 `BnEffect` 必需的 8 个方法，FMQ 由自己直接管理；`open()` 完成后即进入 `PROCESSING` 并启动轮询线程，不依赖 `START` 命令或事件标志唤醒；所有 `setParameter/getParameter` 均容错返回成功，避免 ColorOS 16 魔改框架里任何一次参数拒绝或状态判断把整条 postprocess 链判死。效果线程只做「读输入 FMQ → DSP → 写输出 FMQ → 写 status」，任何情况下都不会丢数据；预设热重载保留。
> - **v1.5.3（诊断 + 静音定位）**：真机确认 v1.5.1 仍静音、关闭模块即恢复；针对 effect 服务无法新建日志文件的问题，`post-fs-data.sh` 预先创建可写日志文件（`/data/misc/audio/oxyfx_aidl.log` 等），并在 `IEffect::open / command(START) / process / effectProcessImpl` 全链路写入调试记录（同时打 logcat tag `OxyFXAidl`，ERROR 级确保可见）。目的是确认 `open()` 参数（PCM 格式、帧数）、`createContext`、`command(START)`、FMQ 数据循环到底卡在哪一步。
> - **v1.5.1（修复静音）**：v1.5.0 真机日志确认 AIDL 路线已加载成功——`libmyfx_aidl.so` 出现在 effect 服务 maps，`AudioFlinger` 认出 `OxyFX Global` 并创建了效果；但效果处理线程等待事件标志时可能永远不返回，导致 FMQ 没有输出、整条音乐链静音（即使 preset=off 也没声）。本版把线程等待改为 **2 ms 超时轮询**，事件标志正常时仍即时响应，异常时也能继续处理音频；同时新增文件调试日志 `/data/misc/audio/oxyfx_aidl.log`（失败则 `/data/local/tmp/oxyfx_aidl.log`），记录 createEffect/context/preset/process 调用次数。`post-fs-data.sh` 改为只对实际被读取的 `/odm/etc/audio_effects_config.xml` 打补丁，不再动 `/vendor/etc/audio_effects_config.xml`。
> - **v1.5.0（AIDL 路线重写）**：真机诊断确认 ColorOS 16 / Android 16 的音频效果框架只走 AIDL（audioserver 完全不读旧 `/vendor/etc/audio_effects.xml`）。本版新增按 AIDL `IFactory/IEffect` C 符号约定编译的 `libmyfx_aidl.so`（导出 `createEffect/queryEffect/destroyEffect`，内置 `EffectImpl/EffectContext/EffectThread` 与原有 14 预设 DSP），`post-fs-data.sh` 改为向 `/odm/etc/audio_effects_config.xml` 追加 `oxyfx_aidl` 库、`oxyfx` effect 和注释外生效的 `<postprocess><stream type="music"><apply effect="oxyfx"/></stream></postprocess>`，再 bind 覆盖原配置；同时把库镜像进 `/vendor/lib64/soundfx`。不依赖元模块、不写系统分区。刷入后**必须整机重启**；用 WebUI 刷新或 `diag.sh` 看 `AIDL库=在位`、`libmyfx_aidl` 是否出现在 maps、`OxyFXAidl` logcat 是否出现。旧版 `libmyfx.so` 仍保留在包里但不再被新配置引用。
> - `src/myfx_dsp.c`（DSP 引擎 + 预设）、`src/myfx_effect.c`（AudioEffect HAL 胶水）已在 x86 主机 gcc 与 **aarch64 交叉编译 + qemu 运行**下验证（`src/test_host.c`、`src/test_effect.c`、`src/test_dlopen.c`，见 §5）。
> - `out/oxyfx-v1.4.2.zip` 是**可刷的 Magisk/KernelSU 模块包**（`module.prop` 在 zip 根目录），内含 `system/vendor/lib64/soundfx/libmyfx.so`（arm64，17 KB）。`out/oxyfx-src-v1.0.0.zip` 是源码包，**不能刷**。
> - 本环境没有 NDK，arm64 的 `.so` 是用 `aarch64-linux-gnu-gcc -nostdlib` 编出来的（`DT_NEEDED` 为空，libc/libm 符号在 audioserver 里 dlopen 时解析）；armeabi-v7a 那半没有编（Android 16 / 一加 Ace 6 至尊版是纯 64 位，不需要）。
> - v1.4.2：`post-fs-data.sh` 与 `diag.sh` 记录并打印启动版本号与启动时间（boot.log 每次开机截断重写，`boot module version=... at ...`），用于确认是否真正完成整机重启；诊断开头打印当前时间与 boot.log 文件时间，可直接对比判断“补丁是否本次开机才跑”。
> - v1.4.1：WebUI 诊断行显示已安装的模块版本号（`模块 version=...`），方便确认是否真的刷上并重启；`oxyfx.sh set` 对已存在的预设文件改为原地覆盖，不再每次点击都执行 `chmod/chown/chcon`（首次创建时才设置），避免点击切换时触发 ColorOS 安全警告。
> - v1.4.0：真机 diag 发现 ColorOS 原厂 `audio_effects.xml` 的整个 `<postprocess>` 段是被 `<!-- ... -->` 注释掉的，之前的 `<apply effect="oxyfx"/>` 被插进了注释里，完全未生效。`patcher.awk` 重写为带跨行注释状态机：忽略注释内容，只在注释外匹配；找不到生效的 `<postprocess>` 时，在 `</audio_effects_conf>` 前新增一个生效的 `<postprocess><stream type="music"><apply effect="oxyfx"/></stream></postprocess>`。
> - v1.3.1：交叉编译 fallback 生成的 libmyfx.so 补上 `DT_NEEDED libm.so / libc.so`（此前 `-nostdlib` 无依赖，bionic dlopen 时若 audioserver 全局命名空间没有 libm 会找不到 sinf/cosf/expf 等符号；同时用 `-fno-builtin-sinf/cosf` 去掉 sincosf 依赖）；WebUI 去掉 `touch /data/misc/audio/.oxyfx_w`（疑似触发 ColorOS「安全警告」弹窗），音效库状态改为依据 AudioFlinger 命中，挂载方式判定修正；新增 `diag.sh` 一键诊断。
> - v1.3.0：`libmyfx.so` 在 `process()` 中每 ~8192 帧（约 0.17 s）重读 `/data/misc/audio/oxyfx_preset` 并用 `myfx_set_preset()` 热切换，不再依赖 `killall audioserver`；`oxyfx.sh set` 去掉 killall，切换不再静音。WebUI 去掉 `su -c` 包装（ksu(sync) 本身已是 uid 0 / u:r:ksu:s0），状态刷新全部拆成无引号、无 `$()`、无管道的单条命令。
> - v1.2.3：录屏定位到 `su -c` 二次解析会吃掉带引号的片段（`tr -d '\r\n'`、`grep -v '^#'`），导致刷新时读预设为空、页面回弹到 vocal、`CONF=` 为空；刷新/校验命令改为完全不含引号的 `cat`/`tail -n 1`/`cat boot.log`。
> - v1.2.2：WebUI 的 exec 桥即使 uid=0 也可能处在受限 SELinux 域，切预设写 `/data/misc/audio` 会被拒；所有 WebUI 命令改为优先经 `su -c` 走 KernelSU su 域，诊断行显示当前域/su 域、可写性、AudioFlinger 命中数，并保留上一次切换的原始结果（DST/CONF/rc/输出）。
> - v1.2.1：WebUI 命令跑在管理器自己的 mount namespace，看不到 post-fs-data 在 init namespace 做的 bind，导致页面误报“未找到/未注入”（boot.log 实际是 bind mounted 成功）。状态检测改为同时读 `/proc/1/root/...` 与 boot.log，并增加 AudioFlinger 命中 oxyfx 的检查与 disable 提示。
> - v1.2.0：真机日志显示 overlayfs 挂载被内核拒绝（`Invalid argument`），改为**目录镜像 + bind**：把 `/vendor/lib64/soundfx` 拷到 `work/soundfx_dir`、加入 `libmyfx.so`、chcon `vendor_file` 后 bind 回原目录；WebUI 修正 XML 计数解析（之前 toybox grep 单文件不带冒号导致误报“未注入”）、增加诊断行（显示执行桥 API / UID / 最近错误）与切换失败回显；修复“当前”角标和文字重叠。
> - v1.1.1 `uninstall.sh`：卸载时先 umount 自挂载 bind 再清文件，**不用重启就已恢复原状**。
> - v1.1.0 起管理器模块卡片可点开 **WebUI**（`webroot/index.html`）直接点选 14 个预设；若管理器不支持 WebUI，卡片上的「执行」按钮（`action.sh`）每点一次换下一个预设。
> - 真机已刷入 v1.0.0 并验证脚本/XML 注入；v1.0.1 起**不依赖 KernelSU 元模块**：`post-fs-data.sh` 自己用 overlay 把 `libmyfx.so` 叠进 `/vendor/lib64/soundfx`（SukiSU LKM 默认没有元模块，模块的 `system/` 不会被挂载）。
> - 工程没有抄 RawS 的代码，是参照它的结构（链内 dry/wet、预读、参数表）重写的；预设名只是「风格定位」，参数是自研近似，不是 QQ 音乐的逆向参数。

---

## 1. 先说清楚「超线性」这件事

我在 RawS Music 仓库（`QFDY-GZC/RawS-Music`，main）里 grep 了 `超线性 / superlinear / 超线`，**一处都没有**；QQ 音乐音效里也没有叫「超线性」的档位。搜索结果里的「超线性」全部是**硬件术语**：「超线性扬声器（SLS, Super Linear Speaker）」，以及一加/OPPO 宣传里的「双超线性扬声器」。

所以有两种可能，需要你确认一下：

- 你指的是 RawS「音频效果」页里那一堆东西——`音频频谱`（可视化）、`音频信息`、`重采样`、`位深/采样率`、`独占输出`、`响度平衡` 等。这些属于**播放链路/显示项**，跟全局 AudioEffect 不是一回事：频谱/信息/重采样只能在播放器自己解码后的数据上做，系统级效果拿不到。
- 或者你说的是另一个 App（名字可能记岔了）。如果是，把截图或包名发我，我按那个再对。

**已经确认能纳入的是 QQ 音乐这些名字的音效**（见 §3），已经全部做成预设写进模块。

---

## 2. 模块做什么

### 2.1 注入方式（和 ViPER4Android / JamesDSP 同一流派，但更保守）

```
刷入模块 → post-fs-data.sh 启动时：
  1) 找到「真正生效」的那份配置：/odm/etc/audio_effects.xml（没有才回退 /vendor/etc）
  2) cp 到模块 work/ 目录，用 patcher.awk 做三处「插入」：
       <libraries> 里加 <library name="oxyfx" path="libmyfx.so"/>
       <effects>   里加 <effect name="oxyfx" library="oxyfx" uuid="7b3e9a12-..."/>
       <postprocess> 的 <stream type="music"> 里加 <apply effect="oxyfx"/>
     —— 原有条目（bundle、reverb、OReality、Dolby…）一条不动，不整份替换
  3) chcon 副本为 vendor_configs_file，再 mount -o bind 盖回原路径（/vendor 是只读 erofs，只能 bind）
  4) 把 preset.conf 的第一行写到 /data/misc/audio/oxyfx_preset（audioserver 可读）
  5) 把 libmyfx.so 放进 work/ 的 upper 目录，chcon 为 vendor_file，
     把 /vendor/lib64/soundfx 镜像到 work 并加入 libmyfx.so，bind 回原目录
     —— 不改磁盘，其余系统库仍从 lower 透出；重启/卸载模块即恢复原样
```

**关于元模块（v1.0.1）**：KernelSU 系（含 SukiSU LKM）新版把 `system/` 挂载拆给了 metamodule，不装元模块时模块里的 `system/vendor/...` 不会被映射到 `/vendor`（脚本仍会执行，所以 v1.0.0 出现「XML 注入成功但 libmyfx.so 不见了」）。v1.2.0 的 `post-fs-data.sh` 自己做目录镜像 + bind，不再依赖元模块；若以后装了 meta-overlayfs 等元模块，`/vendor/lib64/soundfx/libmyfx.so` 已存在时会自动跳过 overlay，不冲突。

要点：
- **不替换系统文件**，不动 HAL，不碰 SELinux policy；自挂载的副本会 `chcon` 成与系统一致的 `vendor_file` / `vendor_configs_file` 上下文。
- 新增的 library 用相对名 `libmyfx.so`（由 EffectsFactory 在 soundfx 目录里找）；若真机报找不到库，把 `patcher.awk` 的 `lib_line` 改成绝对路径 `/vendor/lib64/soundfx/libmyfx.so` 再试。
- `apply` 的先后顺序 = 在 `music` 流上的处理顺序；patcher 默认把我们的 apply 追加在最末。若发现 OReality 后于我们，想换顺序，直接调 `patcher.awk` 里插入位置即可（见 §6 的注意点）。

### 2.2 信号链（`myfx_dsp.c`，原地处理交错立体声 float）

```
preamp → 10 段 peaking EQ (31…16k) → 并行谐波低音（110Hz 以下取平方→去直流，补 2 次谐波，给小喇叭补下潜）
      → M/S：动态人声中置提升（1.2k–4.5k 带通 + 包络 gate，最多 +4 dB）+ 人声带侧声道衰减
      → 宽度：低频侧声道居中（单声道化低频侧声）、中高频侧声道 × width、一阶全通做漫散
      → 早期反射（6 抽头/声道，单声道发送，干声零延迟）
      → 4 线 FDN 混响（Hadamard 反馈、阻尼低通，`fdn_size` 控延迟长度、`fdn_damp` 控高频衰减）
      → 并行压缩（dens_mix / -18 dB / 3:1，提密度）
      → 峰值限幅（瞬时起控、80 ms 释放，ceiling 0.95；最后再硬钳一次防溢出）
```

- **dry 就在链内**：每帧的 L/R 先做 EQ/低音之后进 M/S，湿声（ER+FDN）是加回去的；`off` 预设直接 `return`，缓冲区逐字节不动（测试里用 `memcmp` 验过）。
- **没有任何动态分配/锁/系统调用**在 `process()` 里；delay 内存在 `myfx_create()` 预分配；`EFFECT_CMD_SET_CONFIG` 会按真实采样率重建实例。
- 与 RawS 的对应：RawS 的 `raw_fft_convolver`（drySample + wet×gain、预热后淡入）换成我们的「零延迟干声 + 早反射/FDN 加法」；RawS 的 `speaker_output_effect`（自适应 M/S、中心保护）对应这里的 vocal/width 段；RawS 末尾的 `auto_peak_limiter` 对应末级 peak limiter。**区别是：我们用 ES/FDN 而非卷积，CPU 更省、不需要 IR 文件，湿声更短，适合当全局常驻。**

### 2.3 14 个预设（`myfx_dsp.c` 的 `g_presets[]`）

| idx | id | 显示名 | 定位（自研近似） |
|---|---|---|---|
| 0 | `off` | 关闭 | 原样直通，逐样本不变 |
| 1 | `flat` | 原声 | 平直响应，只挂限幅防破音 |
| 2 | `bass` | 超重低音 | 低频 +6 dB 峰、-1.5 input trim、并行谐波低音 0.35 |
| 3 | `vocal` | 清澈人声 | 2.5–8k +2~2.5 dB、动态中置 +4 dB、人声带侧声 -3 dB |
| 4 | `panorama` | 全景环绕 | width 1.5、160 Hz 以下侧声居中、全通漫散 0.5、ER 0.28 + FDN 0.12 |
| 5 | `live` | 现场律动 | 临场感：ER 0.35 + FDN 0.24、vocal +2 dB、并行压缩 0.18 |
| 6 | `zen` | 臻享环绕 | 低频厚 + 宽声场 + 较长的厅堂混响 |
| 7 | `zenscene` | 臻境声场 | 高频通透、中频饱满、低频深邃的均衡取向 |
| 8 | `power` | 澎湃外放 | 谐波低音 0.45 + 3:1 并行压缩 0.35（小扬声器补密度） |
| 9 | `wide` | 宽敞环绕 | width 1.55、ER 0.38、FDN 0.30、size 0.78 |
| 10 | `hifisurround` | 模拟HiFi环绕 | 轻度加宽 1.3 + 通透高频，不夸张 |
| 11 | `hall` | 虚拟音乐厅 | 长 FDN 尾（size 0.88，damp 0.38）、width 1.25 |
| 12 | `wilderness` | VR旷野 | width 1.6、decor 0.55、FDN 0.36/size 0.92 |
| 13 | `liyin` | 3D丽音 | 中高频柔美 + 人声微润 + 中等空间 |

**关于 QQ 音乐**：QQ 音乐官方公开的 SUPER SOUND 四款是 **全景环绕、超重低音、清澈人声、现场律动**（介绍页原话分别为「加权改进 ATF + 立体声扩展」「频谱增强 + 滤波，凝实有力」「频谱分析增强，智能防破音，突出清澈明亮人声」「人头录音 + 虚拟音响，前置鲜活声场」）；其余若干名字（臻享环绕、臻境声场、澎湃外放、宽敞环绕、模拟HiFi环绕、虚拟音乐厅、VR旷野、3D丽音等）来自 QQ 音乐 DTS 联名时期的常见命名。所有参数都是按这些「听感描述」自己配的，**不是抓包/反编译 QQ 的结果**——它的具体曲线、压缩器阀值、卷积核是闭源且每版权限不同的。

### 2.4 在本机（ColorOS 16）上与 OReality 的关系

- 上一轮讲过：AudioFlinger 的链在 HAL 之前。所以无论我们的 apply 排在最前还是最后，**最终都会过 OReality → ADSP**。想让湿声不被 OReality 再空间化，做不到（除非用户态虚拟声卡那条路）。
- **别叠两个空间阶段**：播放器（RawS）在自己的 binaural 开启时会跳过 Panoramic/Surround/Width（源码注释：*it owns the spatial stage*）。同理：用 `panorama/wide/wilderness/hall` 这几个预设时，**建议在系统音效里把 OReality 切到「保真」或把「沉浸」关掉**；用 `bass/vocal/flat/off` 则无所谓，可保持 OReality。
- OReality 的「智能」会自动在预设间插值动态参数，可能与我们的 FDN 混响叠加后更“糊”；真机上以耳听为准，不行就固定「保真」。

---

## 3. 目录

```
oxyfx/
├── README.md
├── build.sh                    # NDK 交叉编译 + 打包（需 ANDROID_NDK_HOME）
├── module/                     # 解包后的 Magisk 模块树（zip 内容）
│   ├── module.prop
│   ├── post-fs-data.sh         # 找 XML → 打补丁 → bind mount → 写 preset
│   ├── patcher.awk             # 幂等、非破坏性的 audio_effects.xml 插入器
│   ├── preset.conf             # 默认预设（第一行非注释内容）
│   ├── oxyfx.sh                # 设备端：list / status / set <id> [重启 audioserver]
│   ├── uninstall.sh
│   ├── webroot/index.html             # 管理器 WebUI：14 预设点选 + 状态面板（KernelSU JS API）
│   ├── action.sh                      # 管理器「执行」按钮兜底：每点一次切下一个预设
│   └── system/vendor/lib64/soundfx/   # build.sh 会把 libmyfx.so 放这里
│       system/vendor/lib/soundfx/
├── src/
│   ├── myfx_dsp.h / myfx_dsp.c        # DSP 引擎 + 14 预设
│   ├── myfx_effect.c                  # AudioEffect HAL 入口（AELI）
│   ├── myfx_hal.h                     # AOSP audio_effect ABI 最小定义
│   ├── test_host.c                    # DSP 主机测试（块大小无关性/限幅/透传）
│   └── test_effect.c                  # HAL 胶水主机测试
├── build/                      # 主机 gcc 产物（test_host / test_effect）
└── out/                        # NDK 产物（arm64-v8a / armeabi-v7a .so、zip）
```

---

## 4. 构建、安装、使用

```bash
# 0) 直接拿成品刷：out/oxyfx-v1.4.2.zip（module.prop 在根目录，约 15 KB）
#    源码包 out/oxyfx-src-v1.0.0.zip 不是模块包，刷它会报
#    "Error code: 1 - Error: specified file not found in archive"（找不到 module.prop）

# 1) 主机验证（可选）
gcc -O2 -std=c11 -Wall -Wextra -Wno-override-init \
    -o build/test_host src/myfx_dsp.c src/test_host.c -lm && ./build/test_host
gcc -O2 -std=c11 -Wall -Wextra -Wno-override-init \
    -o build/test_effect src/myfx_effect.c src/myfx_dsp.c src/test_effect.c -lm && ./build/test_effect

# 2) 重新编译 + 打包
#    有 NDK：ANDROID_NDK_HOME=~/Android/Sdk/ndk/27.0.12077973 ./build.sh
#    没 NDK：apt-get install gcc-aarch64-linux-gnu libc6-dev-arm64-cross && ./build.sh
ANDROID_NDK_HOME=~/Android/Sdk/ndk/27.0.12077973 ./build.sh
#    → out/oxyfx-v1.4.2.zip（Magisk / KernelSU / APatch 可刷）
#    → module/system/vendor/lib64/soundfx/libmyfx.so（已装入）

# 3) 刷入并重启；设备端：
adb shell su -c 'sh /data/adb/modules/oxyfx/oxyfx.sh status'
cat /data/adb/modules/oxyfx/work/boot.log        # target=..., patched ok, done
dumpsys media.audio_flinger | grep -i -A3 oxyfx  # 应能看到 OxyFX Global 的描述符
sh /data/adb/modules/oxyfx/oxyfx.sh list
sh /data/adb/modules/oxyfx/oxyfx.sh set panorama # 切预设（会 killall audioserver）
```

> 切预设为什么重启 audioserver：`EFFECT_CMD_SET_PARAM` 只能由持有 `AudioEffect` 对象的进程调用（App 或 audioserver 内部）；shell 没法直接发。模块的预设文件在 `SET_CONFIG`（音频流重建时）读取，所以改完文件重启 audioserver 最稳。下一步做一个极简控制 App（Kotlin 的 `AudioEffect(uuid).setParameter(...)`）就能实时切，无需重启。

---

## 5. 已验证内容（x86 主机 gcc + aarch64/qemu）

- `test_host`：14 个预设 × 3 s 合成信号（55 Hz…12 kHz + 噪声）、**非均匀块长** `{64,111,256,1009,480}` 连续处理：无 NaN/Inf、无样本钳到 ±0.999、峰值全部 ≤ 0.95；各预设 RMS 相对输入（-18.99 dB）在 ±0.2 dB 内（`live`/`panorama` 略 -0.1）。
- `off` 预设 `memcmp` 与输入**逐字节一致**；运行时 `myfx_set_preset()` 连续切换 14 个预设均正常。
- `test_effect`：AELI 符号 `tag=0x41454c54 version=0x030000`；descriptor `flags=0x24`（POST_PROC | INSERT_LAST）、`api=0x20000`；SET_CONFIG / ENABLE / process(float) / SET_PARAM / GET_PARAM / process(int16) / DISABLE 未改缓冲区 / release 全过。
- aarch64 侧：同一份源码用 `aarch64-linux-gnu-gcc` 编出 `test_host_a64` / `test_effect_a64` 并在 `qemu-aarch64` 下跑通；另外 `src/test_dlopen.c` 用 `dlopen()` 加载**最终的 `libmyfx.so`**、`dlsym("AELI")`、走完 get_descriptor → create → SET_CONFIG → SET_PARAM → process → release，结果 `loaded: OxyFX Global flags=0x24 / process ok`。
- ELF 检查：`aarch64` 共享库，`SONAME=libmyfx.so`，**无 `DT_NEEDED`**（不依赖任何系统库文件，只用 audioserver 已加载的 libc/libm 符号），`PT_LOAD Align=0x4000`（16 KB 页对齐）。

## 6. 真机要核对/可能要改的地方

1. **`/odm/etc/audio_effects.xml` 的实际格式**：如果 ColorOS 16 的 `audio_effects.xml` 用的是老式 `audio_effects.conf` 或结构不是 2.0（`<library name=… path=…/>`），`patcher.awk` 的匹配要改。把 `cat /odm/etc/audio_effects.xml` 贴我，我按你的实际内容改。
2. **apply 的位置**：默认追加在 `<stream type="music">` 最后一个。如果发现我们的效果被 OReality 吃掉了高频细节，试着把 apply 挪到 `oreality` 那一行**之前**（在 patcher.awk 里换插入点）。
3. **音流路径**：`offload` / `direct` / `mmap` track 不会走软件效果链——遇到某 App 不生效先看 `dumpsys media.audio_flinger` 里它的 track type；必要时关掉该 App 的 offload / 高解析直通。
4. **SELinux**：audioserver 读 `/data/misc/audio/oxyfx_preset` 失败会把预设退回 `flat`（只会听到限幅，没有任何染色）。用 `dmesg | grep -i avc` 查 `oxyfx_preset` / `libmyfx.so` / `audio_effects.xml` 的拒绝。`boot.log` 里若出现 `chcon ... failed` 或 `overlay mount FAILED`，把这两行连同 `ls -Z /vendor/lib64/soundfx | head` 发我。
5. **32/64 位库**：模块两套都放了；`libmyfx.so` 的 16 KB 页对齐已加 `-Wl,-z,max-page-size=16384`（Android 15+ 真机要求）。
6. **自挂载日志**：`oxyfx.sh status` 会显示 `== lib mount ==`（`overlay ... /vendor/lib64/soundfx` 一行）和 `ls -lZ libmyfx.so` 的上下文；没有 overlay 行说明挂载失败，看 `boot.log` 的 `lib:` 开头几行。
7. **CPU**：全局常驻在 audioserver 里。预设越重（FDN size、decor、dens）开销越大；`flat/off` 最轻。真机可用 `top -H -p $(pidof audioserver)` 看 `FastMixer`/`Mixer` 线程负载。

## 7. 下一步（按优先级）

1. 真机 `boot.log` + `dumpsys` 先确认注入成功（第一步，别跳过）。
2. 把 `oxyfx_preset` 的读取从「流重建时」改成监听/或加一个最小控制 App（`AudioEffect` 的 `setParameter` 走 `EFFECT_CMD_SET_PARAM`，协议已实现，param id=0、值=int32 preset）。
3. 按真机听感调每个预设的 EQ/宽度（`g_presets[]` 表改起来是纯数据）。
4. 若确实需要「OReality 之后的干湿分离」，再做第二实例 ashmem 旁链（这版刻意没上，保持简单）。
5. 如果要做「超线性」那个你记的 App/功能，发我截图后再对。

---

许可：Apache-2.0（`src/myfx_hal.h` 中的 ABI 声明部分源自 AOSP 头文件，同样 Apache-2.0）。