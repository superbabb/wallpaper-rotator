# WallpaperRotator (wpctl)

一个可配置的 Windows 壁纸轮换工具：从你指定的文件夹里按日期/顺序/随机选一张设为桌面壁纸，支持多显示器、填充方式、包含/排除规则，带一键启用与一键还原。免安装、无第三方运行时依赖（静态链接，仅依赖系统自带 DLL）。

## 特性

- **选定 / 排除文件夹**：`[include]` 多个目录（递归），`[exclude]` 支持通配符与目录前缀，排除优先。
- **按日期分配**：`mode=date` 让「一年中的第几天 ↔ 第几张」一一对应；另有 `sequence`（顺序不重复）、`shuffle`（洗牌不重复）。
- **下一张 / 不重复**：`shuffle` 与 `sequence` 维护一个持久化的「牌堆 + 游标」，保证遍历完所有图片之前绝不重复；GUI 有「下一张」按钮，命令行有 `wpctl next`。
- **一键启用 / 一键还原**：启用时记录当前壁纸作为备份，还原时换回并删除计划任务。
- **免安装 / 安装卸载**：双击即用；也可 `wpctl install` / `wpctl uninstall`。
- **多显示器 + 填充方式**：fill / fit / stretch / center / tile / span。

## 构建

需要 Windows 上的 Visual Studio（含 C++ 工具链）：

```bat
build.cmd
```

产物输出到 `bin\wpctl.exe`。

## 免安装用法

1. 双击 `wpctl.exe` 打开设置窗口。
2. 「包含文件夹」填壁纸目录（每行一个），点「添加文件夹…」可选目录。
3. 「排除规则」排除缩略图等（每行一个）。
4. 点「保存并启用」= 立即换壁纸 + 每天自动换。
5. 点「下一张」= 立刻跳到下一张（shuffle/sequence 模式，遍历完前不重复）。
6. 点「还原并停用」= 换回启用前的壁纸并停止自动换。

## 配置（wpctl.ini）

```ini
[general]
mode=date        ; date | sequence | shuffle
fit=fill         ; fill | fit | stretch | center | tile | span
extensions=jpg,jpeg,png,bmp

[include]
path=D:\Wallpapers\1920x1080
path=D:\Wallpapers\2560x1440

[exclude]
pattern=**\thumbnails\**     ; * 可跨目录层级
pattern=**\素材库\**
pattern=**\其他尺寸\**
pattern=**\_*
```

- `[include]`：每行一个 `path=`，目录递归扫描，也支持直接填单张图片路径。
- `[exclude]`：每行一个 `pattern=`；含 `*` 或 `?` 按通配符匹配整个路径，不含则按目录前缀排除。
- `[general]` 的 `extensions` 用逗号分隔（无需带点）。
- `mode` 三种：`date` 按日期固定映射；`sequence` 按文件名顺序遍历（不重复）；`shuffle` 洗牌遍历（不重复，走完一圈自动重新洗牌）。`sequence` / `shuffle` 的游标会持久化到 `wpctl.state`，改 include/exclude 导致图片集变化时会重建牌堆。

## 命令行

```
wpctl                     打开 GUI
wpctl status              查看配置 / 当天图片 / 任务状态
wpctl apply               立即按配置换壁纸
wpctl apply --dry-run     只预览今天会用哪张，不真正设置
wpctl next                下一张（shuffle/sequence，遍历完前不重复）
wpctl set <图片路径>       设置指定图片
wpctl get                 显示当前壁纸路径
wpctl enable              注册计划任务 + 立即应用
wpctl disable             删除计划任务（保留当前壁纸）
wpctl restore             还原备份壁纸并停用
wpctl install             安装到 %LOCALAPPDATA%\WallpaperRotator 并启用
wpctl uninstall           还原并卸载
wpctl <命令> --config <ini>  用指定配置文件运行
```

## 计划任务触发时机

登录后 30 秒 / 每天 00:05 / 解锁屏幕 —— 任一时刻自动换当天壁纸。

## 迁移到其他电脑

1. 把程序文件夹拷过去（免安装，无需装运行时）。
2. 改 `wpctl.ini` 的 `[include]` 路径为新电脑上的壁纸目录。
3. 双击 `wpctl.exe` → 「保存并启用」。

> 计划任务里记录的是 exe 的绝对路径，移动文件夹后请重新「保存并启用」。

## 注意事项

- 若本机装有 Bing Wallpaper 等每日换壁纸软件，会互相覆盖，建议先退出它们。
- 锁屏壁纸不受影响（Windows 锁屏不支持自定义幻灯片）。
- 还原功能依赖启用时记录的「备份壁纸」，启用前的那一张会被记录。
- 工具按目录/文件名过滤，不做图像内容识别。

## 许可

见 [LICENSE](LICENSE)。
