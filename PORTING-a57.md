# OPPO A57 (16061 / MSM8940) 移植状态 —— ACK 7.3 / `7.3-test`

参考分支：本仓库 `lineage-22.1-k4.19`（Linux 4.19）与 `origin/lineage-22.1`（Linux 4.9）。
本文件记录"从哪来、做了什么、验证到什么程度、还差什么"，方便后续接着做。

> ⚠ **一句话结论**：能编过、能出刷机包，**没有上真机**。
> 和 R9s 一样，这是 mainline 平台层 + OPPO 板级，缺 vendor 栈
> （KGSL / ION / camera / QDSP6 音频路由），所以**还不能跑 Android 用户态**。

---

## 1. 已移植的内容

### 1.1 板级（新增）

| 文件 | 说明 |
| --- | --- |
| `arch/arm64/boot/dts/qcom/msm8937-oppo-a57.dtsi` | A57 公共板级 |
| `arch/arm64/boot/dts/qcom/msm8937-oppo-a57.dts` | HX8394F 面板派生 |
| `arch/arm64/boot/dts/qcom/Makefile` | `+= msm8937-oppo-a57.dtb` |

关键硬件参数（逐项对照 4.9/4.19 的 `oppo-msm8937/msm8937-mtp.dtsi`）：

| 项 | 值 | 来源 |
| --- | --- | --- |
| SoC / board | msm-id `<313 0>,<294 0>`，board-id `<8 0 16061>` | 4.9 `msm8940-pmi8950-mtp_16061.dts` |
| PMIC | PM8937 + PMI8950 | 同上 |
| 触摸 | Goodix GT5688 @ i2c_3 `0x5d`，IRQ GPIO65（下降沿），reset GPIO64 | 4.9 `msm8937-mtp.dtsi` |
| 触摸供电 | `touchpanel_vdd`（GPIO93 使能，2.8V）+ `pm8937_l6`（1.8V） | 4.19 `msm8937-regulator.dtsi` |
| 面板 | 720x1280 HX8394F / NT35521S（video 模式） | 4.9 `dsi-panel-oppo16061*` |
| 面板 GPIO | reset 60 / enable 48（5V ENP）/ bklight-en 63（-5V ENN）/ ldo-1p8 62 | 4.9 `msm8937-mtp.dtsi` |
| 背光 | TI LM3697 @ i2c_3 `0x36`，enable GPIO68，`led-sources=<2>`，11-bit | 同上 |
| 指纹 / Home | FPC1020，IRQ GPIO38，`vdd_io=pm8937_l6` | 同上 |
| 音量键 | GPIO127 / 128，active-low，`KEY_VOLUMEUP` / `KEY_VOLUMEDOWN` | 4.9 + 4.19 |
| SD 卡检测 | GPIO67，`bias-pull-up` | 4.9 `msm8937-pinctrl.dtsi` |
| devinfo 分压脚 | 20（上拉）/ 21（**bias-disable**）/ 22（上拉）/ 19（上拉）/ 90（上拉） | 同上，逐脚取值 |
| USB | ChipIdea HS + 28nm femtophy，`l2`/`l7`/`l13` 三条 supply | 见 §3.2 的说明 |
| ramoops | `0xb0000000`，8MiB，record/console/pmsg 各 2MiB，`max-reason=5` | 4.9 `msm8937.dtsi` |
| qseecom | `0x84a00000` + `0x1900000`（覆盖 mainline 的 0x85b00000/8MiB） | 4.9 `msm8937.dtsi` |

保留内存已核对**无重叠**（qseecom 结束 = smem 起始 = `0x86300000`，相邻不重叠；
framebuffer `0x90001000` 落在 `0x8e800000`–`0x92100000` 的空隙里）。

### 1.2 驱动

| 文件 | 说明 |
| --- | --- |
| `drivers/gpu/drm/panel/panel-oppo-a57-hx8394f.c` | BOE HX8394F，23 条 on + 3 条 off 序列 |
| `drivers/gpu/drm/panel/panel-oppo-a57-nt35521s.c` | BOE NT35521S，93 条 on + 2 条 off 序列 |
| `drivers/input/misc/fpc1020_tee.c` | FPC1020 指纹平台驱动（新） |
| `drivers/input/touchscreen/goodix.c` | 增加标准 `linux,keycodes` 支持 |

