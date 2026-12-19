package com.nbtcarlink.enetssh

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest

/**
 * Private & Public GitHub Releases Manager + Persistent Offline Package Cache.
 *
 * - Stores user's private repo slug ("owner/repo") & Fine-grained PAT in Android app-private storage.
 * - Handles GitHub Private Release Asset downloads cleanly (API asset URL + Bearer token on hop 1,
 *   then strips Authorization on 302 redirect to GitHub/S3 presigned object URL).
 * - Persists downloaded .tar.gz/.tgz head-unit bundles in filesDir/packages/ so users can
 *   pre-download at home over Wi-Fi/5G and flash offline in the car without internet!
 */
object GitHubPackageManager {

  private const val CONFIG_FILE = "github_repo_config.json"
  private const val PACKAGES_DIR = "packages"
  private const val USER_AGENT = "NBT-CarLink-Installer/0.8"

  private fun packagesDir(ctx: Context): File {
    val dir = File(ctx.filesDir, PACKAGES_DIR)
    if (!dir.exists()) dir.mkdirs()
    return dir
  }

  private fun sanitizeTokenForFile(s: String): String {
    return s.replace(Regex("[^a-zA-Z0-9._-]"), "_").take(80).ifEmpty { "pkg" }
  }

  fun normalizeRepoSlug(raw: String): String {
    var s = raw.trim()
    s = s.removePrefix("https://github.com/")
      .removePrefix("http://github.com/")
      .removePrefix("github.com/")
      .removeSuffix(".git")
      .trim('/')
    return s
  }

  fun getRepoSettings(ctx: Context): Map<String, Any?> {
    val f = File(ctx.filesDir, CONFIG_FILE)
    if (!f.isFile) {
      return mapOf("repoSlug" to "", "token" to "", "hasToken" to false)
    }
    return try {
      val obj = JSONObject(f.readText(Charsets.UTF_8))
      val repo = obj.optString("repoSlug", "")
      val tok = obj.optString("token", "")
      mapOf("repoSlug" to repo, "token" to tok, "hasToken" to tok.isNotBlank())
    } catch (_: Throwable) {
      mapOf("repoSlug" to "", "token" to "", "hasToken" to false)
    }
  }

  fun saveRepoSettings(ctx: Context, repoSlug: String, token: String): Map<String, Any?> {
    val cleanSlug = normalizeRepoSlug(repoSlug)
    val cleanToken = token.trim()
    val obj = JSONObject().apply {
      put("repoSlug", cleanSlug)
      put("token", cleanToken)
    }
    val f = File(ctx.filesDir, CONFIG_FILE)
    f.writeText(obj.toString(), Charsets.UTF_8)
    return mapOf("saved" to true, "repoSlug" to cleanSlug, "hasToken" to cleanToken.isNotBlank())
  }

  private fun targetPackageFile(ctx: Context, tagName: String, assetName: String): File {
    val safeTag = sanitizeTokenForFile(tagName)
    val safeName = sanitizeTokenForFile(assetName)
    return File(packagesDir(ctx), "${safeTag}__${safeName}")
  }

  fun listLocalPackages(ctx: Context): List<Map<String, Any?>> {
    val dir = packagesDir(ctx)
    val files = dir.listFiles()?.filter {
      it.isFile && (it.name.endsWith(".tar.gz", true) || it.name.endsWith(".tgz", true))
    }?.sortedByDescending { it.lastModified() } ?: emptyList()

    return files.map { file ->
      val metaFile = File(file.absolutePath + ".meta.json")
      val meta = if (metaFile.isFile) {
        try {
          JSONObject(metaFile.readText(Charsets.UTF_8))
        } catch (_: Throwable) {
          JSONObject()
        }
      } else {
        JSONObject()
      }
      mapOf(
        "localPath" to file.absolutePath,
        "fileName" to file.name,
        "assetName" to meta.optString("assetName", file.name),
        "tagName" to meta.optString("tagName", "本地包"),
        "releaseName" to meta.optString("releaseName", ""),
        "repoSlug" to meta.optString("repoSlug", ""),
        "size" to file.length(),
        "sha256" to meta.optString("sha256", ""),
        "downloadedAt" to meta.optLong("downloadedAt", file.lastModified())
      )
    }
  }

