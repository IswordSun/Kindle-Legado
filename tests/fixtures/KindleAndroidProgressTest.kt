package io.legado.app.model.webBook

import android.os.Bundle
import android.util.Base64
import androidx.preference.PreferenceManager
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import io.legado.app.constant.PreferKey
import io.legado.app.constant.BookType
import io.legado.app.data.entities.Book
import io.legado.app.data.entities.BookChapter
import io.legado.app.data.entities.BookProgress
import io.legado.app.help.AppWebDav
import io.legado.app.help.book.ContentProcessor
import io.legado.app.help.config.ReadBookConfig
import io.legado.app.ui.book.read.page.provider.ChapterProvider
import io.legado.app.lib.webdav.WebDav
import io.legado.app.model.localBook.EpubFile
import io.legado.app.utils.GSON
import io.legado.app.utils.NetworkUtils
import io.legado.app.utils.UrlUtil
import io.legado.app.utils.normalizeFileName
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withContext
import java.io.File
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class KindleAndroidProgressTest {
    data class Fixture(val url: String, val title: String, val name: String, val author: String,
                       val index: Int, val body: String, val marker: String, val emit: Boolean,
                       val epubFile: String? = null, val inspect: Boolean = false,
                       val imageIndex: Int? = null, val inlineImages: Boolean = false)

    @Test
    fun exchangeWebDavProgress() = runBlocking {
        val args = InstrumentationRegistry.getArguments()
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val data = Base64.decode(requireNotNull(args.getString("fixture")), Base64.DEFAULT)
        val fixture = GSON.fromJson(String(data, Charsets.UTF_8), Fixture::class.java)
        val prefs = PreferenceManager.getDefaultSharedPreferences(instrumentation.targetContext)
        val keys = listOf(PreferKey.webDavUrl, PreferKey.webDavDir, PreferKey.webDavAccount,
            PreferKey.webDavPassword, PreferKey.syncBookProgress)
        val before = prefs.all.filterKeys { it in keys }
        val oldTitleMode = ReadBookConfig.titleMode
        val oldIndent = ReadBookConfig.paragraphIndent
        try {
            prefs.edit().putString(PreferKey.webDavUrl, fixture.url)
                .putString(PreferKey.webDavDir, "legado")
                .putString(PreferKey.webDavAccount, "reader")
                .putString(PreferKey.webDavPassword, "example")
                .putBoolean(PreferKey.syncBookProgress, true).commit()
            AppWebDav.upConfig()
            check(AppWebDav.isOk)
            val book = if (fixture.epubFile != null) {
                val file = File(instrumentation.targetContext.cacheDir, fixture.epubFile)
                Book(bookUrl = file.absolutePath, originName = file.name, name = fixture.name,
                    author = fixture.author, type = BookType.text or BookType.local)
            } else {
                Book(bookUrl = "http://fixture/book", origin = "http://fixture",
                    name = fixture.name, author = fixture.author)
            }
            val chapters = if (fixture.epubFile != null) EpubFile.getChapterList(book) else null
            if (fixture.inspect) {
                val catalog = requireNotNull(chapters).map {
                    mapOf("title" to it.title, "url" to it.url, "index" to it.index)
                }
                val bytes = GSON.toJson(catalog).toByteArray(Charsets.UTF_8)
                instrumentation.sendStatus(2, Bundle().apply {
                    putString("kindleProgress", Base64.encodeToString(bytes, Base64.NO_WRAP))
                })
                return@runBlocking
            }
            val chapter = chapters?.get(fixture.index) ?: BookChapter(title = fixture.title, index = fixture.index,
                bookUrl = book.bookUrl, url = "http://fixture/chapter")
            val sourceText = if (chapters == null) fixture.body else requireNotNull(EpubFile.getContent(book, chapter))
            val title = chapter.getDisplayTitle(useReplace = false, chineseConvert = false)
            if (fixture.inlineImages) book.setImageStyle(Book.imgStyleText)
            val markerOffset = withContext(Dispatchers.Main) {
                ReadBookConfig.titleMode = 0
                ReadBookConfig.paragraphIndent = "　　"
                ChapterProvider.upStyle()
                ChapterProvider.upViewSize(960, 1280)
                val content = ContentProcessor.get(book).getContent(book, chapter, sourceText,
                    includeTitle = false, useReplace = false, chineseConvert = false, reSegment = false)
                val textChapter = ChapterProvider.getTextChapterAsync(
                    this, book, chapter, title, content, chapters?.size ?: 3, saveChapterData = false)
                for (page in textChapter.layoutChannel) { }
                if (fixture.imageIndex != null) {
                    textChapter.pages.flatMap { page ->
                        page.lines.flatMap { line ->
                            if (line.isImage) listOf(line.chapterPosition)
                            else line.text.indices.filter { line.text[it] == ChapterProvider.srcReplaceChar }
                                .map { line.chapterPosition + it }
                        }
                    }[fixture.imageIndex]
                } else {
                    val layout = textChapter.getContent()
                    val offset = layout.indexOf(fixture.marker)
                    check(offset >= 0 && layout.lastIndexOf(fixture.marker) == offset)
                    offset
                }
            }
            val result = if (fixture.emit) {
                var sent = false
                val position = BookProgress(book.name, book.author, fixture.index,
                    markerOffset, System.currentTimeMillis(), title)
                if (NetworkUtils.isAvailable()) {
                    AppWebDav.uploadBookProgress(position) { sent = true }
                    check(sent)
                } else {
                    // An adb reverse fixture can be reachable even without an active default network.
                    val filename = UrlUtil.replaceReservedChar("${book.name}_${book.author}".normalizeFileName())
                    WebDav("${fixture.url}legado/bookProgress/$filename.json", requireNotNull(AppWebDav.authorization))
                        .upload(GSON.toJson(position).toByteArray(Charsets.UTF_8), "application/json")
                }
                position
            } else {
                requireNotNull(AppWebDav.getBookProgress(book)).also {
                    check(it.durChapterIndex == fixture.index && it.durChapterTitle == title)
                    check(it.durChapterPos == markerOffset) {
                        "Android offset ${it.durChapterPos}; layout marker begins at $markerOffset"
                    }
                }
            }
            val payload = Base64.encodeToString(GSON.toJson(result).toByteArray(Charsets.UTF_8), Base64.NO_WRAP)
            instrumentation.sendStatus(2, Bundle().apply { putString("kindleProgress", payload) })
        } finally {
            val restore = prefs.edit()
            keys.forEach(restore::remove)
            before.forEach { (key, value) ->
                when (value) {
                    is String -> restore.putString(key, value)
                    is Boolean -> restore.putBoolean(key, value)
                }
            }
            restore.commit()
            withContext(Dispatchers.Main) {
                ReadBookConfig.titleMode = oldTitleMode
                ReadBookConfig.paragraphIndent = oldIndent
                ChapterProvider.upStyle()
            }
        }
    }
}
