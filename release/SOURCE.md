# 构建输入与复现

## 从 Git 仓库构建

本地预览需要 Rust、Cargo、libclang、C 编译器、patch、pkg-config 和 FreeType。在仓库根目录执行 `bash scripts/build-worker.sh host` 和 `bash scripts/build-native.sh host`。

构建 Kindle 测试包还需要 Python 3、CMake、Zig 和 Rust 的两个 ARM 目标。项目已用 Rust 1.94.1 和 Zig 0.16.0 验证。以下命令从当前提交导出源码，首次构建需要联网获取依赖。

```sh
rustup target add armv7-unknown-linux-musleabi armv7-unknown-linux-musleabihf
build=$(bash scripts/build-test-artifacts.sh HEAD | tail -n 1)
python3 scripts/package-test.py --build "$build" --version 0.7.1-test.1
python3 scripts/package-test.py --verify dist/0.7.1-test.1/kindle-legado-0.7.1-test.1-install.zip
```

## 源码包目录

[0.7.1 发布页](https://github.com/IswordSun/Kindle-Legado/releases/tag/v0.7.1) 的 `kindle-legado-0.7.1-source.zip` 包含下述构建依赖。GitHub 自动生成的 Source code 仅含标签对应的仓库文件。

项目源码全部位于 `project/`。原生排版、屏幕驱动、输入和设备识别在 `project/native/core/`，启动和恢复脚本在 `project/device/session/`。两套 Kindle ARM ABI 都从这些路径构建。组件的原始许可证和来源见 `rebuild/COMPONENTS.md`。若单独指定启动器版本，`launcherRevision` 记录实际采用的提交。

`dependencies/legado-*.tar.gz` 是工作进程的固定 Rust 上游快照，`project/engine/` 存放工作进程和应用的补丁。`rebuild/Cargo.lock` 保存应用补丁后的构建锁文件。`dependencies/crates/` 的原始 crate 归档和索引均以这份锁文件为准。`rebuild/Rust-components.json` 列出参与构建的依赖、目标和许可证，`rebuild/Rust-resolution-crates.json` 列出 Cargo 解析工作区时额外读取的归档。两份清单都记录由锁文件校验过的 SHA-256。[Cargo 本地注册表](https://doc.rust-lang.org/cargo/reference/source-replacement.html#local-registry-sources)

`dependencies/libmobi-*.tar.gz` 保存 `kindle-mobi` 转换程序的完整上游源码。构建时应用 `project/engine/libmobi-reflow.patch` 并关闭加密模块。构建脚本还会复制 `project/engine/mobi_stream.h`。转换器按记录校验正文，分批释放已读取的映射页。对支持流式转换的 UTF-8 大书，旧 MOBI 按需扫描绝对位置链接，AZW3 在磁盘上分段重组超长章节和附加资源，按原始位置解析目录和链接，再分块写入 ZIP。安装包随附 LGPL 和 GPL 许可文本。[libmobi 上游](https://github.com/bfabiszewski/libmobi)

`dependencies/mupdf-*-source.tar.gz` 保存 PDF、CBZ 和固定版式 EPUB 解码器的上游源码。`project/scripts/build-pages.sh` 构建静态链接的 `kindle-pages`，注册 PDF 和漫画归档处理器，并用 MuPDF 的 XHTML、SVG 和图片组件渲染 EPUB 单页或双页。JavaScript 已关闭。`project/engine/mupdf-cbz.patch` 处理归档中的隐藏文件及数字文件名排序。两份 `mupdf-fixed-*.patch` 补充固定版式 EPUB 的 CSS 和图片固有尺寸处理。`project/engine/mupdf-epub-links.patch` 为 SVG 链接提供绘制区域。`project/engine/mupdf-epub-embedded-links.patch` 将嵌入 SVG 的链接和图片映射保留到 XHTML 布局完成。`project/engine/mupdf-coincident-edges.patch` 在同一次绘制中按填充规则合并重合边。安装包随附 MuPDF、字体、文本整形、HTML 解析、压缩和图像库的许可声明。[MuPDF 上游](https://github.com/ArtifexSoftware/mupdf)

普惠体 3.0 的原字体由本地打包者提供。清单若有 `menuFontSha256`，可从[阿里巴巴字体官网](https://www.alibabafonts.com/)取得简体中文 55 Regular 原版 TTF，打包时使用 `--menu-font /absolute/path/AlibabaPuHuiTi-3-55-Regular.ttf`。打包器会核对原文件和 `project/release/Alibaba-PuHuiTi-LEGAL.txt`，只在安装包中加入字体。

数字脚注的排版在 `project/native/core/reader/`。在线书源的脚注引用和定义由 `project/engine/footnotes.rs` 配对解析。

`dependencies/native/` 包含已校验的 FreeType 2.14.3 源码和实际链接的静态库、头文件与霞鹜文楷。重新编译静态库时，`project/scripts/build-native-deps.sh` 使用 ARM musl、`cortex_a9` 和 Release 模式，并禁用外部 zlib、bzip2、PNG、HarfBuzz 和 Brotli。

`rebuild/toolchain/` 保存准备发布产物时记录的 Zig、Rust 和 Cargo 版本，以及对应的 Zig 运行时、musl 和 Rust 标准库声明。Rust 声明来自同版本工具链的 `COPYRIGHT-library.html`。使用 rustup 准备发布构建时，可从同一工具链的 `rust-docs` 组件取得该文件。stb_image 的头文件和原许可在 `project/native/core/` 下保存。

## 重建安装目录

需要 Zig、Rust/Cargo、两套 ARMv7 musl 目标、libclang、GNU Make 4、bash、Python 3.12+、tar 和 patch。先用 `unzip` 解压源码包，以保留脚本的执行权限。以下命令从解压根目录运行，使用解压目录内独立的 Cargo 缓存。已装好工具链时，可以直接离线首次构建两套 ABI。

```sh
export KL_NATIVE_DEPS="$PWD/dependencies/native"
export LEGADO_BUILD_DIR="$PWD/project/.build"
export LEGADO_EXPECTED_CARGO_LOCK="$PWD/rebuild/Cargo.lock"
export CARGO_HOME="$PWD/.cargo"
export KL_STRIP_SYMBOLS=1
mkdir -p "$LEGADO_BUILD_DIR" "$CARGO_HOME"
cp rebuild/cargo-config.toml "$CARGO_HOME/config.toml"
cp dependencies/legado-*.tar.gz "$LEGADO_BUILD_DIR/"
if ls dependencies/libmobi-*.tar.gz >/dev/null 2>&1; then
    cp dependencies/libmobi-*.tar.gz "$LEGADO_BUILD_DIR/"
fi
if ls dependencies/mupdf-*-source.tar.gz >/dev/null 2>&1; then
    cp dependencies/mupdf-*-source.tar.gz "$LEGADO_BUILD_DIR/"
fi
bash project/scripts/build-native.sh kindlepw2
bash project/scripts/build-native.sh kindlehf
bash project/scripts/build-worker.sh armv7-unknown-linux-musleabi
bash project/scripts/build-worker.sh armv7-unknown-linux-musleabihf
```

构建 ARM 书源工作进程时，Rust 编译器会把源码、生成文件和 Cargo 注册表中的本地路径映射为固定路径。构建所用版本和锁文件指纹见 `MANIFEST.json`。[Rust 编译路径映射](https://doc.rust-lang.org/rustc/command-line-arguments.html#--remap-path-prefix-remap-source-paths-in-output)

`KL_STRIP_SYMBOLS=1` 使设备端 C 程序在链接时去除符号表和调试信息，并将构建机上的源码路径映射成固定路径。`package-test.py --require-stripped` 在生成安装包时校验两套 ABI 的 ELF 文件。

## 重建代码混淆版

使用 LLVM 21 的 `clang++`、`opt` 和 `llvm-config`，版本应与 Zig 使用的 LLVM 版本一致。在上述构建命令执行前设置 `KL_CODE_OBFUSCATION=1` 和 `LLVM_CONFIG=/实际路径/llvm-config`。混淆版使用本页对应版本的安装说明。构建会把云端书库和部分 WebDAV 设置函数里的条件跳转转换成间接跳转，并重排阅读器和工作进程的函数段。

运行产物在 `project/.build/device/`。`rebuild/` 另附本次使用的源码导出与打包脚本。各自的许可文本随源码和安装文件保留。设备上的书架、下载缓存和会话日志随本地使用生成。
