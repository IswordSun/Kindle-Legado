# Kindle-Legado · 开源阅读

通过 USB 或 Wi-Fi 把 TXT、EPUB、MOBI、AZW3、PDF、CBZ 等文件传到 Kindle，即可离线阅读。

Kindle-Legado 不内置或提供书源。自行导入 Legado 3.0 书源后，可以在线搜书、追更，提前下载章节和插图。

长按正文选中文字，即可划线、写笔记、查词或搜索全书。多台 Kindle 可通过 WebDAV 同步书架、进度、书签和笔记。

**安装前**请确认 Kindle 已越狱，并已安装 KUAL 或 SH_Integration / Scriptlets 文档启动器。

[安装与更新](release/INSTALL.md) · [在线升级](release/ONLINE-UPDATE.md) · [支持的格式](release/INSTALL.md#本地书格式与大小) · [书源兼容性](release/SOURCE-COMPATIBILITY.md) · [评论解析规则](docs/评论解析规则.md) · [源码构建](release/SOURCE.md)

[0.7.2 更新说明](release/CHANGELOG-0.7.2.md) · 0.7.1 及更早版本需先[手动升级](release/INSTALL.md#升级与回退)一次，之后可用「设置 → 在线升级」。

## 界面预览

《红楼梦》正文截自 Kindle Voyage 真机，其余截图来自 Paperwhite 2 和 3 固件模拟器，使用示例书籍和测试数据。点击图片可查看原图。

| 书架与分组置顶 | 《红楼梦》正文 | 字体与间距调节 |
| :---: | :---: | :---: |
| [![书架上方可继续阅读，下方显示置顶分组和单本书籍](docs/screenshots/shelf.png)](docs/screenshots/shelf.png) | [![Kindle Voyage 上的《红楼梦》第一回，繁体正文保留夹注标记](docs/screenshots/reader.png)](docs/screenshots/reader.png) | [![调整字号、字重、行距和页边距时可预览正文](docs/screenshots/typography.png)](docs/screenshots/typography.png) |

| 离线检查与一键补图 | 段评与章评 | 阅读统计 |
| :---: | :---: | :---: |
| [![图书详情列出缺图数量，可一键补齐](docs/screenshots/offline.png)](docs/screenshots/offline.png) | [![点击段落旁的气泡查看评论，顶部可进入本章评论](docs/screenshots/comments.png)](docs/screenshots/comments.png) | [![近半年阅读热力图和每月阅读时长](docs/screenshots/stats.png)](docs/screenshots/stats.png) |

## 许可

Copyright © 2026 IswordSun · [AGPL-3.0-only](LICENSE) · [第三方组件与许可](release/COMPONENTS.md)