  fun deleteLocalPackage(ctx: Context, localPath: String): Boolean {
    val dir = packagesDir(ctx).canonicalFile
    val target = File(localPath).canonicalFile
    if (!target.path.startsWith(dir.path)) {
      return false
    }
    val meta = File(target.absolutePath + ".meta.json")
    if (meta.exists()) meta.delete()
    return target.delete()
  }

  fun fetchReleases(ctx: Context, repoSlugRaw: String, tokenRaw: String): List<Map<String, Any?>> {
    val slug = normalizeRepoSlug(repoSlugRaw)
    if (!slug.contains("/") || slug.split("/").size != 2) {
      throw IllegalArgumentException("仓库格式错误，请填写「用户名/仓库名」，例如：chooleys/nbt-carlink")
    }
    val token = tokenRaw.trim()
    val url = URL("https://api.github.com/repos/$slug/releases?per_page=20")
    val conn = (url.openConnection() as HttpURLConnection).apply {
      requestMethod = "GET"
      connectTimeout = 15000
      readTimeout = 20000
      setRequestProperty("Accept", "application/vnd.github+json")
      setRequestProperty("X-GitHub-Api-Version", "2022-11-28")
      setRequestProperty("User-Agent", USER_AGENT)
      if (token.isNotEmpty()) {
        setRequestProperty("Authorization", "Bearer $token")
      }
    }

    try {
      val code = conn.responseCode
      if (code == 401) {
        throw IllegalStateException("GitHub 访问令牌无效或已过期（HTTP 401），请核对令牌。")
      }
      if (code == 403) {
        throw IllegalStateException("GitHub 访问被拒绝（HTTP 403）：请确认令牌已授予仓库 Contents 只读权限，或稍后重试。")
      }
      if (code == 404) {
        throw IllegalStateException("未找到仓库「$slug」（HTTP 404）：若是私有仓库，必须填入 GitHub 私有访问令牌（PAT）。")
      }
      if (code !in 200..299) {
        val errText = try {
          conn.errorStream?.bufferedReader()?.use { it.readText() } ?: ""
        } catch (_: Throwable) {
          ""
        }
        throw IllegalStateException("拉取 GitHub Releases 失败（HTTP $code）：${errText.take(180)}")
      }

      val body = conn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
      val arr = JSONArray(body)
      val out = mutableListOf<Map<String, Any?>>()

      for (i in 0 until arr.length()) {
        val rel = arr.getJSONObject(i)
        if (rel.optBoolean("draft", false)) continue
        val tagName = rel.optString("tag_name", "")
        val relName = rel.optString("name", "").ifBlank { tagName }
        val publishedAt = rel.optString("published_at", "")
        val notes = rel.optString("body", "").take(400)
        val prerelease = rel.optBoolean("prerelease", false)
        val assetsArr = rel.optJSONArray("assets") ?: JSONArray()
        val matchedAssets = mutableListOf<Map<String, Any?>>()

        for (j in 0 until assetsArr.length()) {
          val a = assetsArr.getJSONObject(j)
          val name = a.optString("name", "")
          if (!name.endsWith(".tar.gz", true) && !name.endsWith(".tgz", true)) continue
          val localFile = targetPackageFile(ctx, tagName, name)
          val isDownloaded = localFile.isFile && localFile.length() > 0L
          matchedAssets.add(
            mapOf(
              "id" to a.optLong("id", 0L),
              "name" to name,
              "size" to a.optLong("size", 0L),
              "apiUrl" to a.optString("url", ""),
              "browserDownloadUrl" to a.optString("browser_download_url", ""),
              "isDownloaded" to isDownloaded,
              "localPath" to if (isDownloaded) localFile.absolutePath else ""
            )
          )
        }

        if (matchedAssets.isNotEmpty()) {
          out.add(
            mapOf(
              "tagName" to tagName,
              "name" to relName,
              "publishedAt" to publishedAt,
              "prerelease" to prerelease,
              "notes" to notes,
              "assets" to matchedAssets
            )
          )
        }
      }
      return out
    } finally {
      conn.disconnect()
    }
  }

