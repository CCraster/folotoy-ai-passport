<div align="center">

# Passport 口袋伙伴

*把 AI Passport 变成随身效率桌面伴侣：同屏监控 Codex + Gemini 双 AI 额度、双音色任务提醒、城市电台、六槽相册、像素动画、声控跑酷与 macOS 无线伴侣。*

[![FoloToy](https://img.shields.io/badge/FoloToy%20官网-玩法%20%232331-20e47c?style=for-the-badge)](https://ai-passport.folotoy.cn/plays/2331/)
[![Platform](https://img.shields.io/badge/ESP32--C3-ESP--IDF%205.5%20%2B%20LVGL-1f2937?style=for-the-badge)](#从源码构建固件)
[![macOS](https://img.shields.io/badge/macOS-Passport%20Sync-38bdf8?style=for-the-badge)](MAC-INSTALL.zh-CN.md)
[![License](https://img.shields.io/badge/Code-MIT-3b82f6?style=for-the-badge)](LICENSE)

[**下载固件与 Mac 伴侣**](https://github.com/CCraster/folotoy-ai-passport/releases) · [**Mac 安装指南**](MAC-INSTALL.zh-CN.md) · [**FoloToy 官网页**](https://ai-passport.folotoy.cn/plays/2331/) · [**在线电台演示**](https://craster.top/#passport)

<br>

<img src="docs/screenshots/01-cover.png" width="320" alt="Passport 口袋伙伴封面，展示 Codex 与 Gemini 同屏额度、城市电台和 Mac 状态栏实时余量">

</div>

---

## 功能

### Codex + Gemini 双 AI 额度与提醒

用 Passport Sync 与卡片蓝牙配对后，在额度页**短按确认**即可在详情版和大字版之间切换，卡片会记住上次选中的布局。

| 详情版 | 大字版 |
| --- | --- |
| 同屏展示 Codex 与 Gemini 的 `5h` / `7d` 剩余额度、进度条、含星期的重置时间，以及 Codex 重置卡数量与最近到期时间。 | 放大核心剩余百分比，同时保留双方进行中任务数、重置时间与底部导航。 |

- **双音色与双弹窗提醒**：任务完成时弹出绿色提示并播放清脆三音旋律；当对话等待你确认或做选择时，弹出橙色铃铛提示并播放 `D6` 清脆双敲叮叮声。可在「显示与声音 → 任务完成提示音」中开关、试听并调节音量。
- **单服务自动适配**：Mac 端与机身端均支持双向解耦，仅安装或启用 Codex 或 Gemini 其中一个时，自动切换为单服务全屏展示。
- **本机与远端任务统计**：除本机活跃会话外，还可在 Passport Sync 中配置只读 SSH 主机，同步统计远端开发机上的活跃任务与完成提醒。

<img src="docs/screenshots/02-ai-quota-device.png" width="420" alt="Codex 与 Gemini 详情版和大字版对比，以及任务完成与等待确认双提醒">

### 身份卡、六槽全屏相册与城市电台

- **身份卡**：在手机或电脑的配置网页里编辑头像与三段文字（名字、副标题、简介），支持拖动与缩放裁剪，保存后离线也能展示。
- **六槽全屏相册**：最多保存 **6 张照片**。在照片页短按确认循环换图，重启后自动回到上次选中的照片。
- **城市电台**：从「更多」菜单进入，联网后可自动定位或选择七座城市电台，显示实时音频频谱与频道信息；长按上键收藏常听频道（最多 **10 个收藏**），并支持独立电台音量、自动息屏与定时停止播放。

<img src="docs/screenshots/03-identity-radio.png" width="420" alt="身份卡、六槽全屏相册与城市电台实时频谱界面预览">

### 像素动画与喵喵快递

- **三套像素城市动画**：在动画页**短按确认**依次切换像素街角、林间公园和灯塔海湾；校时后背景会随本地时间自动切换白天、黄昏与夜晚光线，重启记住上次场景。顶部状态栏支持同步显示时间、月日、星期、连接状态与电量。
- **喵喵快递声控游戏**：从「更多」菜单进入，短声跳过矮箱和推车，拖长声音可在半空伸爪跨缝，落到雨棚可捡鱼干。首次教学完成后直接跑无尽夜市，每局有一次救援机会并记录最远距离。

<img src="docs/screenshots/04-scenes-game.png" width="420" alt="三套像素城市动画与喵喵快递声控游戏画面">

### Mac 伴侣应用 Passport Sync

Passport Sync 驻留在 macOS 菜单栏，即使卡片关闭或休眠，也能在 Mac 上独立刷新并实时查看本机与远端 SSH 的双 AI 额度与任务进度。

- **菜单栏自定义显示**：支持双行数值（同时显示 `5h% / 7d%`）、迷你进度条或仅图标三种样式。
- **点击展开毛玻璃详情浮窗**：直观展示 Codex 与 Gemini 卡片进度条、含星期的重置时间、重置卡、AI 点数与任务状态，点击外部或按 `Esc` 自动收起；右键点击图标可直达全部管理入口。
- **蓝牙 / Wi-Fi 无线固件更新与备份恢复**：无需反复插线即可无线升级固件（自动校验并重连），并支持一键导出与恢复身份卡、相册与设备设置。

<img src="docs/screenshots/05-mac-companion.png" width="420" alt="Mac 伴侣应用 Passport Sync 菜单栏与烟熏毛玻璃详情浮窗示意图">

以上画面由 `v1.8.7` 固件界面渲染与 `Passport Sync v1.6.10` 示例数据生成。头像、照片与额度数据均为示例。

### 中英文与设备管理

在机身「设置 → 通用 → 语言」或配置页「设备管理 → 设备语言」可切换中文与 English，重启后保留。开机音乐支持内置旋律与自定义乐谱上传试听。「关于本机」可查看固件版本、存储分区与相册占用。

## 下载与刷入

在 [v1.8.7 发布页](https://github.com/CCraster/folotoy-ai-passport/releases/tag/v1.8.7) 下载所需文件：

| 文件 | 用途 |
| --- | --- |
| `FoloToy-AI-Passport-full.bin` | AI Passport 完整固件，首次安装从地址 `0x0` 刷入 |
| `Passport-Firmware-OTA.bin` | 应用分区升级包，供已安装用户通过 Passport Sync 蓝牙 / Wi-Fi 无线更新 |
| `Passport-Sync-v1.6.10-macOS-arm64.zip` | 可选的 Apple 芯片 Mac 伴侣应用（macOS 13+，临时签名、未经 Apple 公证） |
| `SHA256SUMS` | 校验全部发布文件 |

首次刷入会替换当前玩法，已有设置与资料可能被覆盖，请先备份重要资料并妥善保留设备背面的原厂恢复二维码。用 Chrome 或 Edge 打开 [FoloToy 本地玩法安装工具](https://ai-passport.folotoy.cn/tools/web-flasher/)，选择 `FoloToy-AI-Passport-full.bin`，连接 USB 数据线按提示安装；使用 `esptool` 手动刷写时写入地址 `0x0`。若已有旧版 Passport 固件，建议先用备份功能导出资料，再通过 Passport Sync 无线更新 `Passport-Firmware-OTA.bin` 或重新刷入完整包后一键恢复。需要恢复默认玩法时，请参考 [FoloToy 原厂恢复说明](https://ai-passport.folotoy.cn/guides/restore-factory-firmware/)。

## 第一次使用

- 用上下键切换身份卡、相册、AI 额度、像素动画与「更多」（含喵喵快递与城市电台）。短按确认可在相册、额度布局与像素场景间循环切换。
- 长按确认进入设置。打开「连接 → 设备配置」后，同一局域网可扫码直达网页；卡片未联网时，先扫机身热点二维码加入热点，再扫网页二维码。
- 在配置页编辑身份资料、上传最多六张照片、调整开机音乐与备份资料；完成后长按确认退出设备配置。

## 安装 Mac 伴侣应用

Apple 芯片 Mac 可直接下载 `Passport-Sync-v1.6.10-macOS-arm64.zip` 解压安装（临时签名、未经 Apple 公证），也支持从源码构建。详细首次打开、蓝牙配对、双服务连接与无线更新步骤见 [Passport Sync 安装说明](MAC-INSTALL.zh-CN.md)。

## 从源码构建固件

激活 [ESP-IDF 5.5.3](https://docs.espressif.com/projects/esp-idf/en/v5.5.3/esp32c3/get-started/index.html)，在项目根目录运行 `make test` 和 `make build`（宿主测试需要 C 编译器和 Node.js）。合并完整镜像可在 `firmware/` 运行 `idf.py merge-bin -o build/FoloToy-AI-Passport-full.bin` 生成。

## 许可证与第三方致谢

- **源代码**：采用 [MIT License](LICENSE) 开源，欢迎自由学习、编译与二次开发。
- **原创素材**：原创像素动画、自定义旋律与宣传图版权归 **Craster** 所有；仅限随本项目体验与学习，商业复用需授权。
- **第三方许可**：[FoloToy BSP (MIT)](firmware/components/bsp/LICENSE)、[嵌入式字库 (OFL 1.1)](firmware/main/fonts/OFL.txt)。
- 界面截图由固件 LVGL 预览渲染生成，头像、照片与额度数据均为示例。
