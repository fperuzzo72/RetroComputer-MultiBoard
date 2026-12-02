package org.retrocomputer.multiboard

import java.lang.ref.WeakReference

/**
 * The bridge to the native board (src/boards/android). Calls go down as
 * the externals; two come back up from native threads, [onMenu] and
 * [onRestart], and are handed to the Activity on its own thread.
 */
object RetroNative {
  init {
    System.loadLibrary("retro")
  }

  var activity: WeakReference<RetroActivity>? = null

  @JvmStatic external fun nativeStart(storageDir: String, cardDir: String)
  @JvmStatic external fun nativeSetSurface(surface: Any?)
  @JvmStatic external fun nativeKey(keycode: Int, down: Boolean): Boolean
  @JvmStatic external fun nativeOpenMenu()
  @JvmStatic external fun nativeHasPointer(): Boolean
  /** The machine takes taps where the finger is (the Agenda). */
  @JvmStatic external fun nativeHasTaps(): Boolean
  /** The machine wants the device held upright (the Agenda). */
  @JvmStatic external fun nativePortrait(): Boolean
  @JvmStatic external fun nativeTouch(touching: Boolean, x: Float, y: Float, ms: Long)
  /** A second finger beside the first, down or lifted: the right button. */
  @JvmStatic external fun nativeTouchSecond(down: Boolean)
  @JvmStatic external fun nativeMenuDone(entry: Int)
  @JvmStatic external fun nativeChooseMachine(machine: Int, entry: Int)
  @JvmStatic external fun nativeMachineCount(): Int
  @JvmStatic external fun nativeCurrentMachine(): Int
  @JvmStatic external fun nativeMachineName(machine: Int): String
  @JvmStatic external fun nativeEntryCount(machine: Int): Int
  @JvmStatic external fun nativeEntryName(machine: Int, entry: Int): String
  @JvmStatic external fun nativeSelectedEntry(): Int

  /**
   * One HTTPS request for the Agenda's Sincronizar (CalDAV to iCloud),
   * called from its native thread. A TLS socket and HTTP/1.1 by hand, not
   * HttpURLConnection, which refuses CalDAV's methods (PROPFIND, REPORT).
   * The system's certificates and network. Returns the status in 4 bytes,
   * big-endian, then the body; null when no answer came. The password is
   * never logged.
   */
  @JvmStatic
  fun httpRequest(method: String, url: String, depth: String, type: String,
                  user: String, password: String, body: ByteArray): ByteArray? = try {
    val u = java.net.URI(url)
    val host = u.host
    val port = if (u.port > 0) u.port else 443
    val path = (u.rawPath ?: "/").ifEmpty { "/" } + (u.rawQuery?.let { "?$it" } ?: "")
    val factory = javax.net.ssl.SSLSocketFactory.getDefault() as javax.net.ssl.SSLSocketFactory
    (factory.createSocket() as javax.net.ssl.SSLSocket).use { sock ->
      sock.connect(java.net.InetSocketAddress(host, port), 15000)
      sock.soTimeout = 30000
      val params = sock.sslParameters
      params.endpointIdentificationAlgorithm = "HTTPS"   // the name in the certificate must be the host's
      sock.sslParameters = params
      sock.startHandshake()
      val auth = android.util.Base64.encodeToString("$user:$password".toByteArray(), android.util.Base64.NO_WRAP)
      val head = StringBuilder()
        .append("$method $path HTTP/1.1\r\n")
        .append("Host: $host\r\n")
        .append("Authorization: Basic $auth\r\n")
        .append("User-Agent: RetroComputer-Agenda\r\n")
        .append("Connection: close\r\n")
        .append("Content-Length: ${body.size}\r\n")
      if (depth.isNotEmpty()) head.append("Depth: $depth\r\n")
      if (type.isNotEmpty()) head.append("Content-Type: $type\r\n")
      head.append("\r\n")
      val out = sock.getOutputStream()
      out.write(head.toString().toByteArray())
      out.write(body)
      out.flush()
      val input = java.io.BufferedInputStream(sock.getInputStream())
      fun line(): String {
        val b = java.io.ByteArrayOutputStream()
        while (true) {
          val c = input.read()
          if (c < 0 || c == '\n'.code) break
          if (c != '\r'.code) b.write(c)
        }
        return b.toString("ISO-8859-1")
      }
      val status = line().split(" ").getOrNull(1)?.toIntOrNull() ?: -1
      var length = -1L
      var chunked = false
      while (true) {
        val h = line()
        if (h.isEmpty()) break
        val k = h.substringBefore(':').trim().lowercase()
        val v = h.substringAfter(':').trim()
        if (k == "content-length") length = v.toLongOrNull() ?: -1L
        if (k == "transfer-encoding" && v.lowercase().contains("chunked")) chunked = true
      }
      val data = java.io.ByteArrayOutputStream()
      val buf = ByteArray(16384)
      if (method == "HEAD" || status == 204 || status == 304) {
        // no body
      } else if (chunked) {
        while (true) {
          val size = line().substringBefore(';').trim().toLongOrNull(16) ?: 0L
          if (size == 0L) break
          var left = size
          while (left > 0) {
            val n = input.read(buf, 0, minOf(buf.size.toLong(), left).toInt())
            if (n < 0) break
            data.write(buf, 0, n); left -= n
          }
          line()   // the CRLF after each chunk
        }
      } else if (length >= 0) {
        var left = length
        while (left > 0) {
          val n = input.read(buf, 0, minOf(buf.size.toLong(), left).toInt())
          if (n < 0) break
          data.write(buf, 0, n); left -= n
        }
      } else {
        while (true) { val n = input.read(buf); if (n < 0) break; data.write(buf, 0, n) }
      }
      val res = ByteArray(4 + data.size())
      res[0] = (status ushr 24).toByte(); res[1] = (status ushr 16).toByte()
      res[2] = (status ushr 8).toByte(); res[3] = status.toByte()
      System.arraycopy(data.toByteArray(), 0, res, 4, data.size())
      res
    }
  } catch (e: Exception) {
    android.util.Log.w("Retro", "[sync] $method $url: ${e.javaClass.simpleName}: ${e.message}")
    null
  }

  /** The machine asked for its selector (F12, or a tap). */
  @JvmStatic
  fun onMenu() {
    activity?.get()?.let { a -> a.runOnUiThread { a.showMenu() } }
  }

  /** Another computer was chosen: start over as it. */
  @JvmStatic
  fun onRestart() {
    activity?.get()?.let { a -> a.runOnUiThread { a.restart() } }
  }
}