  fun downloadReleaseAsset(
    ctx: Context,
    repoSlugRaw: String,
    tagName: String,
    releaseName: String,
    assetName: String,
    apiUrl: String,
    browserDownloadUrl: String,
    tokenRaw: String
  ): Map<String, Any?> {
    val slug = normalizeRepoSlug(repoSlugRaw)
    val token = tokenRaw.trim()
    val useApiEndpoint = token.isNotEmpty() && apiUrl.isNotBlank()
    val startUrl = if (useApiEndpoint) apiUrl else browserDownloadUrl.ifBlank { apiUrl }
    if (startUrl.isBlank()) {
      throw IllegalArgumentException("下载地址为空")
    }

    var currentUrl = startUrl
    var sendAuth = token.isNotEmpty()
    var conn: HttpURLConnection? = null
    var hop = 0

    try {
      while (hop < 6) {
        hop++
        conn?.disconnect()
        val c = (URL(currentUrl).openConnection() as HttpURLConnection).apply {
          requestMethod = "GET"
          connectTimeout = 20000
          readTimeout = 60000
          instanceFollowRedirects = false
          setRequestProperty("User-Agent", USER_AGENT)
          if (useApiEndpoint && hop == 1) {
            setRequestProperty("Accept", "application/octet-stream")
          }
          if (sendAuth && token.isNotEmpty()) {
            setRequestProperty("Authorization", "Bearer $token")
          }
        }
        conn = c
        val code = c.responseCode
        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
          val loc = c.getHeaderField("Location")
            ?: throw IllegalStateException("下载重定向缺少 Location 头（HTTP $code）")
          currentUrl = URL(URL(currentUrl), loc).toString()
          // Crucial for GitHub private repos: strip Bearer token once redirected to S3/objects CDN!
          if (!currentUrl.startsWith("https://api.github.com/")) {
            sendAuth = false
          }
          continue
        }
        if (code == 401 || code == 403 || code == 404) {
          throw IllegalStateException("下载私有车机包失败（HTTP $code），请检查 GitHub 令牌是否具备 Contents 只读权限。")
        }
        if (code !in 200..299) {
          throw IllegalStateException("下载车机包失败（HTTP $code）")
        }

        val finalFile = targetPackageFile(ctx, tagName, assetName)
        val tmpFile = File(finalFile.absolutePath + ".part")
        if (tmpFile.exists()) tmpFile.delete()

        val digest = MessageDigest.getInstance("SHA-256")
        var total = 0L
        var firstTwo = ByteArray(2)
        var firstRead = 0

        c.inputStream.use { input ->
          FileOutputStream(tmpFile).use { output ->
            val buf = ByteArray(32768)
            while (true) {
              val n = input.read(buf)
              if (n <= 0) break
              if (firstRead < 2) {
                val take = minOf(2 - firstRead, n)
                System.arraycopy(buf, 0, firstTwo, firstRead, take)
                firstRead += take
              }
              output.write(buf, 0, n)
              digest.update(buf, 0, n)
              total += n
            }
          }
        }

        if (total < 128 || firstTwo[0] != 0x1f.toByte() || firstTwo[1] != 0x8b.toByte()) {
          tmpFile.delete()
          throw IllegalStateException("下载内容不是有效的 .tar.gz 压缩包（可能权限不足或文件损坏，大小 ${total}B）")
        }

        if (finalFile.exists()) finalFile.delete()
        if (!tmpFile.renameTo(finalFile)) {
          tmpFile.copyTo(finalFile, overwrite = true)
          tmpFile.delete()
        }

        val shaHex = digest.digest().joinToString("") { "%02x".format(it) }
        val nowMs = System.currentTimeMillis()
        val metaObj = JSONObject().apply {
          put("tagName", tagName)
          put("releaseName", releaseName)
          put("assetName", assetName)
          put("repoSlug", slug)
          put("size", total)
          put("sha256", shaHex)
          put("downloadedAt", nowMs)
        }
        File(finalFile.absolutePath + ".meta.json").writeText(metaObj.toString(), Charsets.UTF_8)

        return mapOf(
          "downloaded" to true,
          "localPath" to finalFile.absolutePath,
          "fileName" to finalFile.name,
          "assetName" to assetName,
          "tagName" to tagName,
          "size" to total,
          "sha256" to shaHex,
          "downloadedAt" to nowMs
        )
      }
      throw IllegalStateException("下载重定向次数过多")
    } finally {
      conn?.disconnect()
    }
  }
}
