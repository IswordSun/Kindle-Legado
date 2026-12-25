# 书源兼容性

此表使用 Android Legado 和 Kindle 开发工作进程对同一组固定 HTTP 样本的回放结果。Android 参考提交为 `330e606c4d57e08adc056ff8ab7a4132c784da9a`。搜索比较书名、作者与作品网址。详情额外比较目录网址。目录比较章节标题、网址和顺序。正文比较各章段落，忽略每段首尾空白。请求按路径、查询串和顺序比较，忽略浏览器自动请求的站点图标。

共 **47** 个样本，**43** 项四个阶段均一致，**44** 项请求序列一致。请求数按 Kindle / Android 排列。

| 样本 | 搜索 | 详情 | 目录 | 正文 | HTTP 请求 |
| --- | --- | --- | --- | --- | --- |
| `HTML 回放` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `JSON 回放` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `legacy` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `xpath` | 仅 Kindle | 仅 Kindle | 仅 Kindle | 仅 Kindle | 有差异（5 / 1） |
| `gbk` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `xpath-explicit` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `html-pages` | 一致 | 一致 | 一致 | 一致 | 一致（8 / 8） |
| `json-pages` | 一致 | 一致 | 一致 | 一致 | 一致（8 / 8） |
| `js` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `json-empty` | 一致 | 一致 | 一致 | 均无结果 | 一致（5 / 5） |
| `limited-pages` | 一致 | 一致 | 一致 | 仅 Android | 有差异（5 / 6） |
| `webview` | 仅 Android | 仅 Android | 仅 Android | 仅 Android | 有差异（0 / 5） |
| `html-content-chain` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `html-content-fallback` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `html-content-interleave` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `legacy-list-chain` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `legacy-list-pages` | 一致 | 一致 | 一致 | 一致 | 一致（6 / 6） |
| `xpath-content-order` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `xpath-html` | 一致 | 一致 | 一致 | 一致 | 一致（7 / 7） |
| `regex-inline-html` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `regex-inline-json` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `regex-inline-first` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `regex-chapter-pages` | 一致 | 一致 | 一致 | 一致 | 一致（7 / 7） |
| `css-standard-body` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `css-standard-combine` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `css-standard-chain` | 一致 | 一致 | 一致 | 一致 | 一致（8 / 8） |
| `css-attribute-fallback` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `css-direct-text-nodes` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `css-text-data-nodes` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `xpath-direct-text-nodes` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `xpath-element-body` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `xpath-element-xhtml` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `xpath-combo-pages` | 一致 | 一致 | 一致 | 一致 | 一致（8 / 8） |
| `xpath-interleaved-toc` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `json-array-body` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `json-combined-body` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `json-paged-branches` | 一致 | 一致 | 一致 | 一致 | 一致（8 / 8） |
| `html-markup-body` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `json-markup-pages` | 一致 | 一致 | 一致 | 一致 | 一致（7 / 7） |
| `js-markup-body` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `js-after-css` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `js-after-xpath` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `js-after-jsonpath` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `js-source-variables` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `js-book-chapter-variables` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `detail-pattern-redirect` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |
| `detail-pattern-list` | 一致 | 一致 | 一致 | 一致 | 一致（5 / 5） |

## Android 未完成的样本

- `xpath`（`NoSuchElementException`）
- `json-empty`（`ContentEmptyException`）

## 网页属性与文字筛选

开发版支持以下 HTML 规则。搜索、详情、目录、正文和脚本查询都使用同一套筛选逻辑。

| 规则 | 结果 |
|---|---|
| `[property=og:novel:book_name]@content` | 取网页元数据里的书名，属性值可以带冒号。 |
| `[property~=category\|status\|update_time]@content` | 用正则匹配属性。详情的分类和简介按网页顺序保留多行。目录与封面网址取第一项。 |
| `span:contains(作者：)@text##^作者：##` | 找到包含“作者：”的元素，再去掉开头的标签。`:containsOwn` 只检查当前元素的直接文字。 |
| `li:matchesOwn(^第.+章)@text` | 对直接文字应用正则。`:matches` 也检查子元素文字。 |
| `@css:ul > li:gt(0):lt(4)@text` | 按同级元素的位置取第二至第四项，序号从 0 开始。`:eq(0)` 只取第一项。 |

未加引号的 `~=` 使用正则查找，带引号的 `[class~="book"]` 保留 CSS 的完整单词匹配。`$=` 仍表示匹配字面后缀。书源需要从多个候选词中匹配任意一个时，可用 `[property~=book_name|title]`。无效正则不会自动放宽匹配条件。[网页属性回放](../tests/attr_values_replay.py)

## 网页列表与行内取值

开发版保留普通 CSS 选择器中空格的层级含义。选中一条搜索结果或一个目录项后，字段规则可以匹配这一项本身及其内部元素。

| 规则 | 结果 |
|---|---|
| `tbody tr!0` | 选中表格正文里的行，跳过第一行。用 `h3 a@text` 和 `h3 a@href` 读取每行的书名与链接。 |
| `dd a` | 每个链接就是一个目录项。用 `a@text` 取章名，用 `a@href`、`tag.a@href` 或 `href` 取地址。 |
| `class.part@li a!0` | 先找到各个分组，再分别跳过每组的第一个链接。 |
| `class.item link` | 保留旧式多类名写法，匹配同时具有 `item` 和 `link` 两个类名的元素。 |

[本地回放](../tests/row_scope_replay.py)使用固定网页，覆盖搜索、详情、目录和正文。书源如有额外的登录或脚本要求，仍需单独验证。

## 详情与目录的取值范围

详情页同时展示多本书时，可以用 `ruleBookInfo.init` 先选出目标书的区域。开发版在读取书名、作者、简介、封面和目录地址前应用这个范围。目录规则 `ruleToc.init` 也支持指定 HTML 区域或 JSON 对象、数组。

| 初始化规则 | 读取方式 |
|---|---|
| `class.detail` | 只在带有 `detail` 类名的区域中查找 `h1@text`、`a.toc@href` 等字段，排除侧栏里的推荐书。 |
| `.summary&&.catalog` | 依次取简介区和目录区。区域重叠时，同一节点只保留一次。 |
| `@put:{category:"id.subject@text"}main` | 先从整页保存分类，再进入 `main`。只有 `@put` 时保留整页供后续字段使用。 |
| `data.book` 或 `$.data.book` | 先进入嵌套对象，再用 `$.title` 取书名。 |
| `data.items` | 选中目录数组后，`chapterList` 可用 `$[*]` 读取全部章节。 |

指定的 HTML 区域或 JSON 路径未命中时，开发版不会再从外层提取同名字段。网站有不同布局时，可以用 `.detail||main` 明确指定备用区域。[详情与目录回放](../tests/init_scope_replay.py)

