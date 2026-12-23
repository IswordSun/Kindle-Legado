# 段评和章评书源样例

将 [sources.json](sources.json) 放入 Kindle 的 `kindle-legado/inbox/`，在「搜书 → 书源管理 → 导入 / 订阅」点「本地文件」。这四个站点各对应一部连载，搜索入口直接返回该作品。为免干扰全局搜索，样例默认停用。启用想试的书源，点书源名进入单源搜索，再打开下表中的章节。

晋江手机站沿用原有适配，单独提供[晋江书源](../../tests/fixtures/jjwxc-mobile.json)。已装同网址书源的设备可直接使用，避免导入时替换已有规则。

| 书源 | 验证位置 | 在主机上读取的公开数据 |
| --- | --- | --- |
| [第十三区](https://zone13.cn/api-docs) | 《去吧，我把一切留在了那》第一章 | 正文与 146 个段落对应，第 1 段 14 条，第 5 段 1 条 |
| [Pact](https://pactwebserial.wordpress.com/2013/12/17/bonds-1-1/) | Bonds 1.1 | 51 条主评，40 条回复 |
| [Worm](https://parahumans.wordpress.com/2011/06/11/1-1/) | Gestation 1.1 | 从归档页跟随同站原文链接，81 条主评，47 条回复 |
| [A Practical Guide to Evil](https://practicalguidetoevil.wordpress.com/2015/11/04/prologue-2/) | 该站当前目录的首个可读序章 | 17 条主评，12 条回复 |
| [晋江文学城手机站](https://www.jjwxc.net/onebook.php?novelid=3173202&chapterid=1) | 《某某》第一章 | 86 处段评标记，段评和章评首批各 20 条 |

记录于 2026-12-14。三份网页的楼中楼结果来自当日保存的页面回放。第十三区的第一章样本只有主评，JSON 回复另用测试数据验证。网页数据会变化，只验证了指定章节。样例仅包含解析规则。此前导入过旧样例的用户需重新导入新版规则，已有自定义修改请先备份。

## 编写评论规则

书源根对象中的 `ruleReview` 可以独立配置两种能力。列表标记表示本版能处理规则，联网可用性、当前章节是否有评论需开书确认。只有开关、简介关键词或网页脚本不会触发标记。设置 `ruleReview.enabled` 为 `false` 可关闭自定义规则。

- **段评**用 `reviewSummaryUrl` 读取 JSON 统计，`summaryListRule` 选中列表，`summaryParagraphIndexRule`、`summaryCountRule` 分别取段号和数量。段号默认从 1 开始，忽略空行。零起点用 `indexBase: 0`。如果接口直接提供段号到数量的映射，指定 `summaryMap: true`。建议用 `summaryParagraphsRule` 指向原文段落数组，段落不匹配时隐藏气泡。
- **段评正文**用 `reviewDetailUrl`、`detailListRule`、`detailContentRule`。昵称、时间可用 `detailNameRule`、`detailTimeRule`。按段号或独立标识分组的 JSON 对象用 `detailMap: true`。若有独立标识，用 `summaryParagraphDataRule` 提取。
- **章评**用 `chapterReviewUrl` 或包含章节变量的 `reviewUrl`，以及 `reviewList`、`contentRule`。可配 `authorRule`、`postTimeRule`。网页可配 `reviewLinkRule` 跟随一次同源正文链接。
- **网址和翻页**支持 HTTP(S) GET 的相对或绝对地址。变量包含 `{{chapterId}}`、`{{bookId}}`、`{{chapterUrl}}`、`{{chapter.url}}`、`{{bookUrl}}`、`{{page}}`。ID 优先取网址同名查询参数，其次取 `id`，最后取末级路径。段评详情可用 `{{paraIndex}}` 和 `{{paraData}}` 或 `{{paragraphId}}`。分页接口从第 1 页开始，`pageSize` 要与服务端一致，默认 20，最多 100。无分页变量时按每批 20 条在本地分批。
- **选择器**支持以 `$` 开头的 JSONPath 或 `@css:` 开头的 CSS。列表和正文须使用相同格式。评论请求不执行第三方 JS，不弹出网页，不提交评论或点赞，不自动接入登录凭据。单次评论响应仍有 2 MiB 上限。

### 楼中楼

段评和章评都支持楼中楼。点主评右侧的「N 条回复」查看，顶部保留主评摘要，返回时回到原位置。多层回复按规则选中的顺序归到对应主评下。

#### 主评已带回复

`replyListRule` 相对于每条主评执行。回复的作者、正文和时间默认沿用主评的规则。字段名不同时可在 `ruleReview` 中单独指定。

```json
{
  "replyListRule": "$.replies",
  "replyNameRule": "$.nickname",
  "replyContentRule": "$.message",
  "replyTimeRule": "$.when"
}
```

网页示例中，`reviewList` 用 `@css:ol.comment-list > li.comment` 只选最外层，`replyListRule` 用 `@css:.children li.comment` 选该主评下的所有回复。正文用 `@css::scope > article .comment-content@text` 限定在每条评论自己的文章元素内，避免把回复正文拼到主评里。

#### 回复需要单独加载

在 `ruleReview` 中指定回复地址、主评编号和回复总数。下面是示例片段，字段名和每页条数要按站点调整。

```json
{
  "reviewQuoteUrl": "/comments/{{commentId}}/replies?page={{page}}",
  "detailIdRule": "$.id",
  "reviewIdRule": "$.id",
  "replyCountRule": "$.replyCount",
  "replyPageSize": 20,
  "replyListRule": "$.replies",
  "replyNameRule": "$.nickname",
  "replyContentRule": "$.message",
  "replyTimeRule": "$.when"
}
```

- `detailIdRule` 提取段评编号，章评优先用 `reviewIdRule`，缺省沿用 `detailIdRule`。支持数字和字符串。网页可用 `@css::scope@data-id` 和 `@css::scope@data-count` 读取当前主评元素的属性。
- 地址必须包含 `{{commentId}}` 或 `{{reviewId}}`，编号会自动进行 URL 编码。段评还可以使用 `{{paraData}}` 引用该段原始标识。点开时直接使用主评携带的编号，不会重新查询主评列表。
- `replyListRule` 从回复接口的响应中取列表。若它也能在主评中取到完整回复，就直接在本机查看。若只有部分预览，点开后从接口的第 1 页开始显示，避免预览重复。缺少可用编号、总数或请求规则时，仍可查看主评和已附带的回复。
- 地址带 `{{page}}` 时，按需请求各页。`replyPageSize` 默认沿用 `pageSize`，未配置时为 20，上限为 100。地址不带分页变量时，点开只请求一次，本次查看期间在本机分批翻页。

字段参考 [阅读 Android 的 ReviewRule](https://github.com/LegadoTeam/legado/blob/master/app/src/main/java/io/legado/app/data/entities/rule/ReviewRule.kt) 和 [iOS 章评示例](https://github.com/Aminark/legado-ios/blob/main/Tests/LegadoCoreTests/ChapterCommentsTests.swift)。映射、段落校验和同源原文链接等字段是本项目的扩展。

## 其他候选书源

静态检查了 [luanmuc 合集](https://github.com/luanmuc/legado-book-sources)、[cjj 合集](https://github.com/cjj200011222/legado-booksource) 及 [liufuyou 整理的 YCK 和 Yiove](https://github.com/liufuyou/read)，四份文件共 2,917 条记录，未去重。其中 37 条带非空的 `ruleReview` 对象，25 条只有 `review`，12 条只有 `enabled`。部分番茄聚合源用脚本处理 `<comment>` 或网页入口。未在设备上执行这些合集的脚本，也未将它们收录为可直接阅读评论的样例。