面板初始化序列**不是手抄的**：解析器读 vendor DTSI 的
`qcom,mdss-dsi-{on,off}-command` 二进制块（7 字节包头 + payload），
按包类型还原 —— vendor `0x05`（DCS short write 无参）用
`mipi_dsi_dcs_write()`，其余用 `mipi_dsi_dcs_write_buffer()`。
已用独立解析器逐包比对：HX8394F 26/26、NT35521S 95/95 **全部一致**，
包含字节、长度、延时的每一项；时序（porch/pixel clock）也一致。

### 1.3 配置与 CI

| 文件 | 说明 |
| --- | --- |
| `arch/arm64/configs/msm8937-oppo_defconfig` | A57 defconfig（以 R9s 为基线增补） |
| `arch/arm64/boot/Makefile` | `OPPO_VARIANT=a57` → 只拼 `msm8937-oppo-a57.dtb` |
| `ci/mkflashable.sh` | 机型集合/ids 文件名/产物前缀参数化；board-id 三 cell 全等匹配 |
| `.github/workflows/build-7.3.yml` | 新增 `device` 选择（r9s / a57）+ 逐项 CONFIG 断言 |

---

## 2. 验证到什么程度

### 2.1 GitHub Actions（全部在云端编译，本地不编译）

| run | 内容 | 结果 |
| --- | --- | --- |
| [50637555215](https://github.com/XuexGao/android_kernel_oppo_msm8937/actions/runs/50637555215) | A57 正常构建 @ `1a5cdfd06b` | ✅ SUCCESS |
| [50638125470](https://github.com/XuexGao/android_kernel_oppo_msm8937/actions/runs/50638125470) | R9s 回归构建 @ `1a5cdfd06b` | ✅ SUCCESS |
| [50629651372](https://github.com/XuexGao/android_kernel_oppo_msm8937/actions/runs/50629651372) | A57 + diag 模式 | ✅ SUCCESS |

A57 产物：`a57-android-7.3-7.3.0-g<sha>-<date>.zip`（约 18.8 MB），内含
`Image.gz-dtb`（1 个 dtb）、`msm8937-oppo-a57.dtb`、`msm8937-oppo-dtb-ids.txt`
（内容 `msm8937-oppo-a57.dtb 313 8 0 16061`）、以及 AnyKernel3 全套。

27 项 CONFIG 断言全过（平台时钟/pinctrl/interconnect/DRM/DSI 28nm PHY/MDP5/
两个 A57 面板/LM3697/TI LMU/led-backlight/Goodix/FPC1020/机型/文件系统/SELinux/dm-verity）。

### 2.2 静态与半静态验证

- `cpp` + `dtc` 编译 A57 DTS：**0 ERROR**，40.7 KiB
- 保留内存重叠检查：无重叠
- board-id 匹配器单元测试：11 个用例全过（含 `<16 0 16061>`、`<8 1 16061>`
  这两种"低位相同但板型/子类型不同"的误选场景，以及 2-cell 畸形属性）
- WSL 里用真实 kbuild 单独编译四个新/改文件（`W=1`）：全部 rc=0 且无警告
- `bash -n` / `yaml.safe_load` 通过

### 2.3 四轮独立审查

| 轮次 | 覆盖 | 查出并已修的问题 |
| --- | --- | --- |
| 1 | DTS 硬件取值、面板包一致性、FPC API | WCNSS 供电错误（会导致 WCNSS 起不来）、LM3697 缺 `ti,brightness-resolution`、`default-trigger` 属性名错、SD/CD 与 devinfo 引脚 bias 与 vendor 不符 |
| 2 | 面板驱动 API、defconfig、CI/打包脚本 | 面板 probe 把 `-ENODEV`（"没有这条供电"）当致命错误（会黑屏）、缺 `MIPI_DSI_MODE_LPM`、`drm_panel_remove` 与 devm 重复释放 |
| 3 | 真实 kbuild 编译、CI 端到端模拟 | `ci/mkflashable.sh` 的 `tr -d '\0'` 把 board-id 编码拍扁 → **R9sk 会被刷成 r9s 的 DTB** |
| 4 | 全量对抗式复查 + 真实编译 | board-id 仍只是低位后缀匹配（`<0x10 0 16061>` 会误选）→ 改为三 cell 全等；USB/DSI 供电注释出处错误 |

---

## 3. 已知差异与未覆盖项（重要）

### 3.1 触摸只做了"能用"，没有 vendor 私有增强

A57 走 **mainline 的 `goodix.c`**（它认 `goodix,gt5688`），
没有搬 4.9 的 `oppo_touchscreen` 私有栈。原因：那套 8 个文件 / 6000+ 行，
导出 `is_gesture_enable_for_lcd`、`lcd_wakeup_finger_protect`、
`touchkey_enabled` 等全局符号，其中 `touchkey_enabled` 与 R9s 的 Synaptics
驱动同名 —— 4.19 当初正是因为链接期 multiple definition 才把 A57 与 R9s
拆成两个 defconfig。7.3-test 用**一个** defconfig 服务两个机型，搬进来必然冲突。

已补：三个电容键的键值（`linux,keycodes = <KEY_MENU KEY_BACK KEY_HOMEPAGE>`，
对应 vendor 的 `button-type = <2 0x07>` 与 gt1x 的 bit0/1/2 = MENU/BACK/HOME）。

**未补**：双击唤醒 / 手势、手套模式、防误触、ESD 检查、finger-protect
这些 proc/sysfs 节点。它们不是开机/触摸/Home 键的硬依赖，
但要实现需要把私有接口逐个重写成 mainline 能接受的形式。

### 3.2 WCNSS（WiFi/BT）故意保持 disabled

mainline 的 `qcom,wcn3620` 在 `qcom_wcnss_iris.c` 里用
`devm_regulator_bulk_get()` 取**四个必需** supply，且带死电压：
`vddrfa = 1300000..1300000`、`vddpa = 3300000..3300000`。
PM8937 上可用的轨是 `l19`(1.225–1.35V) / `l9`(3.0–3.3V)，
范围对不上，`regulator_set_voltage()` 会被夹到 max 或返回 `-EINVAL`，
iris probe 直接失败。而 4.9/4.19 的 A57 板级里根本没有 WCNSS 的 regulator
覆盖。所以在拿到真机 dmesg 之前不臆造供电，`&wcnss` / `&wcnss_mem` 都保持 disabled。

### 3.3 两个背光设备（刻意取舍）

面板驱动自己注册了 DCS 背光（`0x51`），DTS 里另有 `led-backlight`
桥接 LM3697。于是 `/sys/class/backlight` 下会有两个设备：
一个走面板 DCS，一个走 LM3697 的 LED 电流。bring-up 阶段两种都留着以便对比；
真正做产品时要定下由谁统一控制。

### 3.4 USB 三条 supply 是按电压推定的

mainline 的 28nm femtophy 要求 `vdd` / `vdda1p8` / `vdda3p3`，而 vendor 4.9
那一套叫 `hsusb_vdd_dig` / `HSUSB_1p8` / `HSUSB_3p3` 且挂在老的
`qcom,hsusb-otg` 复合节点上。对应关系是按电压与用途推的：
`l2`(1.2V) / `l7`(1.8V) / `l13`(3.075V)。真机若 USB 起不来，
**第一件要核对的就是这三条**（看 dmesg 的 regulator 报错）。

### 3.5 framebuffer 地址 0x90001000 未在真机确认

vendor 4.9/4.19 的 `msm8937.dtsi` 里 `cont_splash_mem` 是
`0x90000000 + 0x1400000`，A57 的覆盖层没有改它。我们写的 `0x90001000`
落在该区间内，但这 0x1000 的偏移是沿用 mainline 的惯例。
**正常构建里这个节点是惰性的**（`FB_SIMPLE` 关闭、DRM 接管）；
只有 `-screen` / `-twrp` 诊断构建才会用它。如果那时屏幕画不出来，
优先核对这个 base。

### 3.6 其它未移植

- KGSL / ION / camera / QDSP6 音频路由（与 R9s 相同，属 vendor 栈范畴）
- `batterydata-oppo16061-*.dtsi`：A57 用 PMI8950 的 qpnp-fg，不接外挂 BQ27541，
  这些电池曲线本机不需要
- `ak4376` / `tfa98xx`：A57 的扬声器走 PM8937 内置 codec，没有这两颗
  （4.19 的 `oppo-a57.config` 里也是关闭/注释状态）

---

## 4. 怎么用

```bash
# GitHub Actions → Build 7.3 Kernel → Run workflow
#   device:    a57
#   defconfig: msm8937-oppo_defconfig
#   （可选）diag / screen / twrp 诊断模式
```

产物在 Actions 的 `out-7.3-a57` artifact 里。刷机包已按 board-id
`<8 0 16061>` 自动选 `msm8937-oppo-a57.dtb` 并替换 boot.img 的 dt 区
（CAF 的 ABL 从 dt 区取 DTB，不扫 kernel 尾部）。

刷完进 TWRP 读 `/sys/fs/pstore/dmesg-ramoops-0`（**不是** `-console-ramoops`）。
