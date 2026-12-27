package com.openstation.launcher

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import java.io.ByteArrayOutputStream
import java.net.HttpURLConnection
import java.net.URL

/** Decode a bounded, image-only response off the UI thread, at TV cover size.
 * A track change never downloads the audio stream. The player supplies coverUrl separately. */
internal object AlbumCover {
    private const val MAX_BYTES = 4 * 1024 * 1024
    fun load(address: String, edge: Int = 1024, active: MutableSet<HttpURLConnection>? = null,
             cancelled: () -> Boolean = { false }): Bitmap? {
        val url = URL(address)
        if (url.protocol != "https" || url.userInfo != null) return null
        val connection = url.openConnection() as HttpURLConnection
        active?.add(connection)
        return try {
            if (cancelled()) return null
            connection.connectTimeout = 4000
            connection.readTimeout = 5500
            connection.setRequestProperty("Accept", "image/jpeg,image/png,image/webp")
            if (connection.responseCode != 200 || connection.contentLengthLong > MAX_BYTES ||
                connection.contentType?.startsWith("image/", ignoreCase = true) != true) return null
            val bytes = connection.inputStream.use { input ->
                val out = ByteArrayOutputStream(65536)
                val part = ByteArray(16384)
                while (true) {
                    if (cancelled()) return null
                    val count = input.read(part)
                    if (count < 0) break
                    if (out.size() + count > MAX_BYTES) return null
                    out.write(part, 0, count)
                }
                out.toByteArray()
            }
            if (cancelled()) return null
            val options = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeByteArray(bytes, 0, bytes.size, options)
            val largest = maxOf(options.outWidth, options.outHeight)
            if (largest !in 1..8192) return null
            options.inJustDecodeBounds = false
            while (largest / options.inSampleSize.coerceAtLeast(1) > edge.coerceIn(128, 1024))
                options.inSampleSize = options.inSampleSize.coerceAtLeast(1) * 2
            BitmapFactory.decodeByteArray(bytes, 0, bytes.size, options)
        } finally {
            active?.remove(connection)
            connection.disconnect()
        }
    }
}
