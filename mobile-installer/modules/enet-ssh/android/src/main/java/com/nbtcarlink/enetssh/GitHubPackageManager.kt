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
 * Multi-Repository GitHub Releases Manager + Persistent Offline Package Cache.
 *
 * - Default repo: chooleys/nbt-car (CarLife+ head-unit daemon & ID6 plugin)
 * - Supports any public GitHub repo (owner/repo) so the app can pre-download and deploy
 *   other BMW NBT EVO / QNX head-unit programs offline.
 */
object GitHubPackageManager {

  const val DEFAULT_REPO_SLUG = "chooleys/nbt-car"
  const val REPO_SLUG = DEFAULT_REPO_SLUG
  private const val PACKAGES_DIR = "packages"
  private const val USER_AGENT = "NBT-CarLink-Installer/1.1.0"
  private val REVOKED_TAGS = setOf("v0.9.1")

  private fun packagesDir(ctx: Context): File {
    val dir = File(ctx.filesDir, PACKAGES_DIR)
    if (!dir.exists()) dir.mkdirs()
    return dir
  }

  private fun normalizeRepoSlug(repoSlug: String?): String {
    val clean = (repoSlug ?: "").trim()
      .removePrefix("https://github.com/")
      .removePrefix("http://github.com/")
      .removePrefix("github.com/")
      .removeSuffix(".git")
      .trim('/')
    return if (clean.matches(Regex("^[a-zA-Z0-9._-]+/[a-zA-Z0-9._-]+$"))) clean else DEFAULT_REPO_SLUG
  }

  private fun sanitizeTokenForFile(s: String): String {
    return s.replace(Regex("[^a-zA-Z0-9._-]"), "_").take(80).ifEmpty { "pkg" }
  }

  private fun targetPackageFile(ctx: Context, repoSlug: String, tagName: String, assetName: String): File {
    val normRepo = normalizeRepoSlug(repoSlug)
    val safeTag = sanitizeTokenForFile(tagName)
    val safeName = sanitizeTokenForFile(assetName)
    return if (normRepo == DEFAULT_REPO_SLUG) {
      File(packagesDir(ctx), "${safeTag}__${safeName}")
    } else {
      val safeRepo = sanitizeTokenForFile(normRepo.replace("/", "_"))
      File(packagesDir(ctx), "${safeRepo}__${safeTag}__${safeName}")
    }
  }

  fun listLocalPackages(ctx: Context): List<Map<String, Any?>> {
    val dir = packagesDir(ctx)
    val files = dir.listFiles()?.filter {
      it.isFile && (
        it.name.endsWith(".tar.gz", true) ||
          it.name.endsWith(".tgz", true) ||
          it.name.endsWith(".zip", true) ||
          it.name.endsWith(".bin", true)
      )
    }?.sortedByDescending { it.lastModified() } ?: emptyList()

    return files.mapNotNull { file ->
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
      val tag = meta.optString("tagName", "本地包")
      val repo = normalizeRepoSlug(meta.optString("repoSlug", DEFAULT_REPO_SLUG))
      if (repo == DEFAULT_REPO_SLUG && (tag in REVOKED_TAGS || file.name.startsWith("v0.9.1__"))) {
        try {
          if (metaFile.exists()) metaFile.delete()
          file.delete()
        } catch (_: Throwable) {}
        return@mapNotNull null
      }
      mapOf(
        "localPath" to file.absolutePath,
        "fileName" to file.name,
        "assetName" to meta.optString("assetName", file.name),
        "tagName" to tag,
        "releaseName" to meta.optString("releaseName", ""),
        "repoSlug" to repo,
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

  fun fetchReleases(ctx: Context, repoSlug: String = DEFAULT_REPO_SLUG): List<Map<String, Any?>> {
    val normRepo = normalizeRepoSlug(repoSlug)
    val url = URL("https://api.github.com/repos/$normRepo/releases?per_page=20")
    val conn = (url.openConnection() as HttpURLConnection).apply {
      requestMethod = "GET"
      connectTimeout = 15000
      readTimeout = 20000
      setRequestProperty("Accept", "application/vnd.github+json")
      setRequestProperty("X-GitHub-Api-Version", "2022-11-28")
      setRequestProperty("User-Agent", USER_AGENT)
    }

    try {
      val code = conn.responseCode
      if (code == 403) {
        throw IllegalStateException("GitHub API 暂时限流（HTTP 403），请稍后再试。")
      }
      if (code == 404) {
        throw IllegalStateException("未找到仓库 $normRepo（HTTP 404），请确认仓库名称正确且为公开仓库。")
      }
      if (code !in 200..299) {
        val errText = try {
          conn.errorStream?.bufferedReader()?.use { it.readText() } ?: ""
        } catch (_: Throwable) {
          ""
        }
        throw IllegalStateException("拉取在线版本列表失败（HTTP $code）：${errText.take(160)}")
      }

      val body = conn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
      val arr = JSONArray(body)
      val out = mutableListOf<Map<String, Any?>>()

      for (i in 0 until arr.length()) {
        val rel = arr.getJSONObject(i)
        if (rel.optBoolean("draft", false)) continue
        val tagName = rel.optString("tag_name", "")
        if (normRepo == DEFAULT_REPO_SLUG && tagName in REVOKED_TAGS) continue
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
          val localFile = targetPackageFile(ctx, normRepo, tagName, name)
          val isDownloaded = localFile.isFile && localFile.length() > 0L
          matchedAssets.add(
            mapOf(
              "id" to a.optLong("id", 0L),
              "name" to name,
              "size" to a.optLong("size", 0L),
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
              "repoSlug" to normRepo,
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
    tagName: String,
    releaseName: String,
    assetName: String,
    browserDownloadUrl: String,
    repoSlug: String = DEFAULT_REPO_SLUG
  ): Map<String, Any?> {
    if (browserDownloadUrl.isBlank()) {
      throw IllegalArgumentException("下载地址为空")
    }
    val normRepo = normalizeRepoSlug(repoSlug)

    var currentUrl = browserDownloadUrl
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
        }
        conn = c
        val code = c.responseCode
        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
          val loc = c.getHeaderField("Location")
            ?: throw IllegalStateException("下载重定向缺少 Location 头（HTTP $code）")
          currentUrl = URL(URL(currentUrl), loc).toString()
          continue
        }
        if (code !in 200..299) {
          throw IllegalStateException("下载车机包失败（HTTP $code）")
        }

        val finalFile = targetPackageFile(ctx, normRepo, tagName, assetName)
        val tmpFile = File(finalFile.absolutePath + ".part")
        if (tmpFile.exists()) tmpFile.delete()

        val digest = MessageDigest.getInstance("SHA-256")
        var total = 0L
        val firstTwo = ByteArray(2)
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
          throw IllegalStateException("下载内容不是有效的 .tar.gz 压缩包（大小 ${total}B）")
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
          put("repoSlug", normRepo)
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
          "releaseName" to releaseName,
          "repoSlug" to normRepo,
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
