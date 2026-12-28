# OxyFX 全局音效

OxyFX 是面向 ColorOS / 一加手机的可卸载全局音效模块（Magisk / KernelSU / SukiSU），通过 Audio HAL 钩子把多来源音效与自研调音接入系统播放链路。模块可随时卸载，删除模块后自动回滚运行时挂载和临时文件，直接恢复原厂干净状态；模块不写入系统分区。

隐私与安全：[隐私政策](PRIVACY.md) · [安全策略](SECURITY.md)

## 下载与版本选择

前往 [Releases](https://github.com/oxyfx-26h/OxyFX/releases) 下载对应安装包：

- **天玑 / 联发科**：下载文件名带 `mtk` 的 zip（如 `oxyfx-<版本>-mtk.zip`）
- **骁龙 / 高通**：下载文件名带 `qti` 的 zip（如 `oxyfx-<版本>-qti.zip`）

在手机「设置 → 关于手机 → 处理器」确认平台；天玑版与骁龙版不要混刷。

## 功能概览

- 23 个自研调音预设（关闭单独作为原声直通）。
- 番茄音乐 14 个预设。
- QQ 音乐银河音效 / 达人音效列表（运行时从用户合法获取的资源加载）。
- RawS 音频效果叠加层：参量/图形均衡、低音/高音增强、自动限幅、低音增强、自适应响度补偿、混响等。
- SukiSU WebUI：预设热切换、收藏置顶、搜索、隐藏管理、壁纸/裁剪、流光轮廓、音效详情与音频效果调节。
- 设置：支持开关原声对比悬浮按钮，并保留手动/自动检查更新选项。
- 中文界面，默认纯黑 + 琉璃质感；界面和脚本与平台分支相互独立。

## 临时 root 使用

模块刷入并拿到临时 root 后：

1. 打开 OxyFX WebUI，进入「QQ音乐音效」页，拉到底部点「重新激活（临时 root，会短暂断音）」。
2. 等待提示“激活成功”后重新播放音乐即可。
3. 也可以在 root 终端执行 `su -c 'sh /data/adb/modules/oxyfx/oxyfx.sh activate'`。

每次重启或临时 root 失效后，重新获取 root 再执行一次即可，不需要重刷模块。

## 目录结构

- `aidl/`：天玑 AIDL 效果前端、`OxyFxHalHook.cpp`、骁龙 `OxyFxQtiHook.cpp`、QQ 引擎封装。
- `src/`：DSP 核心、预设、RawS 叠加层源码和宿主机测试。
- `module/`：模块基础文件、WebUI、post-fs/卸载/诊断脚本。
- `third_party/`：第三方许可与声明文本。
- `vendor_aidl_layer/`：AOSP AIDL/FMQ 支持层。

## 开源许可与第三方边界

本项目原创代码按 **Apache License 2.0** 开源，完整文本见 `LICENSE`，第三方署名见 `NOTICE`，完整许可范围见 **`开源声明.md`**。

- `src/raws/` 与 `src/raws_overlay.*` 中部分代码改编自 RawS-Music（Apache-2.0），保留 `third_party/RawS-Music/LICENSE` 与 `NOTICE`。
- AOSP AIDL/FMQ 层按 Apache-2.0 使用，许可见 `third_party/AOSP/LICENSE`。
