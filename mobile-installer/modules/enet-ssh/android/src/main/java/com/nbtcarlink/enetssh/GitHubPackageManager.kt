package com.nbtcarlink.enetssh

import android.content.Context
import android.util.Base64
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.InputStream
import java.net.HttpURLConnection
import java.net.URL
import java.security.KeyFactory
import java.security.MessageDigest
import java.security.PublicKey
import java.security.Signature
import java.security.spec.X509EncodedKeySpec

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
  private const val USER_AGENT = "NBT-CarLink-Installer/1.3.0"
  private val REVOKED_TAGS = setOf("v0.9.1")

  // Official chooleys/nbt-car ECDSA P-256 public key (SPKI DER Base64; private key stays offline only!)
  // SHA-256 fingerprint: a816ce090a1095c7da7bc3074ed29e6774fcfe542c76d772c9480dd09c7c048a
  private const val OFFICIAL_PUBLIC_KEY_DER_B64 =
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEha/wdk+RuSTgxwjvDKGFKHPYfYHZ7R6ZLaQQXIBRIvq8nzx6xJUDcoc3+FP7CZmAjl2A51aUxSXoG4qL6OK9Kg=="

  private val officialPublicKey: PublicKey by lazy {
    val der = Base64.decode(OFFICIAL_PUBLIC_KEY_DER_B64, Base64.DEFAULT)
    KeyFactory.getInstance("EC").generatePublic(X509EncodedKeySpec(der))
  }

  fun verifyStreamSignature(stream: InputStream, sigBase64: String): Boolean {
    return try {
      val cleanB64 = sigBase64.replace(Regex("\\s+"), "")
      if (cleanB64.isEmpty()) return false
      val sigBytes = Base64.decode(cleanB64, Base64.DEFAULT)
      val verifier = Signature.getInstance("SHA256withECDSA")
      verifier.initVerify(officialPublicKey)
      val buf = ByteArray(16384)
      while (true) {
        val n = stream.read(buf)
        if (n <= 0) break
        verifier.update(buf, 0, n)
      }
      verifier.verify(sigBytes)
    } catch (_: Throwable) {
      false
    }
  }

  fun verifyFileSignatureStatus(file: File, companionSigFile: File = File(file.absolutePath + ".sig")): String {
    if (!file.isFile || !companionSigFile.isFile || companionSigFile.length() == 0L) {
      return "unsigned"
    }
    return try {
      val sigB64 = companionSigFile.readText(Charsets.UTF_8).trim()
      FileInputStream(file).use { fis ->
        if (verifyStreamSignature(fis, sigB64)) "verified" else "invalid"
      }
    } catch (_: Throwable) {
      "invalid"
    }
  }

  private fun downloadSmallText(urlStr: String): String? {
    if (urlStr.isBlank()) return null
    var currentUrl = urlStr
    var conn: HttpURLConnection? = null
    var hop = 0
    return try {
      while (hop < 6) {
        hop++
        conn?.disconnect()
        val c = (URL(currentUrl).openConnection() as HttpURLConnection).apply {
          requestMethod = "GET"
          connectTimeout = 10000
          readTimeout = 15000
          instanceFollowRedirects = false
          setRequestProperty("User-Agent", USER_AGENT)
        }
        conn = c
        val code = c.responseCode
        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
          val loc = c.getHeaderField("Location") ?: return null
          currentUrl = URL(URL(currentUrl), loc).toString()
          continue
        }
        if (code !in 200..299) return null
        return c.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText().trim() }
      }
      null
    } catch (_: Throwable) {
      null
    } finally {
      conn?.disconnect()
    }
  }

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
      val sigStatus = verifyFileSignatureStatus(file)
      mapOf(
        "localPath" to file.absolutePath,
        "fileName" to file.name,
        "assetName" to meta.optString("assetName", file.name),
        "tagName" to tag,
        "releaseName" to meta.optString("releaseName", ""),
        "repoSlug" to repo,
        "size" to file.length(),
        "sha256" to meta.optString("sha256", ""),
        "sigStatus" to sigStatus,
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
    val sig = File(target.absolutePath + ".sig")
    if (sig.exists()) sig.delete()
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
        val sigUrlByName = mutableMapOf<String, String>()
        for (j in 0 until assetsArr.length()) {
          val a = assetsArr.getJSONObject(j)
          val name = a.optString("name", "")
          if (name.endsWith(".sig", true)) {
            sigUrlByName[name] = a.optString("browser_download_url", "")
          }
        }
        val matchedAssets = mutableListOf<Map<String, Any?>>()

        for (j in 0 until assetsArr.length()) {
          val a = assetsArr.getJSONObject(j)
          val name = a.optString("name", "")
          if (!name.endsWith(".tar.gz", true) && !name.endsWith(".tgz", true)) continue
          val localFile = targetPackageFile(ctx, normRepo, tagName, name)
          val isDownloaded = localFile.isFile && localFile.length() > 0L
          val sigUrl = sigUrlByName["$name.sig"] ?: ""
          val sigStatus = if (isDownloaded) verifyFileSignatureStatus(localFile) else "unsigned"
          matchedAssets.add(
            mapOf(
              "id" to a.optLong("id", 0L),
              "name" to name,
              "size" to a.optLong("size", 0L),
              "browserDownloadUrl" to a.optString("browser_download_url", ""),
              "sigDownloadUrl" to sigUrl,
              "hasSignature" to sigUrl.isNotBlank(),
              "sigStatus" to sigStatus,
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
    repoSlug: String = DEFAULT_REPO_SLUG,
    sigDownloadUrl: String = ""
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
        val sigFile = File(finalFile.absolutePath + ".sig")
        if (sigFile.exists()) sigFile.delete()
        var sigStatus = "unsigned"
        val effectiveSigUrl = sigDownloadUrl.trim().ifEmpty {
          if (normRepo == DEFAULT_REPO_SLUG) "$browserDownloadUrl.sig" else ""
        }
        if (effectiveSigUrl.isNotEmpty()) {
          val sigText = downloadSmallText(effectiveSigUrl)
          if (!sigText.isNullOrBlank()) {
            sigFile.writeText(sigText, Charsets.UTF_8)
            sigStatus = verifyFileSignatureStatus(finalFile, sigFile)
            if (sigStatus == "invalid") {
              finalFile.delete()
              sigFile.delete()
              throw IllegalStateException("官方数字签名校验失败！该安装包可能已被第三方篡改或下载损坏，已自动拦截删除。")
            }
          }
        }

        val nowMs = System.currentTimeMillis()
        val metaObj = JSONObject().apply {
          put("tagName", tagName)
          put("releaseName", releaseName)
          put("assetName", assetName)
          put("repoSlug", normRepo)
          put("size", total)
          put("sha256", shaHex)
          put("sigStatus", sigStatus)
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
          "sigStatus" to sigStatus,
          "downloadedAt" to nowMs
        )
      }
      throw IllegalStateException("下载重定向次数过多")
    } finally {
      conn?.disconnect()
    }
  }
}