## JSON 书源的相对路径

开发版支持在 JSON 规则中省略开头的 `$.`。搜索列表从响应根节点开始取值，书名、作者和链接从当前结果读取。详情页和目录如果配置了 `init`，后续路径从选中的对象或数组开始。

| 规则位置 | 写法 | 读取结果 |
|---|---|---|
| 搜索列表 | `data.books` | 展开书籍数组，每本书对应一条结果 |
| 搜索作者 | `author.name` | 优先读取同名键，找不到时读取 `author` 对象的 `name` |
| 目录列表 | `data[*].directory[*]` | 按顺序读取各卷的章节 |
| 正文 | `data[0].content` | 读取第一项的正文 |
| 下一页 | `links.next\|\|page.next` | 第一个路径没有匹配项时尝试第二个 |

如果键名和嵌套路径恰好相同，可以写 `$.author.name` 明确读取嵌套字段。脚本中的 `java.getElement('data.books')` 保留整个数组，`java.getElements('data.books')` 逐条返回书籍。网页规则仍按原有的 HTML 选择器处理。[本地回放](../tests/json_paths_replay.py)

## 书源搜索参数

例如，使用 `/Search/Index?searchKey={{key}}&searchPage={{page}}` 搜索 `C++` 的第 2 页，服务器会收到 `searchKey=C%2B%2B&searchPage=2`。详情、目录和章节链接里的同名参数也会保留。

开发版直接填写 `{{key}}` 和 `{{page}}`，含运算或函数的表达式仍由 JavaScript 处理。搜索词按网址、表单或 JSON 所需的格式写入，书名里的 `&`、引号和类似 `{page}` 的文字会保留。书源已写好的转义值和读者输入的文本分开处理。

旧式 `?q=searchKey&p=searchPage` 仍可用。如果旧版已经把整个查询字段存成 `{{key}}={{key}}` 或 `{{page}}={{page}}`，搜索时会分别还原为 `searchKey` 和 `searchPage` 参数，无需重新导入。兼容处理只作用于这些完整字段，不改写磁盘上的书源。[回放测试](../tests/search_template_replay.py)

## 书源链接与跳转

对于省略协议的链接，开发版会沿用来源网址的协议。例如在 HTTP 书源中搜索 `//example.org/find` 时使用 HTTP。如果服务器跳转到 HTTPS 页面，该页面返回的 `//example.org/book` 就使用 HTTPS。写明协议的地址保留原协议。

详情、封面、目录、章节及翻页链接按跳转后实际打开的页面定位。例如，详情页最终到了 `/shelf/42/detail`，目录地址 `../list` 就指向 `/shelf/list`。从规则中取出的链接支持 `&amp;`、`&#38;` 和 `&#x26;` 等参数分隔符，保留参数值里的 `%26` 和 `%3D`。分页时忽略 `javascript:` 占位链接。

没有下一章地址可供比对时，阅读器会结合原始章节地址和跳转后的首页地址识别续页。续页请求失败时，已下载的完整章节仍可离线阅读，首次下载的残缺内容不会写入缓存。旧版已经缓存的短缺章节可联网打开「目录 → 刷新本章」。[双站点回放](../tests/link_resolution_replay.py)

开发版在本书目录中找到当前章时，会从分页链接里排除其他章节，跳转后也会核对落点。相同路径下不同的查询参数或 POST 请求内容仍能区分续页。若目录缺失或找不到当前章，仍按原有的下一章地址和续页规则判断。旧缓存中已经混入其他章节时，请联网使用「目录 → 刷新本章」。[分页与离线下载回放](../tests/chapter_boundaries_replay.py)

## 页面只收到一部分

搜索、更新目录或下载正文时，如果看到「书源页面不完整，请重试」，可稍后重试。首次下载失败的章节不会计入离线缓存。刷新失败会保留原来的目录和正文，已经打开的章节仍可继续读。

普通请求和书源脚本请求整页时，遇到 HTTP 206 或附带 `Content-Range` 的 HTTP 200，阅读器会核对起止位置、总长度和实际收到的字节数。只有能确认覆盖整页的响应才会交给解析规则。书源主动发送 `Range` 时，按书源自己的分段规则处理。生成章节或目录网址的脚本遇到网络中断时，阅读器会停止本次刷新，避免把临时提示写入缓存。

如果站点把残文作为普通的完整页面返回，且没有可核对的范围信息，阅读器仍可能无法识别。旧缓存里已经缺字的章节可在联网后点「目录 → 刷新本章」。[不完整响应回放](../tests/partial_response_replay.py)

## 换源后接着读

单本和批量换源都优先跟随当前阅读位置。例如在备用源读到《海风》后换回原源，即使原源上次停在《来信》，也会从《海风》继续。两边的目录可以有插章或不同的章节序号。

- 章名重复时，会核对前后章，并从目标目录反向确认。找不到当前章或同名章无法区分时，单本换源会列出目录供选择，批量换源会跳过这本书。
- 章内按原文定位。只因排版变化而移动的字节位置不会覆盖原源的进度。读到新段落或主动回看前文后，会带着新的位置换源。只有两边的末章也能对应时才沿用读完标记。
- 目标章正文读取失败，或读取期间进度发生变化，都会停止本次切换。两端目录和目标章节都已缓存时，可以断网换回原书源。

见[换源与失败回退](../tests/source_switch_replay.py)和[往返换源与章内续读](../tests/source_return_replay.py)。

## 查看连载新章

书架刷新和正文里的「目录 → 更新目录」共用本机的新章记录。第一次取得目录时建立记录，以后按章节链接识别新增内容。插在旧章节之间的更新也会标出，只有顺序或标题变动的章节不会重复提醒。

- 书架封面显示新增未读章数。打开目录，折叠的分卷也会显示「新」。点「只看新章」可按原顺序查看所有更新，右侧显示卷名。点「取消筛选」回到完整目录，原先折叠的分卷保持折叠。
- 打开新章后，该章标记消失。预取、离线下载、全文查找和切换目录筛选都保留标记。读过全部新章后，「只看新章」自动隐藏。
- 关闭「参与整架刷新」后仍可在书内手动更新。刷新失败会保留上次的完整目录和标记。如果书源更换章节链接，旧章节也可能被识别为新增。

### 只下载新章

打开连载的「目录」，点「更新目录 → 只看新章 → 下载新章」。下载范围包括插入旧卷的新章。已经缓存且可读的章节会跳过。下载后仍保留「新」标记和原来的阅读位置。

在下载任务中可取消或重试。重新启动任务时，以本机最新目录中仍标为「新」的章节为准。暂停期间读过或移除的章节会跳过，新发现的章节会加入。下载完成后，在「只看新章」中点「检查缓存」可检查并补回缺失或损坏的新章正文。

