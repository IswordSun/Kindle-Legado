# 组件来源与许可

Kindle-Legado 自有代码以 GNU AGPL 第 3 版（仅此版本，`AGPL-3.0-only`）发布，完整条款见仓库根目录的 `LICENSE`。2026 年 12 月 23 日公开的版本包含对原生排版、输入、设备会话和书源引擎的修改。第三方组件保留原有版权及许可。下表中的 `project/` 对应源码包内的项目根目录，外部依赖归档在构建时获取。

| 组件 | 本包采用的部分 | 许可文本和来源记录 |
| --- | --- | --- |
| 原生通用模块 | Kindle 微信读书原生实现的通用文字排版、字形、墨水屏刷新、输入、设备识别与会话恢复。来源提交为 `f1b5f429c245326f617254803ad0d1e962691847`，已结合本项目的修复整入 `project/native/core/` 和 `project/device/session/` | `AGPL-3.0.txt`。会话及机型的参考来源见 `project/native/core/licenses/koreader-reference.json`。 |
| Legado Tauri | 固定 `engineRevision` 的 `reader-core`，通过 Kindle 工作进程接入 C 界面 | `Fanhua-Legado-MIT.txt`。源码包包含原始归档、项目补丁与工作进程实现。[上游仓库](https://github.com/FanhuaAwA/legado) |
| Quick Chinese Transfer 0.2.17 | 手机进度换算使用的简体和繁体词典 | `Quick-Chinese-Transfer-Apache-2.0.txt`。源码包包含原词典与安卓版阅读的排除词来源说明。[上游词典](https://github.com/liuyueyi/quick-chinese-transfer/tree/0.2.17/transfer-core/src/main/resources/tc) |
| OpenCC 1.1.9 | 繁简转换使用的单字映射表，取首选项并去掉不变项 | Apache-2.0，见 `project/native/data/opencc-LICENSE.txt`。[原始字表](https://github.com/BYVoid/OpenCC/blob/ver.1.1.9/data/dictionary/TSCharacters.txt) |
| CC-CEDICT | 中英离线词典 | CC BY-SA 4.0，来源与加工说明见 `project/device/data/cedict-NOTICE.txt`。 |
| libmobi 0.12 | 独立的 `kindle-mobi` 进程将无 DRM 的流式 MOBI 和 AZW3 转为 EPUB。归档内附 miniz | `libmobi-LGPL-3.0.txt`、`GPL-3.0.txt`。源码包保留原始归档、构建参数和补丁。miniz 的原始声明在归档的 `src/miniz.c` 内。[libmobi 上游](https://github.com/bfabiszewski/libmobi/tree/v0.12) |
| MuPDF 1.28.7 | 独立的 `kindle-pages` 进程渲染 PDF、CBZ 和固定版式 EPUB，内置基准字体与 CJK 回退字体 | `MuPDF-AGPL-3.0.txt`。`MuPDF-*.txt` 同时记录所用字体、文本整形、HTML 解析、压缩和图像依赖的许可。源码包包含原始归档、补丁和两套 ABI 的构建参数。[MuPDF 上游](https://github.com/ArtifexSoftware/mupdf-downloads/releases/tag/1.28.7) |
| Cargo 依赖 | 两套 ARM 工作进程的 Rust 依赖，包括 QuickJS、SQLite 和用于替换规则的 fancy-regex 0.21.0 | `Rust-components.json` 列出 Cargo 声明、版本、目标、原始 `.crate` 的 SHA-256 和许可路径。`Rust-notices.txt` 汇集归档内的原始许可与声明。源码包附这些已锁定归档。 [fancy-regex 上游](https://github.com/fancy-regex/fancy-regex) |
| Rust 标准库 | 工作进程静态链接的 Rust 标准库 | `Rust-stdlib-COPYRIGHT.html` 来自构建所用 Rust 工具链，包含标准库及其组件的声明。Rust 版本见 `MANIFEST.json`。[Rust 许可说明](https://rust-lang.org/policies/licenses/) |
| Zig 运行时与 musl | 两套 ARM 程序的静态运行库 | `Zig-MIT.txt` 和 `musl-COPYRIGHT.txt` 均从构建所用 Zig 工具链复制。Zig 版本见 `MANIFEST.json`。[Zig 发行目录](https://ziglang.org/download/) |
| FreeType 2.14.3 | 静态库与构建头 | `freetype-FTL.txt`。源码包保存对应源码、实际链接的静态库和头文件。 |
| stb_image 2.30 | 原生阅读器和工作进程的 JPEG、PNG、GIF 解码 | `stb-image.txt` 与 `project/native/core/vendor/stb_image.h` 一同保留。[stb_image 上游](https://github.com/nothings/stb/blob/master/stb_image.h) |
| 霞鹜文楷 | 未改动的 Regular TTF | `fonts/LXGW-WenKai-OFL.txt`。源文件指纹在安装包清单。[字体上游](https://github.com/lxgw/LxgwWenKai) |
| 黑白 Noto Emoji | 用于评论和回复的 Unicode 表情 | `fonts/noto/NotoEmoji-OFL.txt`。安装包与源码包清单记录字库指纹。源码字库与原始许可证位于 `project/device/data/`。[字体上游](https://github.com/googlefonts/noto-emoji#monochrome-font) |
| 本地拼音数据 | 从 pinyin-data 和 jieba 词典生成的输入候选 | `pinyin-data-MIT.txt`、`jieba-MIT.txt`。源码包附 `pinyin-sources.json`、生成器和实际使用的生成头。 |
| liblinebreak 与 TeX 断词表 | EPUB 断行代码、Unicode 表和英文断词 | `liblinebreak.txt`、`Unicode-3.0.txt`、`tex-hyphen.tex`。库源码与生成表一并保存。 |

阿里巴巴普惠体 3.0 55 Regular 为个人安装可选项。启用时，`fonts/` 下包含未经修改的原始 TTF 和 `Alibaba-PuHuiTi-LEGAL.txt`。字体权利归原权利人，公开分发前请确认授权范围。[普惠体 3.0 法律声明](https://www.yuque.com/yiguang-wkqc2/hgpff0/nus9wiinq4aeiegy)

[阿里巴巴普惠体官方入口](https://www.alibabafonts.com/) · [GNU AGPL 3.0 文本](https://www.gnu.org/licenses/agpl-3.0.html)
