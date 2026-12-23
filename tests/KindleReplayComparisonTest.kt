package io.legado.app.model.webBook

import android.os.Bundle
import android.util.Base64
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import io.legado.app.data.entities.BookSource
import io.legado.app.utils.GSON
import kotlinx.coroutines.runBlocking
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class KindleReplayComparisonTest {
    @Test
    fun readSharedHttpReplay() = runBlocking {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val fixture = requireNotNull(InstrumentationRegistry.getArguments().getString("sources"))
        val sources = GSON.fromJson(String(Base64.decode(fixture, Base64.DEFAULT), Charsets.UTF_8), Array<BookSource>::class.java)
        for (source in sources) {
            val output = linkedMapOf<String, Any>("source" to source.bookSourceName)
            try {
                val hit = WebBook.searchBookAwait(source, "灯塔", page = 1).single()
                output["search"] = mapOf("name" to hit.name, "author" to hit.author, "url" to hit.bookUrl)
                val book = WebBook.getBookInfoAwait(source, hit.toBook())
                output["detail"] = mapOf("name" to book.name, "author" to book.author, "url" to book.bookUrl, "toc" to book.tocUrl)
                val chapters = WebBook.getChapterListAwait(source, book).getOrThrow()
                val toc = chapters.map { mapOf("title" to it.title, "url" to it.getAbsoluteURL()) }
                output["toc"] = toc
                output["chapters"] = chapters.mapIndexed { index, chapter ->
                    val content = WebBook.getContentAwait(source, book, chapter,
                        nextChapterUrl = chapters.getOrNull(index + 1)?.getAbsoluteURL(), needSave = false)
                    toc[index] + ("paragraphs" to content.lineSequence().map(String::trim).filter(String::isNotEmpty).toList())
                }
            } catch (error: Exception) {
                output["error"] = "${error.javaClass.simpleName}: ${error.message}"
            }
            val payload = Base64.encodeToString(GSON.toJson(output).toByteArray(Charsets.UTF_8), Base64.NO_WRAP)
            instrumentation.sendStatus(2, Bundle().apply { putString("kindleReplay", payload) })
        }
    }
}