只下载新章不会把中间缺失的旧章算作已下载。要补齐整本，点「取消筛选」再点「下载整本」。

### 找到可以离线读的章节

打开在线连载的「目录 → 已缓存」，就能看到这台 Kindle 上有可读正文的章节，包括折叠分卷里的章节。点「取消筛选」回到完整目录。筛选不会请求书源，也不会改变进度或未读标记。

长目录会分批检查，找到够显示一页的章节和下一页第一章后暂停。右上角显示「已检查」时，左侧是目前找到的章数，翻到后面会继续检查。这里只核对正文，插图可能仍需在图书详情里补齐。如果点开时缓存已失效，可以联网后点提示重试。

见[离线目录回放](../tests/offline_directory_replay.py)和[原生阅读事件测试](../tests/offline_resume_ui.c)。

### 恢复整本下载

从「下载任务」恢复整本下载时，会从第一章开始检查本机缓存。检查期间，已完成的章数可能暂时变小。已有且可读的正文会跳过，只向书源请求缺失或损坏的章节。检查途中可以取消，阅读位置和未读标记不变。

如果看到「空间不足，清理后重试」，请先腾出空间，再回到原处重试。目录或正文的校验记录损坏时，联网打开或重试下载会重新获取对应内容。没有校验记录的旧版缓存仍可离线读取。这类缓存只能检查基本格式，可能识别不了仍能正常显示的残缺文字。

用 WebDAV 同步书架和进度后，每台设备分别检查自己的离线正文。换到另一台 Kindle 时，要离线阅读仍需在这台设备上下载。

见[书架与目录更新回放](../tests/catalog_updates_replay.py)、[新章下载回放](../tests/download_updates_replay.py)、[整本恢复和跨设备回放](../tests/download_batches_replay.py)、[缓存损坏与写入失败回放](../tests/cache_integrity_replay.py)和[原生目录筛选测试](../tests/catalog_updates_ui.c)。

## 目录更新脚本

部分连载书源会定期更换目录地址。开发版在书架检查更新或在正文中刷新目录时，先运行一次 `ruleToc.preUpdateJs`。从详情页首次打开目录、读取缓存和请求后续分页都不会重复执行这个脚本。

- 如果只有目录换址，脚本可调用 `java.refreshTocUrl()` 重新读取书籍详情。
- 如果书籍详情页也已换址，脚本可调用 `java.reGetBook()`。阅读器在同一书源中用书名搜索，从第一页选取书名和作者都相同的第一条结果。如果详情页给出的书名或作者与搜索结果冲突，本次更新会停止。
- 这两个方法返回时，脚本可以立即读取 `book.bookUrl`、`book.tocUrl` 和新取得的变量。搜索直接跳转到详情页或详情与目录同页时，可以复用响应。一次脚本中反复调用同一种方法也只请求一次。搜索和详情等候网络响应的时间受网络超时限制，脚本本身仍有执行时限。
- 脚本也可以直接给 `book.tocUrl` 赋值或调用 `book.setTocUrl(url)`。相对地址以原目录地址为基准。阅读器忽略脚本返回值。
- 更新成功后，阅读器会在本机为正文脚本保留新地址和目录变量。书架、阅读进度和离线缓存沿用原来的标识。脚本报错、详情请求失败或目录分页中断时，已保存的完整目录和未读标记会保留，联网后可再次刷新。

[目录过期回放](../tests/toc_renewal_replay.py) · [作品换址与同页目录回放](../tests/toc_relocation_replay.py)

## 书源请求与响应编码

