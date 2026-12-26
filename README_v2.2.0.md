# OxyFX v2.2.0（ColorOS 16 / Android 16 AIDL V3）

## 这版换了什么（不再手写 BnEffect）
- 直接采用原厂同款架构：`AOSP EffectImpl`（状态机、工作线程、FMQ、事件标志）+ 平台 `android.hardware.audio.effect-V3-ndk.so` 提供的 `BnEffect`。
- 编译时引入平台 in-tree 才有的 `android/binder_shell.h`，让 `ICInterface::handleShellCommand` 占住虚表槽位，与 ColorOS/原厂 effect 库的虚表布局一致。此前动态链接平台库却缺这个槽位，会让 HAL 的虚调用整体错位一个方法，表现就是 `createEffect` 后卡死、播放器停在 0:00。
- 不再自己实现 `open/close/command/setParameter/getParameter` 状态机，避免 ColorOS 的私有行为把 postprocess 链判死。
- DSP 仍是原来的 `myfx_dsp.c`，预设仍从 `/data/misc/audio/oxyfx_preset` 热读取（每 16 个音频块检查一次），WebUI 切换方式不变。

## 安装
1. 在 SukiSU 中刷入 `oxyfx-v2.2.0.zip`，覆盖旧模块。
2. 重启手机。
3. 播放音乐确认有声音；打开 OxyFX WebUI 点选预设应立即生效。

## 无声音时抓诊断
```
su -c 'sh /data/adb/modules/oxyfx/diag.sh'
```
重点看：
- `== effect service maps ==`：HAL 进程是否加载了 `libmyfx_aidl.so`
- `== logcat OxyFXAidl ==`：应出现 `createEffect: constructing EffectImpl-based OxyFX`、`ctx: sr=... ch=2`、`dsp=...`
- `== audio_flinger oxyfx/effects ==`：是否出现 `OxyFX Global`

## 写入范围
- 不写 /system、/vendor、/odm 分区；音效库与 XML 均为内存 bind 挂载。
- 唯一持久化文件：`/data/misc/audio/oxyfx_preset`（当前预设字符串）。
