# 字库范围与迭代检查

机身字库按实际字号与用途维护。控件只能显示它实际选用字体及回退链支持的字符；同一个字在其他字号存在，仍需补齐当前字号。

| 字库 | 字符契约 |
| --- | --- |
| `passport_numeric_40` | 只含 `0123456789%`，用于 Codex 百分比、亮度和音量数值。40 px、4 bpp，行高 44、基线 8，沿用 LVGL Montserrat 40 的字形和字距。 |
| `passport_quota` | 96 px，仅含 `-0123456789`，用于单窗口大字额度及待同步占位。 |
| `passport_hardware` | 12 px、4 bpp，仅含关于本机的中英文硬件表头、四行固定标签与容量；完整字符见 C 文件头 `--symbols`。来源为锁定 LVGL 9.5.0 的 `scripts/built_in_font/SourceHanSansSC-Normal.otf`，使用 `lv_font_conv 1.5.3` 按文件头参数生成，沿用本目录 `OFL.txt`。修改规格、文案或数值时检查此字号的字符覆盖，并运行 `make check-ui`。 |
| `passport_caption`、`passport_font`、`passport_heading`、`passport_game` | 字符清单、字号与生成参数见各 C 文件头；中英文固定文案按实际字体检查。 |
| `passport_radio` | 14 px、1 bpp，含 GB2312 的 6763 个汉字、常见中文标点及 ASCII。用于电台名称、位置和菜单；动态名称经 UTF-8 校验后检查有效字形，范围外名称显示明确的频道编号，位置显示所选城市。 |
| 内置 Montserrat 14/20/28 | 保留现有 ASCII 与图标范围，供用户资料、英文文案及符号使用。 |

新增或修改文字、动态文本格式、字号、图标和字体回退时：

1. 确认控件最终使用的字体，检查所有语言、状态与动态值范围。
2. 需要扩充 40 px 字符时，更新 `tools/generate_numeric_font.py` 中的 `CHARACTERS`，重新生成字库，并补充实际页面检查。其他裁剪字库按文件头参数补齐字符，保留来源许可。
3. 运行 `make check-ui`。它编译实际 `main.c`，逐个检查页面标签的有效字形，覆盖中英文设置、游戏、动态额度 0%–100%、单双窗口及两种布局，以及电台全部状态、城市和生僻字回退；缺字使检查失败。另有故意使用 U+10FFFF 的反向检查，验证缺字检测能够阻止构建。相同门禁还检查中英文界面文案；电台目录原名、未收录译名的外部地名及语言自身名称按来源保留，项目自有标题、菜单和状态必须切换语言。故意在中文界面放入 City Radio 的反向检查验证语言检查有效。
4. 查看受影响页面的原生截图，确认字形、数字宽度、基线和裁切。新增状态同时加入 `capture.c` 的检查场景。

`make build` 及仓库根目录的固件构建入口已包含 `make check-ui`。直接调用 `idf.py build` 只执行设备构建，刷机前需另跑 `make check-ui`。

## 重现 40 px 子集

使用固定版本 `lv_font_conv 1.5.3`，源字体来自固定 LVGL 9.5.0 组件的 `scripts/built_in_font/Montserrat-Medium.ttf`。生成器建立子集映射，并从同版本内置 `lv_font_montserrat_40.c` 复制原位图，消除 FreeType 版本带来的细微灰阶差异；保留原字距、行高和基线。输出为普通 C 文件，常规构建直接编译已提交产物。

```sh
npm install --prefix .agent/local/font-tools --no-audit --no-fund lv_font_conv@1.5.3
python3 tools/generate_numeric_font.py --converter .agent/local/font-tools/node_modules/.bin/lv_font_conv
python3 tools/generate_numeric_font.py --check --converter .agent/local/font-tools/node_modules/.bin/lv_font_conv
make check-ui
```

以上命令从项目目录执行，先通过 ESP-IDF 获取锁定的组件。`make check-ui` 复用该 LVGL 源码，主机环境需要 CMake、CTest 和 Apple Clang；可以用 `CMAKE=/path/to/cmake` 指定 CMake。

## 重现电台字库

同样固定 `lv_font_conv 1.5.3`，源字体为锁定 LVGL 9.5.0 的 `SourceHanSansSC-Normal.otf`，许可见 `OFL.txt`。字符集合由生成脚本计算；14 px、1 bpp、不压缩、不含字距表。扩充字符时同时更新动态名称的渲染检查。

```sh
python3 tools/generate_radio_font.py --converter .agent/local/font-tools/node_modules/.bin/lv_font_conv
python3 tools/generate_radio_font.py --check --converter .agent/local/font-tools/node_modules/.bin/lv_font_conv
make check-ui
```

`passport_font`（16 px）与 `passport_heading`（20 px）的 Regular 源字体为 Adobe Source Han Sans 2.005R，`OTF/SimplifiedChinese/SourceHanSansSC-Regular.otf`，SHA-256 `f1d8611151880c6c336aabeac4640ef434fa13cbfbf1ffe82d0a71b2a5637256`。生成参数与完整字符在各 C 文件头；本次为「通用」及「城市电台」标题补字，已有字符的位图与度量逐项核对一致。

电台设置列表与系统列表统一使用 16 px `passport_font`。v1.5.0 为城市和选项补入「京出北台圳城州市广成杭沙海跟退都」16 个字；原 347 个字符的位图、度量、20 px 行高及 5 px 基线核对一致。电台动态名称与播放状态继续使用 14 px `passport_radio`。选项增加时保留列表字号，通过滚动显示，并把全部焦点位置纳入 `make check-ui`。

实时数值设置的「自动保存 · 长按返回」「已保存」文案继续使用 `passport_caption`，显示值使用只含数字与百分号的 `passport_numeric_40`。新增检查覆盖亮度与各类音量的即时应用、自动保存、写入失败保留运行值、单次局部刷新和长按返回保留值。

v1.6.0 为 `passport_font` 与 `passport_heading` 各补「我收藏」三字，原 363／354 字的位图、度量、行高与基线逐字核对一致。收藏列表主行用 16 px 显示频率或收藏编号，副行用 14 px `passport_radio` 显示动态台名并检查有效字形；范围外台名采用编号及「网络电台」。收藏星标采用矢量绘制。新增固定提示复用完整 14 px 电台字库；空列表、10 个收藏的全部焦点、收藏切换、满额及错误提示均纳入中英文页面门禁。

收藏星标按电台名首行实际字形的可见中心定位，保留台名原字号；控件行高包含留白，图标坐标不按文字框顶边推算。原生检查比较实际渲染像素，覆盖中英文、长短台名与空心/实心星标，中心误差限制为半个像素。