同一个站点可能要求用 GBK 发送关键词，却用 UTF-8 返回书名。开发版参照 Android 阅读的[请求参数处理](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/model/analyzeRule/AnalyzeUrl.kt#L333)和[响应解码](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/help/http/OkHttpUtils.kt#L79)，逐次判断返回内容的编码。

- 普通规则、`java.ajax` 和 `java.connect` 使用网址选项中的 `charset` 编码 GET 查询和普通 POST 表单。已转义的 GET 参数保留原字节。脚本的 JSON、Base64 字节及指定了 `Content-Type` 的请求体单独处理。脚本用 `java.encodeURI(文本, 字符集)` 编码单个值时，空格转成 `+`，原有的加号转成 `%2B`。
- 文本响应优先采用字节顺序标记（BOM）。没有 BOM 时，先用响应头声明的字符集解码整份响应。声明缺失、无法识别或解码出错时，再检查前 8 KiB 的 XML 编码声明或 HTML 头部的 `meta`。JSON 字符串、脚本和注释里的编码示例不参与判断。有非空 `type` 选项的二进制响应直接返回十六进制。
- 响应头和页面声明都无法解码时，依次尝试 UTF-8、请求指定的字符集和 GB18030。仍然失败时按首个可识别的声明保留能读的文字，缺少声明时用 UTF-8，坏字节显示为替换字符。如果多种编码都能无错解码，仍以响应头为先，可能出现乱码。

已经缓存的章节不会自动重下。遇到旧的乱码正文，可以联网打开目录，点「刷新本章」。[本地回放](../tests/source_charset_replay.py)覆盖混合编码、误标编码、脚本请求、刷新旧缓存和断网重开。

## 书源脚本接口

在 0.7.1 开发版中，HTML 搜索和目录规则可以先选中一组元素，再用脚本过滤或排序。假设每条搜索结果的书名在 `div.entry` 内，作者记录在父元素上，封面放在前一个同级元素中，可以这样写搜索规则。

```json
{
  "bookList": "class.entry@js:result.toArray().reverse()",
  "name": "@js:result.selectFirst('h4 a').text()",
  "author": "@js:result.parent().attr('data-author')",
  "coverUrl": "@js:result.previousElementSibling().selectFirst('img').attr('data-src')",
  "bookUrl": "@js:result.parent().attr('data-href')"
}
```

- 在 `bookList` 和 `chapterList` 的选择器后，`result` 是匹配到的元素集合，`src` 是页面原文。脚本直接返回这些元素时，字段可继续读取它们在原页面中的父元素和相邻元素。脚本改过的链接会保留，翻页规则仍读取原页面。
- 单条记录的字段直接以 `@js:` 开头时，`result` 是当前元素。要得到字符串可用 `String(result)`。若字段先执行 `@css:a@text` 再进入脚本，`result` 就是选中的文字。一个字段对元素的修改只在该字段内有效。
- 列表脚本也可以返回 JSON 对象数组，或拼接 HTML 后在 `</js>` 后继续写选择器。重新拼接的 HTML 只包含返回的内容，无法再访问未带回的父元素。返回原页面元素时按每次出现的 HTML 大小累计，超过 4 MiB 会中止本次处理。

[搜索和目录脚本回放](../tests/js_row_replay.py)

### 多步列表规则（0.7.2）

搜索的 `bookList` 和目录的 `chapterList` 都可以在脚本后继续筛选。比如目录页把章节放在隐藏区，在脚本中恢复区域名称后选出链接，倒序排列，再读取对应字段。

```json
{
  "chapterList": "<js>result.replace('hidden-list','list')</js>@css:#list a@js:result.toArray().reverse()",
  "chapterName": "@text",
  "chapterUrl": "@href",
  "nextTocUrl": "@css:.next@href"
}
```

`<js>…</js>` 后可以接 CSS、阅读的标签选择器或 JSONPath，末步也可用 XPath。`@js:` 会把余下内容作为脚本执行。脚本中的 `src` 始终是本页原始响应，`result` 是上一步的结果。JSONPath 选出的列表支持 `size()`、`toArray()` 和 `JSON.parse(result)`。同一文档的 Jsoup 节点即使经过排序，字段仍能读取父节点。跨文档拼接的元素只保留返回的 HTML。

目录的翻页链接取自原始响应或原来选定的范围。列表脚本报错时，书源测试会指出失败阶段，已缓存的完整目录仍可重开。[多步规则回放](../tests/list_chain_replay.py)

### Jsoup 元素与文档

脚本可以读取 `source.bookSourceUrl` 和 `source.bookSourceComment`。用 `org.jsoup.Jsoup.parse(html)` 单独解析页面后，可调用 `select`、`selectFirst`、`text`、`html`、`attr`，以及元素列表的 `size()`、`get(i)`、`first()` 和 `eq(i)`。

开发版支持对单个元素或一组匹配结果调用 `remove()`。下面的规则先选中正文，再移除其中的提示框和脚本。先前选中的正文也会随之更新。

```js
@js:
var doc = org.jsoup.Jsoup.parse(result);
var content = doc.select("article");
content.select(".notice, script, style").remove();
content.html()
```

0.7.1 开发版支持对解析出的单个元素或一组元素调用 `hasAttr(key)`、`attr(key, value)` 和 `removeAttr(key)`。例如，目录脚本可以从自定义属性还原链接。搜索和目录规则直接返回元素集合或由这些元素组成的数组时，后续字段可用 `@text`、`@href` 读取修改后的值。

```js
@js:
var links = org.jsoup.Jsoup.parse(result).select("li a[data-id]");
for (var i = 0; i < links.size(); i++) {
    var link = links.get(i);
    link.attr("href", "../read/" + link.attr("data-id") + ".html");
}
links
```

对 `org.jsoup.Jsoup.parse` 或 `parseBodyFragment` 解析的普通 HTML，可用 `parent()`、`parents()`、`children()`、`child(i)` 和 `siblingElements()` 查找关联元素。`elementSiblingIndex()` 从 0 开始，和 `previousElementSibling()`、`nextElementSibling()` 一样跳过文本与注释。集合的 `contains(node)` 按节点身份判断，能区分内容相同的两个元素。`rows.remove(i)` 只从集合中移除第 i 项，`rows.get(i).remove()` 则将对应节点从文档中移除。

如果目录只提供条目编号和标题，可按父元素的编号排序，再创建供 `@href` 和 `@text` 读取的链接。下面的例子适用于 `<li data-id="17"><span>第一章</span></li>` 这样的条目。

```js
@js:
var items = org.jsoup.Jsoup.parseBodyFragment(result).select("li span");
items.sort((a, b) => a.parent().attr("data-id") - b.parent().attr("data-id"));
var rows = new org.jsoup.select.Elements();
for (var item of items) {
    var link = new org.jsoup.nodes.Element("a");
    link.attr("href", "../read/" + item.parent().attr("data-id") + ".html");
    rows.add(link.text(item.text()));
}
rows
```

`doc.createElement("a")` 也能创建独立节点。`text(value)` 会替换节点原有的子内容，将传入值作为纯文本。每次解析都使用独立文档，原始响应、`java.getString()` 默认读取的页面和其他文档保持不变。普通字符串数组仍按 JSON 处理。单份输入及返回的节点列表各最多 4 MiB。同一次脚本执行中，按原文、节点、属性和新增文本估算，仍在使用的文档合计限额 16 MiB。暂不支持向原文档插入节点，也不支持通过 Jsoup 直接联网。[书源节点回放](../tests/js_dom_replay.py)

开发版对照上游[请求接口](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/help/JsExtensions.kt#L240)和[响应对象](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/help/http/StrResponse.kt)实现了常用方法。[脚本请求回放](../tests/script_http_replay.py)覆盖从搜索到离线重读的完整流程。

| 调用 | 行为 |
| --- | --- |
| `java.connect(spec, headers, timeout)` | 默认用 GET，支持在网址后附加 JSON 请求选项。额外请求头可以传对象或 JSON 字符串。超时以毫秒计，受脚本剩余时间限制。 |
| `java.get(url, headers)`、`java.head(url, headers)`、`java.post(url, body, headers)` | 返回响应对象。对普通变量名调用 `java.get(key)` 仍读取变量。只需文本时可用 `java.ajax(spec)`。 |
| `java.ajaxAll(specs)` | 在同一脚本时限内按输入顺序逐个请求，返回响应数组。收到 429 后停止发送后续请求。 |
| `r.url()`、`r.raw().request().url()` | 返回重定向后的最终网址字符串。仅兼容常用调用链，未提供完整的 OkHttp 对象。 |
| `r.body()`、`r.code()`、`r.message()`、`r.isSuccessful()`、`r.callTime()` | 分别返回正文、状态码、标准状态说明、是否为 2xx 和请求耗时（毫秒）。响应支持字符串方法，严格比较文本请用 `r.body()`。 |
| `r.header(name)`、`r.headers().values(name)`、`r.cookie(name)` | 响应头名称忽略大小写。可读取末项或全部同名值。受保护的 Cookie 不会经响应头或 Cookie 接口返回。 |

脚本可自行判断 404 等正常收到的 HTTP 响应。传输失败时脚本读到的状态码为 0。解析目录和正文时，若脚本请求超时、断流或响应体超过 4 MiB，刷新会报错并保留原缓存，避免把备用提示或不完整的正文当成新内容。搜索等可选探测仍可使用脚本的备用结果。

开发版的 Cookie 接口按当前书源隔离。上游的 [CookieStore](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/help/http/CookieStore.kt#L26) 区分整组设置与合并。Kindle 的[连续搜读回放](../tests/script_cookies_replay.py)同时检查脚本取值和服务器收到的请求。

| 调用 | 行为 |
| --- | --- |
| `cookie.setCookie(url, "a=1; b=2")` | 覆盖该网址下脚本可修改的 Cookie。传空字符串可清空。 |
| `cookie.replaceCookie(url, "a=3")` | 更新 `a`，保留 `b`。也可用 `cookie.setCookie(url, "a", "3")` 写入单个值。 |
| `cookie.getCookie(url)` | 读取当前网址匹配的可见字段。按名字读取可用 `cookie.getKey(url, "a")` 或 `java.getCookie(url, "a")`，缺失时返回空字符串。 |
| `cookie.removeCookie(url)` | 清除当前网址匹配的可见字段。传入第二个参数可指定字段名，`java.removeCookie` 同样适用。 |

普通请求和脚本请求各自接收服务器返回的 Cookie，脚本主动写入和清除会同时作用于两种请求。服务器设置的 Cookie 遵循域名、路径和到期时间，脚本不能读写 `HttpOnly` 字段。脚本主动写入的值限于指定主机，路径为 `/`，使用 HTTPS 地址写入的值仅随安全连接发送。

- `java.getWebViewUA()` 返回 Kindle 书源 HTTP 客户端的默认 User-Agent。需要执行网页 JavaScript 的 `webView` 规则仍待适配。
- `java.t2s()` 和 `java.s2t()` 复用已有的繁简转换词典，可用于生成搜索请求和转换规则读取的文本。[主机回放](../tests/source_replay.py)
- `java.getString()` 和 `java.getStringList()` 可读取 HTML、XPath 或 JSONPath。脚本接在选择器后时，`result` 是选中的字段，`src` 保留原文。搜索和目录列表按当前条目取值。`java.setContent(content, baseUrl)` 只在本次脚本内切换文档和链接基址。
- 对 HTML，`java.getElement()` 和 `java.getElements()` 都返回集合。可用 `.first()`、`.get(i)`、`.size()`、`.toArray()`，以及元素上的 `.text()`、`.ownText()`、`.attr()`、`.select()` 等只读方法。元素快照每次查询最多返回 4 MiB。只需文字时优先用 `java.getStringList()`。这些接口返回只读快照。需要移除节点时请单独调用 `org.jsoup.Jsoup.parse`。[上游取值接口](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/model/analyzeRule/AnalyzeRule.kt#L191)
- `java.toNumChapter("第十二章 远航")` 返回 `第12章`。如需保留章名，可在规则中写 `@js:result.replace(/第.+?章/, java.toNumChapter(result))`。[上游章号转换](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/help/JsExtensions.kt#L1094) · [脚本回放](../tests/js_selectors_replay.py)

### 书源请求参数

一些书源把详情页地址放在搜索结果链接的查询参数里，或者用书名、章节地址计算请求参数。开发版支持下列调用。解析网址和计算摘要都在本机完成。

| 脚本调用 | 行为 |
| --- | --- |
| `java.randomUUID()` | 返回随机 UUID v4，保留原有的 `java.uuid()`。 |
| `java.toURL(url, baseUrl)` | 解析绝对网址，或根据第二个参数解析相对网址。提供 `origin`、`host`、`pathname` 和 `searchParams`。主机名不含端口，来源地址保留非默认端口。 |
| `java.digestHex(text, name)`、`java.digestBase64Str(text, name)` | 计算 UTF-8 文本摘要，返回小写十六进制或不换行的标准 Base64。 |
| `java.HMacHex(text, name, key)`、`java.HMacBase64(text, name, key)` | 对 UTF-8 文本使用 UTF-8 密钥计算 HMAC，两种输出格式同上。 |

`searchParams.get("mediaurl")` 返回最后一个同名参数的值，缺少该键时返回 `null`。可用 `containsKey` 区分缺失值和空字符串。没有查询串时 `searchParams` 本身为 `null`。参数名保留网址中的写法，忽略不含等号的项。参数值只解码一次，`+` 还原为空格，`%2B` 还原为加号。

摘要支持 MD5、SHA-1、SHA-224、SHA-256、SHA-384、SHA-512。HMAC 名称需带 `Hmac` 前缀，如 `HmacSHA256`。名称忽略大小写和连字符。无效的相对网址或未知算法会抛出脚本错误。[本地回放](../tests/script_request_replay.py)核对实际请求和缓存保护，未覆盖所有 Java URL 和加密接口。

### 书源登录请求头

有些书源的脚本在搜索前取得登录凭据，后面的目录和正文请求需要携带相同字段。开发版按书源地址保存登录头，同一站点的不同书源各自维护一份。使用私有运行目录时，登录头在本次应用会话内可供多个工作进程读取，退出后清除。私有目录不可用时仅在当前工作进程内保留。

| 脚本调用 | 行为 |
| --- | --- |
| `source.putLoginHeader(value)` | 接受由字符串字段组成的对象或它的 JSON 文本。普通令牌字符串可原样读回，只有通过校验的 JSON 对象会自动加入请求。最多 16 KiB，非法字段和过大输入会保留原值。 |
| `source.getLoginHeader()`、`source.getLoginHeaderMap()` | 分别读回原文和字段对象。可用 `.get(key)` 和 `.containsKey(key)` 查询字段。 |
| `source.removeLoginHeader()` | 仅清除该书源的登录请求头。 |
| `source.putLoginInfo()`、`source.putLoginInfoMap()`、`source.getLoginInfo()`、`source.getLoginInfoMap()` | 登录表单字段保留在当前工作进程。可对有值的 `getLoginInfo()` 结果使用 `JSON.parse`。 |
| `source.removeLoginInfo()` | 仅清除该书源的登录表单字段。 |

解析网址和脚本改写完成后，只有协议、主机和有效端口均与书源地址相同的请求才会自动带上登录头。书源默认请求头、登录头和当前请求指定的字段依次生效，后者覆盖同名字段。脚本的 HTTP 请求也可指定单次覆盖值。章节标题图还需与章节页面同源。携带登录头的请求遇到跨源重定向会停止跟随，依赖跨站跳转的登录流程仍可能失败。

[登录请求头回放](../tests/login_headers_replay.py)用两个本地站点核对实际收到的字段。回放覆盖书源脚本主动写入登录头后的搜读流程，未覆盖需要 WebView、验证码或手工登录的站点。

### 书源登录检查

开发版在解析搜索结果、详情、目录和正文之前执行书源的 `loginCheckJs`。没有配置该脚本时沿用普通请求流程。脚本可以用 `result.body()`、`result.url()`、`result.code()` 读取返回内容、跳转后的地址和 HTTP 状态，还可读取响应头和脚本可见的 Cookie。

返回 `result` 会继续解析当前页面。返回 `java.connect(...)` 取得的响应时，后续解析使用该响应的地址、状态和正文。仍支持直接返回非空正文字符串。

脚本调用 `java.getStrResponse()` 或 `java.getStrResponse(null, null)` 时，应用会按原地址、方法和已编码的提交内容重发一次请求。单次请求指定的字段优先，其次取当前登录值，再用书源默认值。脚本清除登录信息后，同名字段恢复默认值，仅由登录提供的字段随之移除。应用不会自动循环重试。

重取页面沿用该书源的页面 Cookie，包括上一次响应刚设置的 `HttpOnly` 字段。脚本无法直接读取这些字段。`java.connect(...)` 等辅助请求单独接收服务器设置的 Cookie。关闭书源的 Cookie 复用后，同一次读取仍能完成重试，新的工作进程不会继承这次读取的 Cookie。[登录重试回放](../tests/login_retry_replay.py)

| 检测结果 | 含义 |
| --- | --- |
| 书源要求登录 | 请求返回 HTTP 401，检查脚本也未取得可用响应。 |
| 书源需要验证码 | 脚本调用了 `java.getVerificationCode`。当前版本不能弹出验证码输入框。 |
| 书源需要 WebView | 脚本调用了需要浏览器的接口。 |
| 书源登录检查失败 | 页面有响应，但检查脚本报错或没有交回可解析的响应。 |

这四类结果不会被批量清理自动选中。刷新章节时，只要其中一页登录检查失败，就保留上次成功保存的完整正文。此保护依赖书源脚本识别登录页。没有检查规则时，应用无法通用识别所有站点返回的登录提示。[搜读回放](../tests/login_response_replay.py) · [提示与清理判断](../tests/login_check_ui.c)

### 书源规则变量

在搜索、详情和目录的字段规则里，`@put` 可以保存当前结果中的值，后续字段用 `@get` 读取。HTML、XPath 和 JSONPath 使用各自的选择器。下面的搜索规则从同一条结果里取出书名和详情链接。

```json
{
  "name": ".name@text@put:{u:\"a.0@href\"}",
  "bookUrl": "@get:{u}"
}
```

JSON 详情页可以把 `init` 写成 `@put:{"tag":"$.kind"}$`，再用 `@get:{tag}` 读取分类。末尾的 `$` 指向原始 JSON 根节点，保留它可兼容 Android 阅读。变量值中的 `@js:`、`##` 等字符按原文保留。需要执行的脚本或替换规则应写在书源字段中。[上游变量解析](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/model/analyzeRule/AnalyzeRule.kt#L507-L540)

搜索变量按书源和作品链接暂存 5 分钟。若首次打开详情时作品编号缺失，可重新搜索再打开。成功取得书名后，目录可以继续读取该书的变量。每章单独保存本行变量，更新书源规则后旧值失效。每份变量最多 256 项，单值上限 64 KiB，搜索暂存文件和单本书变量文件各有 256 KiB 上限。超出容量的内容可能无法跨页面读取。[回放测试](../tests/rule_variables_replay.py)

### 脚本变量的作用范围

字段中的 `java.put(key, value)` 可以与 `@get:{key}` 配合使用。反过来，脚本也可以用 `java.get(key)` 读取 `@put` 保存的值。例如，下面两条规则分别放在搜索页的书名和详情链接字段中。

```json
{
  "name": "$.title@put:{raw:$.id}@js:java.put('bid',java.get('raw')); result",
  "bookUrl": "/books/@get:{bid}"
}
```

- 每条搜索结果单独保存变量。打开详情后，这些变量随该书传给目录。目录列表脚本可以补充整本书共用的信息。每条目录记录中提取的值只跟随对应的章节，正文脚本可以用 `chapter.getVariable('number')` 读取本章编号。
- `java.get` 优先读取当前字段和章节的值，再查作品和书源。阅读时 `java.get('bookName')`、`java.get('title')` 可读取传入的书名和章名。要明确读取作品或书源上的同名变量，可使用 `book.getVariable` 或 `source.get`。[上游取值顺序](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/model/analyzeRule/AnalyzeRule.kt#L853-L891)
- 目录所有页面成功后才更新目录提取的变量。每本书的章节变量记录合计上限为 2 MiB，单行序列化后的变量上限为 256 KiB，超过上限的记录可能无法用于正文。更新书源规则后需重新打开详情和刷新目录，才能重新提取变量。书源自己保存在 `source` 上的设置仍保留。[跨进程回放](../tests/script_bindings_replay.py)

### 书籍和章节字段

目录和正文脚本可读取当前书的 `book.name` 和 `book.author`。缺失的字段返回空字符串。正文脚本还可读取目录原名 `chapter.title`（同 `title`）、从 0 开始的目录序号 `chapter.index`、付费标记 `chapter.isVip` 和下一章地址 `nextChapterUrl`。末章用第一章地址作为翻页边界。繁简转换和正文页单独提取的标题不改变目录原名。[上游脚本字段](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/model/analyzeRule/AnalyzeRule.kt#L898-L909)

例如，把 `ruleContent.replaceRegex` 设为 `##^{{chapter.title}}` 可清除正文开头重复的章名。各页拼接后才展开模板并执行整章替换，插入的书名和章名仍按正则表达式解释。含有括号等特殊字符的标题需要由书源规则转义。模板执行失败会保留已缓存的旧正文。升级前已经缓存的章节需刷新正文才会使用新规则。[上游整章替换](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/model/webBook/BookContent.kt#L170-L175) · [回放测试](../tests/script_context_replay.py)

### 书源脚本的日期与时区

开发版按照 Android 阅读的[时间接口](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/help/JsExtensions.kt#L735-L749)解析时间戳和时区偏移，两个参数的单位都是毫秒。接口返回秒数时，先乘以 `1000`。时间戳也可以是数字字符串或 JavaScript 的 `Date` 对象。

| 调用 | 显示结果 |
|---|---|
| `java.timeFormat(1709226000123)` | 设备时区为 UTC+8 时显示 `2024/03/01 01:00` |
| `java.timeFormatUTC(1709226000123, "yyyy-MM-dd HH:mm:ss.SSS", 8)` | `2024-02-29 17:00:00.131`，仅偏移 8 毫秒 |
| `java.timeFormatUTC(1709226000123, "yyyy-MM-dd HH:mm:ss.SSS", 28800000)` | `2024-03-01 01:00:00.123`，偏移 8 小时 |

支持常用年月日、时分秒、小数秒、中文月份与星期、上午下午、时区和单引号包围的文字。保留 Kindle 版省略格式时的默认写法 `yyyy-MM-dd'T'HH:mm:ss`。不支持的格式字母、未闭合的引号和超出范围的日期会返回空字符串。完整格式范围以[实现](../engine/script_dates.rs)和[回放](../tests/script_dates_replay.py)为准。

### 书源脚本的字节转换与 AES

开发版支持 `java.createSymmetricCrypto(transformation, key, iv)` 的常用 AES 调用。对照上游[脚本接口](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/help/JsEncodeUtils.kt)和[字符串输入判断](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/help/crypto/SymmetricCryptoAndroid.kt)，[回放测试](../tests/script_aes_replay.py)用固定样本检查请求和响应两端。

| 接口 | 已支持的行为 |
| --- | --- |
| `createSymmetricCrypto` | AES 密钥为 16、24 或 32 字节。CBC 需要 16 字节的 IV，ECB 无需 IV。支持 PKCS5Padding、PKCS7Padding、ZeroPadding 和 NoPadding。单写 `AES` 按 ECB 与 PKCS 填充处理。 |
| `encrypt`、`encryptBase64`、`encryptHex` | 输入文字或字节数组，分别返回字节数组、Base64、十六进制。 |
| `decrypt`、`decryptStr` | 字节数组直接解码。偶数位十六进制文本按十六进制处理，其他文本按 Base64 处理。返回字节数组或文字。 |
| `strToBytes`、`bytesToStr` | 默认 UTF-8，回放另测 GBK 和 ISO-8859-1。字节数组保留 Java 的有符号取值。 |
| `base64DecodeToByteArray`、`hexDecodeToByteArray` | 返回可直接传给 AES 的字节数组。也可用 `base64Encode`、`hexEncodeToString` 转回编码文本。 |

正文脚本未捕获的异常会在「测试书源」显示为正文阶段的脚本错误。刷新失败时保留旧缓存。旧接口 `aesBase64DecodeToString` 仍在解码失败时返回空字符串。尚未支持 AES-GCM、DES 或完整的 Java 加密类库。

## WebView 能力提示

书源的 `@webjs:` 规则或实际执行到的 `java.webView`、浏览器调用会在搜书、详情、目录或正文的对应环节报告「书源需要 WebView」。`java.ajax` 请求明确声明 `webView` 时也会报告同样的原因。Android「阅读」`3.26101819` 用同一份书源显示了网页脚本生成的正文，Kindle 主机工作进程在「正文」阶段报告需要 WebView。PW3 `5.16.2.1.1` 和 PW6 `5.20.2` 验证了应用内测试提示、刷新失败后的离线回读与占位内容的缓存保护。界面回放使用模拟器的非原生休眠路径。[WebView 回放](../tests/js_rules_replay.py) · [Android WebView 规则实现](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/model/analyzeRule/AnalyzeRule.kt#L169)

## 多源搜书与续搜

开发版会先显示已返回的书，慢书源的结果随后追加。搜索中断后，在当前结果页点「继续搜索」即可补齐未完成的书源。还有书源没查完时，点「搜索剩余书源」。全部查过后，可以单独「重试失败书源」。需要登录或遇到限流时，先按提示处理。

已完整返回的书源会跳过，包括没有匹配结果的书源。如果预览只显示了某个书源的部分结果，续搜会重新请求该源并去重。换关键词、切换搜索页或修改启用的书源后会重新查询。单次返回最多 1,024 条、4 MiB，多源结果可以分批查看，单个书源单页超出限制时仍可能截断。[多源续搜回放](../tests/search_resume_replay.py) · [操作回放](../tests/search_preview_ui.c)

## 翻页规则回归

开发版会读取同一分页栏中所有匹配的链接。比如目录规则 `.showpage@a@href` 能取出同一个容器里的三个页码地址，当前页和重复链接会自动跳过。正文规则 `.chapterPages@tag.a!0@href` 会在每个分页栏内跳过第一项，再依次取出其余链接。下拉框可用 `class.middle@tag.select@tag.option@value` 读取选项值。分页规则与脚本的 `java.getStringList` 共用 HTML 取值逻辑。[多链接回放](../tests/paging_links_replay.py)

目录列表可用 XPath 提取，翻页链接可独立用 CSS 提取。目录和正文的翻页规则支持先对各条链接应用 `##` 替换，再按页面地址解析相对路径。Android「阅读」`3.26101819`、PW3 `5.16.2.1.1` 和 PW6 `5.20.2` 模拟器用混合规则回放读到了完整的两页目录和两段正文。两台 Kindle 模拟器也通过 JSONPath 链接替换和关闭回放服务器后的离线重开。[翻页回放](../tests/pagination_replay.py) · [Android 链接规则实现](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/model/analyzeRule/AnalyzeRule.kt#L191)

如果书源曾漏掉后面的目录或正文，可联网使用「更新目录」或「刷新本章」重新获取。

`limited-pages` 样本的正文次页返回 HTTP 429。Android 回放显示已抓到的首段。Kindle 保留上一章的阅读界面和原有完整缓存，并在阅读页脚和目录显示按 `Retry-After` 换算的重试时间。到期前重复点页脚、翻向同一失败章节或刷新目录时会沿用提示。到期后可手动重试，收到全部正文页后才发布章节缓存。[分页中断回放](../tests/pagination_replay.py) · [限流退避回放](../tests/rate_limit_replay.py)

## 线上文本书的副文

`ruleContent.subContent` 可用选择器或书源脚本从章首页提取附记。正文各页取齐后追加一次，随后对整章应用 `replaceRegex`。用同一份两页样本在 Android「阅读」`3.26101819` 和 Kindle 工作进程核对了段落顺序。章节获取或副文脚本失败时保留已有完整缓存。[副文回放](../tests/sub_content_replay.py) · [Android 正文解析](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/model/webBook/BookContent.kt#L127)

从旧版升级后，含副文规则的书源需要重新导入原始 JSON。重新导入《书山聚合》会沿用原书源标识并保存 `subContent`。已缓存的章节可以继续离线读，联网刷新后取得副文。

## 线上文本书的章节标题

`ruleContent.title` 从正文首页提取文字标题，支持选择器和现有书源脚本。阅读页的章首和页眉优先显示这个标题。目录仍显示目录规则提取的章名，阅读位置继续按原章节地址保存。规则返回空内容、执行失败或需要 WebView 时，正文仍可阅读，标题沿用目录章名。[标题规则回放](../tests/source_chapter_title_replay.py) · [Android 正文解析](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/model/webBook/BookContent.kt#L174)

旧缓存可以继续离线阅读，联网使用「刷新本章」补取网页标题。标题和正文一同保存，离线重开时仍会显示网页标题。Android「阅读」`3.26101819`、PW3 `5.16.2.1.1` 和 PW6 `5.20.2` 模拟器用两页样本核对了章首页标题和完整正文。两台 Kindle 模拟器在回放服务器关闭后重开，章首和正文区域与在线画面逐像素一致。PW6 重开时有一次启动守护进程失败，重试后通过。主机另验证了正文不变时可以单独更新标题，以及次页获取失败时仍能读回上一版正文和标题。

规则也可返回图片的 HTTP／HTTPS 地址或 Base64 图片。小图随章名排版，大图通常显示在章名上方。书源可用 `style: "text"` 或 `"TEXT"` 指定随文布局，其他非空样式值按独立图处理。`width` 支持按 PPI 换算的像素值和正文宽度百分比，图片按原比例缩放。图片和布局参数随本章保存。规则只返回图片时沿用目录章名。图片地址不变且刷新暂时取不到图片时沿用已缓存的图像。没有可用图片时继续显示文字标题和正文。PNG、JPEG、GIF 和 BMP 的单张编码数据上限为 256 KiB，解码上限为 1,048,576 像素。[图片章题回放](../tests/source_chapter_art_replay.py) · [Android 章首图片布局](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/ui/book/read/page/provider/TextChapterLayout.kt#L303)

点按章首图片会打开全屏预览。书源配置了 `click` 时，点按后才在当前书籍、章节和书源的上下文中执行脚本。脚本可用 `java.showPhoto(...)` 选图。若选中章首原图，使用已有缓存；若选中另一张图，后台加载后更新预览。断网或加载失败时仍可查看缓存的章首图，关闭预览会回到当前阅读页。旧缓存可以联网「刷新本章」补取点击规则。需要 WebView 的规则会提示「书源图片需要网页组件」。[Android 图片点击行为](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/ui/book/read/ReadBookActivity.kt#L2215)

## 正文插图

开发版支持文字书源（`bookSourceType` 为 0 或省略）中随正文返回的 `<img>`。例如 `@css:article@html` 会保留文章内的图片，`@css:article@text` 已经去掉了图片标签。只处理正文规则选中的内容。图片独占一行，居中等比缩放，宽度最多占正文区的 90%，高度最多占 55%。

- 依次读取 `data-src`、`data-original` 和 `src`。相对路径按图片所在分页解析。接受同源 HTTP(S) 地址和 `data:image/…;base64,…`。跳过标有 `hidden`、`aria-hidden="true"` 或明确声明宽、高任一项不足 24 像素的图片。
- 每章最多显示 8 处插图，正文各分页和章末附记共用这 8 个位置。超出时保留文字，跳过多余图片。同一地址在一章出现多次，只下载一份，阅读时各处共用同一张图。旧缓存里有一份完整的副本，也能离线用于同章的其他同址位置。
- 支持 PNG、JPEG、GIF、BMP。单张文件最多 256 KiB、1,048,576 像素。每章插图的 Base64 数据合计最多 512 KiB。同一地址的图片只计算一次。取图开始 3 秒后不再发起新的网络请求，已发出的请求可能稍后才结束。
- 正文每章最多在内存中保留 2,097,152 个灰度像素。图片较多时，阅读器优先保留小图的原始尺寸，将较大的图片等比缩小，让章末的插图也能显示。缩放只影响显示清晰度，排版按原图比例计算，缓存保留原图。
- 文字优先。保存了位置但缺图时，该处显示「〔插图〕」。刷新时同一图片地址暂时失效可沿用旧图，地址变化后不会套用旧图。正文分页只剩图片、没有文字时，刷新失败并保留上次可读的章节。该规则不适用于纯图片漫画。
- 新下载的插图会检查文件是否完整、能否解码。重试仍拿到坏图时，保留原有的正文、脚注和可用图片。

### 给已缓存的章节补图

在书架打开在线书的「图书详情」，查看「离线阅读」区的「插图」一行。有缺图时，联网点「一键补图」。检查范围包括已缓存章节的章首图和正文插图。即使正文是纯文字，也能单独补齐章首图。未缓存章节、封面和作者写在正文里的「〔插图〕」不计入。没有图片位置记录的旧版纯文字缓存需要联网「刷新本章」。

- **查看数量**　每章最多检查 1 张章首图和 8 处正文插图。同一张地图在章首和正文各出现一次，缺图算两处，补图只请求一次。长目录先从阅读位置起快速检查。如果只查完一部分，会显示已知的缺图下限或「检查并补图」。点一次即可核对整本并补图，核对期间可取消。
- **联网补图**　补图会重新访问缺图章节，核对正文、插图位置和图片地址。补章首图时还会核对章题和章首图地址。核对失败就跳过该章。保存前会复查本机缓存，避免覆盖刚刷新的内容。章首图保留原来的尺寸、布局和点击动作，补图不会自动打开预览。
- **失败与重试**　中途取消或图片暂不可用时，已保存的图片仍可离线阅读。点「重新补图」只处理剩下的缺图。超出上面的格式、体积或来源限制时，仍可能无法补齐。

补图只更新缺失的图片数据，保留本机原文、脚注和阅读进度。书签、划线和笔记仍按同一份文字定位。划线可以跨过插图，复制时保留原文的段落分隔。见[图文连载回放](../tests/source_illustrations_replay.py)、[离线补图回放](../tests/illustration_repair_replay.py)和[章首图补图回放](../tests/title_art_repair_replay.py)。

## 导出带插图的连载

在书架打开「图书详情 → 管理 → 导出缓存 → EPUB」。导出只读取本机已缓存的章节，保留章首图、正文插图和脚注，文件保存在 `kindle-legado/exports/`。缺少正文的章节会跳过，文件名标有「部分缓存」。TXT 保留文字、脚注和插图占位符。

导出结果按图片在书中出现的位置计数，包含章首图。正文缺图时，原位置保留「〔插图〕」。可从图书详情补图后再次导出，原文件会保留。PNG、JPEG、GIF 使用缓存中的原文件，BMP 转成 PNG。重复图片在 EPUB 中只保存一份，每本最多写入 4,096 张不同的图片。超出时继续导出正文并计入缺图数。见[图文导出与重新导入回放](../tests/illustrated_export_replay.py)。

## 书源正则替换

翻页链接和正文的 `##` 替换可以使用已支持的 Java 正则语法，包括前后断言、反向引用和命名捕获组。Android「阅读」`3.26101819` 与主机工作进程使用同一书源，核对了使用前瞻改写的下一页链接，以及清理后的两段正文。PW3 `5.16.2.1.1` 和 PW6 `5.20.2` 模拟器的工作进程也通过前后断言、反向引用和离线缓存回读。主机另验证了替换后脚注仍指向同一注释，以及复杂替换用尽处理限额时保留该次替换前的正文和脚注位置。[翻页回放](../tests/pagination_replay.py) · [脚注回放](../tests/footnotes_replay.py) · [Android 替换规则实现](https://github.com/LegadoTeam/legado/blob/330e606c4d57e08adc056ff8ab7a4132c784da9a/app/src/main/java/io/legado/app/model/analyzeRule/AnalyzeRule.kt#L514)
