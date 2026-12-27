package com.openstation.launcher

import android.graphics.Bitmap
import android.os.Handler
import android.util.LruCache
import android.widget.ImageView
import java.net.HttpURLConnection
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executor
import java.util.concurrent.Executors
import java.util.concurrent.Future

/** Only artwork loads are cancelled when HDMI disappears. Leave the service/installer pool alone. */
internal class ScreenImages(private val ui: Handler, private val cleanup: Executor) {
    private val worker = Executors.newFixedThreadPool(2)
    private val cache = object : LruCache<String, Bitmap>(6 * 1024) {
        override fun sizeOf(key: String, value: Bitmap) = (value.allocationByteCount / 1024).coerceAtLeast(1)
    }
    private val connections = ConcurrentHashMap.newKeySet<HttpURLConnection>()
    private val outstanding = mutableMapOf<String, Future<*>>()
    private val targets = mutableMapOf<String, MutableList<ImageView>>()
    @Volatile private var generation = 0
    private var suspended = false

    fun bind(view: ImageView, url: String, cover: Boolean = false) {
        view.tag = url
        if (!url.startsWith("https://") || suspended) return
        val edge = if (cover) 1024 else 256
        val key = "$edge:$url"
        cache.get(key)?.let { view.setImageBitmap(it); return }
        targets.values.forEach { it.remove(view) }
        targets.getOrPut(key) { mutableListOf() }.add(view)
        if (key in outstanding) return
        val ticket = generation
        outstanding[key] = worker.submit {
            if (ticket != generation) return@submit
            val bitmap = runCatching {
                AlbumCover.load(url, edge, connections) { ticket != generation }
            }.getOrNull()
            ui.post {
                if (ticket != generation) return@post
                outstanding.remove(key)
                val waiting = targets.remove(key) ?: return@post
                if (bitmap == null) return@post
                cache.put(key, bitmap)
                for (target in waiting) {
                    if (target.tag == url && target.isAttachedToWindow) target.setImageBitmap(bitmap)
                }
            }
        }
    }

    fun pause() {
        suspended = true
        generation++
        outstanding.values.forEach { it.cancel(true) }
        outstanding.clear()
        targets.clear()
        val open = connections.toList()
        if (open.isNotEmpty()) cleanup.execute { open.forEach { runCatching { it.disconnect() } } }
    }

    fun resume() { suspended = false }
    fun close() {
        pause()
        worker.shutdownNow()
        cache.evictAll()
    }
}
