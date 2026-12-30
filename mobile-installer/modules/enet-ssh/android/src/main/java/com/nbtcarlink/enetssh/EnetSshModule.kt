package com.nbtcarlink.enetssh

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.content.res.AssetManager
import android.net.ConnectivityManager
import android.net.LinkProperties
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.provider.Settings
import com.jcraft.jsch.ChannelExec
import com.jcraft.jsch.ChannelSftp
import com.jcraft.jsch.JSch
import com.jcraft.jsch.KeyPair
import com.jcraft.jsch.Logger
import com.jcraft.jsch.Session
import com.jcraft.jsch.SocketFactory
import com.jcraft.jsch.UIKeyboardInteractive
import com.jcraft.jsch.UserInfo
import expo.modules.kotlin.exception.CodedException
import expo.modules.kotlin.modules.Module
import expo.modules.kotlin.modules.ModuleDefinition
import java.io.BufferedReader
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.InputStream
import java.io.InputStreamReader
import java.io.OutputStream
import java.util.zip.GZIPInputStream
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.HttpURLConnection
import java.net.Inet4Address
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.Socket
import java.net.URL
import java.security.MessageDigest
import java.util.Collections
import java.util.Properties
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference

/**
 * Expo SDK 58 Native Module for BMW NBT EVO (ID5/ID6 QNX) ENET discovery, SSH, and SFTP.
 *
 * Supports both:
 *  - OPPO/Android Ethernet Tethering (DHCP /24 subnet such as 10.x.x.x/24 on eth0)
 *  - Classic BMW ENET static link-local subnet (169.254.0.0/16 -> 169.254.199.99)
 *  - Optional fallback to local Wi-Fi routes if head unit is on the same LAN / CarPlay AP
 */
class EnetSshModule : Module() {
  companion object {
    private val BUNDLE_ASSET_CANDIDATES = listOf(
      "nbt-carlink-qnx-armv7.tgz",
      "nbt-carlink-qnx-armv7.tar.gz",
      "nbt-carlink-qnx-armv7.tar"
    )
    // Standard BMW ZGW / ENET UDP identification request payload on UDP port 6811
    private val BMW_ENET_DISCOVERY_PAYLOAD = byteArrayOf(0x00, 0x00, 0x00, 0x00, 0x00, 0x11)
    private val PROCESS_BIND_LOCK = Any()
  }

  private data class RouteCandidate(
    val network: Network,
    val interfaceName: String,
    val transportLabel: String,
    val isEthernet: Boolean,
    val localIp: Inet4Address,
    val prefixLength: Int
  ) {
    val localIpStr: String get() = localIp.hostAddress ?: ""
    val cidr: String get() = "$localIpStr/$prefixLength"
  }

  override fun definition() = ModuleDefinition {
    Name("EnetSsh")

    AsyncFunction("copyToClipboard") { text: String ->
      val ctx = requireContext()
      val cm = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
      cm.setPrimaryClip(ClipData.newPlainText("CarLink日志", text))
      return@AsyncFunction true
    }

    AsyncFunction("getOrCreateAppSshKey") { regenerate: Boolean ->
      try {
        val ctx = requireContext()
        val privFile = File(ctx.filesDir, "nbt_carlink_id_ecdsa")
        val pubFile = File(ctx.filesDir, "nbt_carlink_id_ecdsa.pub")

        var created = false
        if (regenerate || !privFile.isFile || !pubFile.isFile || privFile.length() == 0L || pubFile.length() == 0L) {
          JSch.setConfig("ssh-ed25519", "com.jcraft.jsch.bc.SignatureEd25519")
    JSch.setConfig("xdh", "com.jcraft.jsch.bc.XDH")
    JSch.setConfig("keypairgen.eddsa", "com.jcraft.jsch.bc.KeyPairGenEdDSA")
    JSch.setConfig("keypairgen_fromprivate.eddsa", "com.jcraft.jsch.bc.KeyPairGenEdDSA")
    JSch.setConfig("chacha20-poly1305@openssh.com", "com.jcraft.jsch.bc.ChaCha20Poly1305")

    val jsch = JSch()
          val kpair = KeyPair.genKeyPair(jsch, KeyPair.ECDSA, 256)
          try {
            kpair.writePrivateKey(privFile.absolutePath)
            kpair.writePublicKey(pubFile.absolutePath, "nbt-carlink")
          } finally {
            kpair.dispose()
          }
          created = true
        }

        val publicKeyLine = pubFile.readText(Charsets.UTF_8).trim()
        return@AsyncFunction mapOf(
          "privateKeyPath" to privFile.absolutePath,
          "publicKey" to publicKeyLine,
          "algorithm" to "ecdsa-sha2-nistp256",
          "created" to created
        )
      } catch (e: Exception) {
        throw CodedException("ERR_SSH_KEYGEN", "生成本机 SSH 密钥失败：${e.message ?: e}", e)
      }
    }

    AsyncFunction("openNetworkSettings") {
      try {
        val ctx = requireContext()
        val intent = Intent(Settings.ACTION_WIRELESS_SETTINGS).apply {
          addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        ctx.startActivity(intent)
        return@AsyncFunction true
      } catch (_: Exception) {
        return@AsyncFunction false
      }
    }

    AsyncFunction("getCarLifeBridgeStatus") {
      val ctx = requireContext()
      return@AsyncFunction CarLifeBridge.getStatus(ctx)
    }

    AsyncFunction("startCarLifeWirelessBridge") { huIp: String, killFirst: Boolean ->
      val ctx = requireContext()
      return@AsyncFunction CarLifeBridge.start(ctx, huIp, killFirst)
    }

    AsyncFunction("stopCarLifeWirelessBridge") {
      return@AsyncFunction CarLifeBridge.stop()
    }

    AsyncFunction("launchVendorCarAppOnly") { killFirst: Boolean ->
      val ctx = requireContext()
      return@AsyncFunction CarLifeBridge.launchVendorCarApp(ctx, killFirst)
    }

    AsyncFunction("getAutoConnectStatus") {
      val ctx = requireContext()
      return@AsyncFunction CarLifeAutoService.getAutoConnectStatus(ctx)
    }

    AsyncFunction("setAutoConnectEnabled") { enabled: Boolean, preferredHuIp: String ->
      val ctx = requireContext()
      CarLifeAutoService.setAutoEnabled(ctx, enabled, preferredHuIp)
      return@AsyncFunction CarLifeAutoService.getAutoConnectStatus(ctx)
    }

    AsyncFunction("saveBmwWifiSuggestion") { ssid: String, passphrase: String ->
      val ctx = requireContext()
      return@AsyncFunction CarLifeAutoService.saveBmwWifiSuggestion(ctx, ssid, passphrase)
    }

    AsyncFunction("requestOverlayPermission") {
      val ctx = requireContext()
      return@AsyncFunction CarLifeAutoService.requestOverlayPermission(ctx)
    }

    AsyncFunction("requestBatteryExemption") {
      val ctx = requireContext()
      return@AsyncFunction CarLifeAutoService.requestBatteryExemption(ctx)
    }

    AsyncFunction("fetchGitHubReleases") {
      try {
        val ctx = requireContext()
        return@AsyncFunction GitHubPackageManager.fetchReleases(ctx)
      } catch (e: Exception) {
        throw CodedException("ERR_GITHUB_RELEASES", e.message ?: e.toString(), e)
      }
    }

    AsyncFunction("fetchGitHubReleasesForRepo") { repoSlug: String ->
      try {
        val ctx = requireContext()
        return@AsyncFunction GitHubPackageManager.fetchReleases(ctx, repoSlug)
      } catch (e: Exception) {
        throw CodedException("ERR_GITHUB_RELEASES", e.message ?: e.toString(), e)
      }
    }

    AsyncFunction("downloadGitHubReleaseAsset") {
      tagName: String,
      releaseName: String,
      assetName: String,
      browserDownloadUrl: String ->
      try {
        val ctx = requireContext()
        return@AsyncFunction GitHubPackageManager.downloadReleaseAsset(
          ctx, tagName, releaseName, assetName, browserDownloadUrl
        )
      } catch (e: Exception) {
        throw CodedException("ERR_GITHUB_DOWNLOAD", e.message ?: e.toString(), e)
      }
    }

    AsyncFunction("downloadGitHubReleaseAssetForRepo") {
      repoSlug: String,
      tagName: String,
      releaseName: String,
      assetName: String,
      browserDownloadUrl: String ->
      try {
        val ctx = requireContext()
        return@AsyncFunction GitHubPackageManager.downloadReleaseAsset(
          ctx, tagName, releaseName, assetName, browserDownloadUrl, repoSlug
        )
      } catch (e: Exception) {
        throw CodedException("ERR_GITHUB_DOWNLOAD", e.message ?: e.toString(), e)
      }
    }

    AsyncFunction("downloadGitHubReleaseAssetWithSig") {
      repoSlug: String,
      tagName: String,
      releaseName: String,
      assetName: String,
      browserDownloadUrl: String,
      sigDownloadUrl: String ->
      try {
        val ctx = requireContext()
        return@AsyncFunction GitHubPackageManager.downloadReleaseAsset(
          ctx, tagName, releaseName, assetName, browserDownloadUrl, repoSlug, sigDownloadUrl
        )
      } catch (e: Exception) {
        throw CodedException("ERR_GITHUB_DOWNLOAD", e.message ?: e.toString(), e)
      }
    }

    AsyncFunction("verifyLocalPackageSignature") { localPath: String ->
      val clean = localPath.removePrefix("file://").trim()
      val file = File(clean)
      return@AsyncFunction GitHubPackageManager.verifyFileSignatureStatus(file)
    }

    AsyncFunction("getAppPrefsJson") { key: String ->
      val ctx = requireContext()
      val prefs = ctx.getSharedPreferences("nbt_deployer_prefs", Context.MODE_PRIVATE)
      return@AsyncFunction prefs.getString(key, "") ?: ""
    }

    AsyncFunction("setAppPrefsJson") { key: String, value: String ->
      val ctx = requireContext()
      val prefs = ctx.getSharedPreferences("nbt_deployer_prefs", Context.MODE_PRIVATE)
      prefs.edit().putString(key, value).apply()
      return@AsyncFunction true
    }

    AsyncFunction("listLocalPackages") {
      val ctx = requireContext()
      return@AsyncFunction GitHubPackageManager.listLocalPackages(ctx)
    }

    AsyncFunction("deleteLocalPackage") { localPath: String ->
      val ctx = requireContext()
      return@AsyncFunction GitHubPackageManager.deleteLocalPackage(ctx, localPath)
    }

    AsyncFunction("getBundledPayloadInfo") {
      try {
        val ctx = requireContext()
        val am = ctx.assets
        val metaJson = try {
          am.open("bundle-meta.json").bufferedReader().use { it.readText() }
        } catch (_: Exception) {
          "{}"
        }

        val assetName = resolveBundleAssetName(am)
        if (assetName == null) {
          return@AsyncFunction mapOf(
            "available" to false,
            "assetName" to "",
            "size" to 0L,
            "sha256" to "",
            "sigStatus" to "unsigned",
            "metaJson" to metaJson
          )
        }

        val digest = MessageDigest.getInstance("SHA-256")
        var total = 0L
        val buf = ByteArray(16384)
        am.open(assetName).use { input ->
          while (true) {
            val n = input.read(buf)
            if (n <= 0) break
            digest.update(buf, 0, n)
            total += n
          }
        }
        val shaHex = digest.digest().joinToString("") { "%02x".format(it) }
        val sigText = try {
          am.open("$assetName.sig").bufferedReader(Charsets.UTF_8).use { it.readText().trim() }
        } catch (_: Exception) {
          ""
        }
        val sigStatus = if (sigText.isBlank()) {
          "unsigned"
        } else {
          val ok = try {
            am.open(assetName).use { input ->
              GitHubPackageManager.verifyStreamSignature(input, sigText)
            }
          } catch (_: Exception) {
            false
          }
          if (ok) "verified" else "invalid"
        }
        return@AsyncFunction mapOf(
          "available" to true,
          "assetName" to assetName,
          "size" to total,
          "sha256" to shaHex,
          "sigStatus" to sigStatus,
          "metaJson" to metaJson
        )
      } catch (e: Exception) {
        throw CodedException("ERR_BUNDLE_INFO", e.message ?: "读取内置离线包信息失败", e)
      }
    }

    AsyncFunction("extractBundledPayload") {
      try {
        val ctx = requireContext()
        val am = ctx.assets
        val assetName = resolveBundleAssetName(am)
          ?: throw IllegalStateException("APK 内未找到离线车机包资源")
        val outFile = File(ctx.cacheDir, "nbt-carlink-bundled.tar.gz")

        am.open(assetName).use { input ->
          FileOutputStream(outFile).use { output ->
            input.copyTo(output)
          }
        }

        return@AsyncFunction mapOf(
          "localPath" to outFile.absolutePath,
          "size" to outFile.length()
        )
      } catch (e: Exception) {
        throw CodedException("ERR_BUNDLE_EXTRACT", e.message ?: "解压内置离线包失败", e)
      }
    }

    AsyncFunction("writeCacheTextFile") { filename: String, content: String ->
      try {
        val ctx = requireContext()
        val safeName = File(filename).name
        val outFile = File(ctx.cacheDir, safeName)
        outFile.writeText(content, Charsets.UTF_8)
        return@AsyncFunction mapOf(
          "localPath" to outFile.absolutePath,
          "fileUri" to "file://${outFile.absolutePath}"
        )
      } catch (e: Exception) {
        throw CodedException("ERR_CACHE_WRITE", e.message ?: "写入缓存文件失败", e)
      }
    }

    AsyncFunction("downloadToCache") { urlStr: String, filename: String ->
      try {
        val ctx = requireContext()
        val safeName = File(filename).name
        val outFile = File(ctx.cacheDir, safeName)
        var currentUrl = urlStr
        var redirects = 0
        var conn: HttpURLConnection

        while (true) {
          conn = (URL(currentUrl).openConnection() as HttpURLConnection).apply {
            instanceFollowRedirects = true
            connectTimeout = 15000
            readTimeout = 60000
            setRequestProperty("User-Agent", "NBT-CarLink-Installer/0.4")
          }
          val code = conn.responseCode
          if (code in 300..399 && redirects < 5) {
            val loc = conn.getHeaderField("Location") ?: break
            conn.disconnect()
            currentUrl = loc
            redirects++
            continue
          }
          if (code !in 200..299) {
            conn.disconnect()
            throw IllegalStateException("下载失败 (HTTP $code)")
          }
          break
        }

        try {
          conn.inputStream.use { input ->
            FileOutputStream(outFile).use { output ->
              input.copyTo(output)
            }
          }
        } finally {
          conn.disconnect()
        }

        return@AsyncFunction mapOf(
          "localPath" to outFile.absolutePath,
          "size" to outFile.length()
        )
      } catch (e: Exception) {
        throw CodedException("ERR_DOWNLOAD", e.message ?: "下载安装包失败", e)
      }
    }

    AsyncFunction("probeEnetInterface") {
      try {
        val routes = enumerateCandidateRoutes(waitForEthernetMs = 2000)
        val ethRoutes = routes.filter { it.isEthernet }
        if (ethRoutes.isEmpty()) {
          return@AsyncFunction mapOf(
            "connected" to false,
            "interfaceName" to null,
            "ipv4Addresses" to emptyList<String>()
          )
        }
        return@AsyncFunction mapOf(
          "connected" to true,
          "interfaceName" to ethRoutes.first().interfaceName,
          "ipv4Addresses" to ethRoutes.map { it.cidr }
        )
      } catch (e: Exception) {
        throw CodedException("ERR_ENET_PROBE", e.message ?: "探测有线网卡失败", e)
      }
    }

    /**
     * Full multi-subnet BMW ENET auto-discovery:
     *  1. Enumerates ALL active Ethernet (and Wi-Fi) interfaces with IPv4/CIDR.
     *  2. Sends directed UDP 6811 discovery broadcast on each Ethernet subnet (e.g. 10.96.152.255 AND 169.254.255.255).
     *  3. Fast parallel /24 scan on active Ethernet subnet for both SSH (port 22/31) and BMW ZGW diagnostic port (6801).
     *  4. Also checks standard NBT EVO link-local IPs if on 169.254.x.x.
     */
    AsyncFunction("discoverHeadUnitSsh") { preferredHost: String, preferredPort: Int ->
      try {
        val routes = enumerateCandidateRoutes(waitForEthernetMs = 2000)
        val ethRoutes = routes.filter { it.isEthernet }
        val routeSummaries = routes.map { "${it.interfaceName}(${it.transportLabel}): ${it.cidr}" }

        if (routes.isEmpty()) {
          return@AsyncFunction mapOf(
            "ethernetConnected" to false,
            "interfaceName" to null,
            "ipv4Addresses" to emptyList<String>(),
            "routes" to emptyList<String>(),
            "isLinkLocalSubnet" to false,
            "discoveredHosts" to emptyList<String>(),
            "bmwGatewayHosts" to emptyList<String>(),
            "sshFound" to false,
            "sshHost" to null,
            "sshPort" to 22,
            "sshBanner" to "",
            "sshInterface" to null,
            "sshCandidates" to emptyList<Map<String, Any>>()
          )
        }

        val primaryEth = ethRoutes.firstOrNull()
        val isLinkLocal = ethRoutes.any { it.localIpStr.startsWith("169.254.") }

        val udpHosts = linkedSetOf<String>()
        val bmwGateways = linkedSetOf<String>()
        val allSshEndpoints = mutableListOf<SshEndpoint>()
        val seenSshKeys = linkedSetOf<String>()

        val portsToCheck = linkedSetOf<Int>()
        if (preferredPort in 1..65535) portsToCheck.add(preferredPort)
        portsToCheck.add(22)
        portsToCheck.add(31)

        // Prioritize Ethernet routes first, then Wi-Fi (e.g. CarPlay AP 172.16.224.x)
        val scanOrder = ethRoutes + routes.filter { !it.isEthernet }

        for (route in scanOrder) {
          // Step A: Directed UDP 6811 BMW ZGW discovery on this route's broadcast + 169.254.255.255
          val bcastTargets = linkedSetOf<String>()
          computeDirectedBroadcast(route.localIp, route.prefixLength)?.let { bcastTargets.add(it) }
          if (route.isEthernet) {
            bcastTargets.add("255.255.255.255")
            if (route.localIpStr.startsWith("169.254.")) {
              bcastTargets.add("169.254.255.255")
            }
          }
          val udpReplies = discoverBmwEnetUdp(route, bcastTargets.toList())
          udpHosts.addAll(udpReplies)

          // Step B: Fast check of direct candidate IPs reachable on this route
          val directHosts = linkedSetOf<String>()
          if (preferredHost.isNotBlank() && isSameSubnet(route, preferredHost.trim())) {
            directHosts.add(preferredHost.trim())
          }
          directHosts.addAll(udpReplies)
          if (route.localIpStr.startsWith("169.254.")) {
            directHosts.add("169.254.199.99")
            directHosts.add("169.254.199.119")
            directHosts.add("169.254.107.10")
          } else if (route.localIpStr.startsWith("160.48.")) {
            directHosts.add("160.48.199.99")
          } else if (route.localIpStr.startsWith("172.16.224.")) {
            directHosts.add("172.16.224.1")
          } else if (route.localIpStr.startsWith("172.16.222.")) {
            directHosts.add("172.16.222.1")
          }

          for (h in directHosts) {
            if (h == route.localIpStr) continue
            for (p in portsToCheck) {
              val banner = probeSshBanner(route, h, p, timeoutMs = 600)
              if (banner != null) {
                val key = "$h:$p"
                if (seenSshKeys.add(key)) {
                  allSshEndpoints.add(SshEndpoint(h, p, banner, route.interfaceName))
                }
                break
              }
            }
            if (probeTcpOpen(route, h, 6801, timeoutMs = 450)) {
              bmwGateways.add(h)
            }
          }

          // Step C: If this is an Ethernet /24 (or smaller) DHCP/tethering subnet (like 10.96.152.x/24),
          // run a fast 32-thread parallel scan of ALL .1..254 hosts so BOTH hu-omap (e.g. .152) and
          // hu-jacinto (e.g. .61) are discovered instead of stopping at the lowest IP!
          if (route.isEthernet && !route.localIpStr.startsWith("169.254.")) {
            val scanRes = parallelScanSlash24(route, portsToCheck.toList(), preferredHost.trim())
            bmwGateways.addAll(scanRes.gateways6801)
            for (ep in scanRes.sshEndpoints) {
              val key = "${ep.host}:${ep.port}"
              if (seenSshKeys.add(key)) {
                allSshEndpoints.add(ep)
              }
            }
            if (allSshEndpoints.isNotEmpty()) break
          } else if (allSshEndpoints.isNotEmpty()) {
            break
          }
        }

        // Order candidates: preferredHost first, non-gateway IPs next, higher last octet first (hu-omap > hu-jacinto)
        val sortedEndpoints = allSshEndpoints.sortedWith(
          compareByDescending<SshEndpoint> { it.host == preferredHost.trim() }
            .thenByDescending { it.host !in bmwGateways }
            .thenByDescending { it.host.substringAfterLast('.', "0").toIntOrNull() ?: 0 }
        )
        val best = sortedEndpoints.firstOrNull()

        return@AsyncFunction mapOf(
          "ethernetConnected" to ethRoutes.isNotEmpty(),
          "interfaceName" to (best?.interfaceName ?: primaryEth?.interfaceName ?: routes.first().interfaceName),
          "ipv4Addresses" to ethRoutes.map { it.cidr },
          "routes" to routeSummaries,
          "isLinkLocalSubnet" to isLinkLocal,
          "discoveredHosts" to udpHosts.toList(),
          "bmwGatewayHosts" to bmwGateways.toList(),
          "sshFound" to (best != null),
          "sshHost" to best?.host,
          "sshPort" to (best?.port ?: 22),
          "sshBanner" to (best?.banner ?: ""),
          "sshInterface" to best?.interfaceName,
          "sshCandidates" to sortedEndpoints.map {
            mapOf(
              "host" to it.host,
              "port" to it.port,
              "banner" to it.banner,
              "interfaceName" to it.interfaceName
            )
          }
        )
      } catch (e: Exception) {
        throw CodedException("ERR_ENET_DISCOVER", e.message ?: "自动搜索车机失败", e)
      }
    }

    AsyncFunction("execOverEnet") { config: Map<String, Any?>, command: String ->
      try {
        val parsed = parseSshConfig(config)
        val wrapped = wrapForHuOmap(command)
        return@AsyncFunction runSshCommand(parsed, wrapped)
      } catch (e: Exception) {
        throw CodedException("ERR_SSH_EXEC", formatFriendlySshError(e), e)
      }
    }

    AsyncFunction("uploadFileOverEnet") {
      config: Map<String, Any?>,
      localFilePath: String,
      remoteFilePath: String ->
      try {
        val parsed = parseSshConfig(config)
        val cleanLocal = localFilePath.removePrefix("file://")
        val file = File(cleanLocal)
        if (!file.exists() || !file.isFile) {
          throw IllegalArgumentException("本地安装包不存在: $cleanLocal")
        }

        val nodeProbe = runSshCommand(parsed, "uname -n")
        val nodeName = (nodeProbe["stdout"] as? String ?: "").trim()
        val resolvedRemote = if (nodeName.startsWith("hu-jacinto") && !remoteFilePath.startsWith("/net/hu-omap")) {
          "/net/hu-omap$remoteFilePath"
        } else {
          remoteFilePath
        }

        val lease = openBestSshSession(parsed)
        val session = lease.session
        val iface = lease.ifaceLabel
        var sftp: ChannelSftp? = null
        var execCh: ChannelExec? = null
        try {
          var uploadedVia = "sftp"
          try {
            sftp = session.openChannel("sftp") as ChannelSftp
            sftp.connect(parsed.timeoutMs)
            FileInputStream(file).use { fis ->
              sftp.put(fis, resolvedRemote, ChannelSftp.OVERWRITE)
            }
          } catch (_: Exception) {
            // Fallback for SSH bridges without SFTP subsystem: stream binary via exec `cat > path`
            sftp?.disconnect()
            sftp = null
            uploadedVia = "exec-stream"
            execCh = session.openChannel("exec") as ChannelExec
            val safeRemote = resolvedRemote.replace("'", "'\"'\"'")
            execCh.setCommand("cat > '$safeRemote'")
            val errBuf = ByteArrayOutputStream()
            execCh.setErrStream(errBuf)
            val remoteOut = execCh.outputStream
            execCh.connect(parsed.timeoutMs)
            FileInputStream(file).use { fis ->
              fis.copyTo(remoteOut, 16384)
              remoteOut.flush()
              remoteOut.close()
            }
            val deadline = System.currentTimeMillis() + 30000L
            while (!execCh.isClosed && System.currentTimeMillis() < deadline) {
              Thread.sleep(50)
            }
            if (execCh.exitStatus != 0) {
              throw IllegalStateException("exec 流式上传失败 (exit=${execCh.exitStatus}): ${errBuf.toString("UTF-8")}")
            }
          }
          return@AsyncFunction mapOf(
            "uploaded" to true,
            "bytes" to file.length(),
            "remotePath" to resolvedRemote,
            "interfaceName" to "$iface/$uploadedVia"
          )
        } finally {
          sftp?.disconnect()
          execCh?.disconnect()
          lease.cleanup()
        }
      } catch (e: Exception) {
        throw CodedException("ERR_SFTP_UPLOAD", formatFriendlySshError(e), e)
      }
    }

    AsyncFunction("uploadBundleFilesOverEnet") {
      config: Map<String, Any?>,
      localTgzPath: String,
      remoteStageDir: String ->
      try {
        val parsed = parseSshConfig(config)
        val cleanLocal = localTgzPath.removePrefix("file://")
        val file = File(cleanLocal)
        if (!file.exists() || !file.isFile) {
          throw IllegalArgumentException("本地安装包不存在: $cleanLocal")
        }

        // Unpack .tar.gz / .tgz right on Android so QNX hu-omap never needs `tar` or `gzip`
        val extractedEntries = mutableListOf<Pair<String, ByteArray>>()
        GZIPInputStream(FileInputStream(file)).use { gzis ->
          val header = ByteArray(512)
          while (true) {
            val readHdr = readFullyBytes(gzis, header, 0, 512)
            if (readHdr < 512) break
            var allZero = true
            for (b in header) {
              if (b.toInt() != 0) {
                allZero = false
                break
              }
            }
            if (allZero) break

            val nameRaw = extractTarString(header, 0, 100)
            val prefixRaw = extractTarString(header, 345, 155)
            val fullName = if (prefixRaw.isNotEmpty()) "$prefixRaw/$nameRaw" else nameRaw
            val sizeStr = extractTarString(header, 124, 12).trim()
            val fileSize = if (sizeStr.isEmpty()) 0L else sizeStr.toLong(8)
            val typeFlag = header[156].toInt().toChar()

            val data = ByteArray(fileSize.toInt())
            if (fileSize > 0) {
              val got = readFullyBytes(gzis, data, 0, fileSize.toInt())
              if (got < fileSize) {
                throw IllegalStateException("安装包解压不完整: $fullName")
              }
            }
            val pad = ((512 - (fileSize % 512)) % 512).toInt()
            if (pad > 0) {
              val skipBuf = ByteArray(pad)
              readFullyBytes(gzis, skipBuf, 0, pad)
            }

            val cleanRel = fullName.removePrefix("./").removePrefix("/")
            if (cleanRel.isNotEmpty() && !cleanRel.contains("..") && (typeFlag == '0' || typeFlag == '\u0000')) {
              extractedEntries.add(Pair(cleanRel, data))
            }
          }
        }
        if (extractedEntries.isEmpty()) {
          throw IllegalStateException("离线包内未解析到有效文件")
        }

        val nodeProbe = runSshCommand(parsed, "uname -n")
        val nodeName = (nodeProbe["stdout"] as? String ?: "").trim()
        val stageRoot = if (nodeName.startsWith("hu-jacinto") && !remoteStageDir.startsWith("/net/hu-omap")) {
          "/net/hu-omap$remoteStageDir"
        } else {
          remoteStageDir
        }

        // Pre-create all directories on hu-omap in one shot
        val parentDirs = extractedEntries.mapNotNull { (rel, _) ->
          val idx = rel.lastIndexOf('/')
          if (idx > 0) "$stageRoot/${rel.substring(0, idx)}" else stageRoot
        }.toSet()
        val mkdirScript = "rm -rf '$stageRoot' && mkdir -p " + parentDirs.joinToString(" ") { "'$it'" }
        runSshCommand(parsed, wrapForHuOmap(mkdirScript))

        // Upload every file cleanly over one reused SFTP session (with exec-stream fallback)
        val lease = openBestSshSession(parsed)
        val session = lease.session
        val iface = lease.ifaceLabel
        var sftp: ChannelSftp? = null
        var totalBytes = 0L
        var mode = "sftp"
        try {
          try {
            sftp = session.openChannel("sftp") as ChannelSftp
            sftp.connect(parsed.timeoutMs)
            for ((rel, data) in extractedEntries) {
              val remotePath = "$stageRoot/$rel"
              sftp.put(data.inputStream(), remotePath, ChannelSftp.OVERWRITE)
              totalBytes += data.size
            }
          } catch (_: Exception) {
            sftp?.disconnect()
            sftp = null
            mode = "exec-stream"
            totalBytes = 0L
            for ((rel, data) in extractedEntries) {
              val remotePath = "$stageRoot/$rel"
              val execCh = session.openChannel("exec") as ChannelExec
              try {
                execCh.setCommand("cat > '$remotePath'")
                val remoteOut = execCh.outputStream
                execCh.connect(parsed.timeoutMs)
                remoteOut.write(data)
                remoteOut.flush()
                remoteOut.close()
                val deadline = System.currentTimeMillis() + 15000L
                while (!execCh.isClosed && System.currentTimeMillis() < deadline) {
                  Thread.sleep(30)
                }
                if (execCh.exitStatus != 0) {
                  throw IllegalStateException("上传 $rel 失败 (exit=${execCh.exitStatus})")
                }
                totalBytes += data.size
              } finally {
                execCh.disconnect()
              }
            }
          }
          return@AsyncFunction mapOf(
            "uploaded" to true,
            "fileCount" to extractedEntries.size,
            "bytes" to totalBytes,
            "stageDir" to stageRoot,
            "interfaceName" to "$iface/$mode",
            "files" to extractedEntries.map { it.first }
          )
        } finally {
          sftp?.disconnect()
          lease.cleanup()
        }
      } catch (e: Exception) {
        throw CodedException("ERR_BUNDLE_UPLOAD", formatFriendlySshError(e), e)
      }
    }

    AsyncFunction("checkHeadUnitStatus") { config: Map<String, Any?> ->
      try {
        val parsed = parseSshConfig(config)

        val innerProbe = """
          echo "NODE=$(uname -n)"
          echo "UNAME=$(uname -a)"
          echo "AAD_BIN=$([ -x /opt/aa/nbt-aad ] && echo present || echo missing)"
          echo "AAD_PLUGIN=$([ -d /opt/hmi/ID5/data/ro/Plugins/NbtAad ] && echo present || echo missing)"
          echo "CL_BIN=$([ -x /opt/carlink/nbt-carlinkd ] && echo present || echo missing)"
          echo "CL_PLUGIN=$([ -d /opt/hmi/ID5/data/ro/Plugins/NbtCarlink ] && echo present || echo missing)"
          echo "CL_CFG=$([ -f /var/opt/carlink/carlink.ini ] && echo present || echo missing)"
          echo "CARPLAY_INI=$([ -f /var/opt/conn/carplay/carplay.ini ] && echo present || echo missing)"
          echo "CL_PROC=$(pidin -F '%a %A' 2>/dev/null | grep '[n]bt-carlinkd' | sed -n '1p' || true)"
          echo "PLUGINS=$(p=''; for d in /opt/hmi/ID5/data/ro/Plugins/*; do [ -e "${'$'}d" ] && p="${'$'}p,${'$'}{d##*/}"; done; echo "${'$'}{p#,}")"
          echo "OPT_FREE=$(df -k /opt 2>/dev/null | sed -n '${'$'}p' || true)"
          echo "VAR_FREE=$(df -k /var/opt 2>/dev/null | sed -n '${'$'}p' || true)"
        """.trimIndent()

        val execRes = runSshCommand(parsed, wrapForHuOmap(innerProbe))
        val stdout = execRes["stdout"] as? String ?: ""
        val kv = parseKeyValueOutput(stdout)
        val pluginsList = (kv["PLUGINS"] ?: "")
          .split(",")
          .map { it.trim() }
          .filter { it.isNotEmpty() && it != "." && it != ".." }

        return@AsyncFunction mapOf(
          "reachable" to true,
          "host" to parsed.host,
          "port" to parsed.port,
          "interfaceName" to execRes["interfaceName"],
          "uname" to (kv["UNAME"] ?: ""),
          "hostname" to (kv["NODE"] ?: "unknown"),
          "nbtAadBinary" to (kv["AAD_BIN"] == "present"),
          "nbtAadPlugin" to (kv["AAD_PLUGIN"] == "present"),
          "carlinkBinary" to (kv["CL_BIN"] == "present"),
          "carlinkPlugin" to (kv["CL_PLUGIN"] == "present"),
          "carlinkConfig" to (kv["CL_CFG"] == "present"),
          "carlinkRunning" to !(kv["CL_PROC"].isNullOrBlank()),
          "installedPlugins" to pluginsList,
          "optFreeRaw" to (kv["OPT_FREE"] ?: ""),
          "varFreeRaw" to (kv["VAR_FREE"] ?: ""),
          "rawStdout" to stdout,
          "rawStderr" to (execRes["stderr"] ?: "")
        )
      } catch (e: Exception) {
        throw CodedException("ERR_HU_STATUS", formatFriendlySshError(e), e)
      }
    }
  }

  private data class SshEndpoint(
    val host: String,
    val port: Int,
    val banner: String,
    val interfaceName: String
  )

  private data class SubnetScanResult(
    val sshEndpoints: List<SshEndpoint>,
    val gateways6801: List<String>
  )

  private fun parallelScanSlash24(
    route: RouteCandidate,
    sshPorts: List<Int>,
    preferredHost: String
  ): SubnetScanResult {
    val octets = route.localIp.address
    val prefix = "${octets[0].toInt() and 0xFF}.${octets[1].toInt() and 0xFF}.${octets[2].toInt() and 0xFF}"
    val selfLast = octets[3].toInt() and 0xFF

    val foundEndpoints = Collections.synchronizedList(mutableListOf<SshEndpoint>())
    val gateways = Collections.synchronizedList(mutableListOf<String>())

    val pool = Executors.newFixedThreadPool(32)
    try {
      val futures = (1..254).filter { it != selfLast }.map { last ->
        pool.submit {
          val ip = "$prefix.$last"
          for (p in sshPorts) {
            val banner = probeSshBanner(route, ip, p, timeoutMs = 280)
            if (banner != null) {
              foundEndpoints.add(SshEndpoint(ip, p, banner, route.interfaceName))
              break
            }
          }
          if (probeTcpOpen(route, ip, 6801, timeoutMs = 220)) {
            gateways.add(ip)
          }
        }
      }
      for (f in futures) {
        try {
          f.get(4, TimeUnit.SECONDS)
        } catch (_: Exception) {
        }
      }
    } finally {
      pool.shutdownNow()
    }

    val gwSet = gateways.toSet()
    val sorted = foundEndpoints.sortedWith(
      compareByDescending<SshEndpoint> { it.host == preferredHost }
        .thenByDescending { it.host !in gwSet }
        .thenByDescending { it.host.substringAfterLast('.', "0").toIntOrNull() ?: 0 }
    )

    return SubnetScanResult(
      sshEndpoints = sorted,
      gateways6801 = gateways.distinct()
    )
  }

  private fun resolveBundleAssetName(am: AssetManager): String? {
    for (candidate in BUNDLE_ASSET_CANDIDATES) {
      try {
        am.open(candidate).close()
        return candidate
      } catch (_: Exception) {
      }
    }
    return null
  }

  @Suppress("DEPRECATION")
  private fun enumerateCandidateRoutes(waitForEthernetMs: Long): List<RouteCandidate> {
    val cm = getConnectivityManager()
    val result = mutableListOf<RouteCandidate>()

    fun collectFromNetwork(net: Network) {
      val caps = cm.getNetworkCapabilities(net) ?: return
      val isEth = caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)
      val isWifi = caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)
      if (!isEth && !isWifi) return

      val lp = cm.getLinkProperties(net) ?: return
      val iface = lp.interfaceName ?: if (isEth) "eth0" else "wlan0"
      val label = if (isEth) "有线" else "Wi-Fi"
      for (la in lp.linkAddresses) {
        val addr = la.address
        if (addr is Inet4Address && !addr.isLoopbackAddress) {
          result.add(RouteCandidate(net, iface, label, isEth, addr, la.prefixLength))
        }
      }
    }

    for (net in cm.allNetworks) {
      collectFromNetwork(net)
    }

    if (result.none { it.isEthernet } && waitForEthernetMs > 0) {
      val latch = CountDownLatch(1)
      val foundRef = AtomicReference<Network?>(null)
      val req = NetworkRequest.Builder()
        .addTransportType(NetworkCapabilities.TRANSPORT_ETHERNET)
        .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
        .build()
      val cb = object : ConnectivityManager.NetworkCallback() {
        override fun onAvailable(network: Network) {
          foundRef.set(network)
          latch.countDown()
        }
      }
      try {
        cm.requestNetwork(req, cb)
        latch.await(waitForEthernetMs, TimeUnit.MILLISECONDS)
        foundRef.get()?.let { collectFromNetwork(it) }
      } catch (_: Exception) {
      } finally {
        try {
          cm.unregisterNetworkCallback(cb)
        } catch (_: Exception) {
        }
      }
    }

    return result
  }

  private fun selectBestRouteForHost(host: String): RouteCandidate {
    // Fast path: check already-active interfaces immediately without waiting 2s for Ethernet!
    val immediate = enumerateCandidateRoutes(waitForEthernetMs = 0)
    immediate.firstOrNull { it.isEthernet && isSameSubnet(it, host) }?.let { return it }
    immediate.firstOrNull { !it.isEthernet && isSameSubnet(it, host) }?.let { return it }

    val routes = if (immediate.none { it.isEthernet }) {
      enumerateCandidateRoutes(waitForEthernetMs = 2000)
    } else {
      immediate
    }
    if (routes.isEmpty()) {
      throw IllegalStateException("未检测到可用有线或 Wi-Fi 网络接口。请连接车机 Wi-Fi 或插入 ENET 网卡。")
    }

    // 1. Prefer an Ethernet route whose subnet matches the target host
    routes.firstOrNull { it.isEthernet && isSameSubnet(it, host) }?.let { return it }
    // 2. Next prefer a Wi-Fi route whose subnet matches (e.g. wfd0 172.16.222.1 / uap0 172.16.224.1)
    routes.firstOrNull { !it.isEthernet && isSameSubnet(it, host) }?.let { return it }
    // 3. Fallback to first Ethernet route, else first route
    return routes.firstOrNull { it.isEthernet } ?: routes.first()
  }

  /**
   * Acquires an active Android ConnectivityManager NetworkCallback lease for non-internet Wi-Fi
   * so Android 10-15 / ColorOS grants our UID routing access to the car's Wi-Fi (172.16.222.1 / 172.16.224.1)
   * WITHOUT requiring the user to turn off 4G/5G mobile data!
   */
  private fun acquireWifiNetworkLease(
    cm: ConnectivityManager,
    route: RouteCandidate
  ): Pair<Network, () -> Unit> {
    val latch = CountDownLatch(1)
    val grantedRef = AtomicReference<Network?>(null)
    val req = NetworkRequest.Builder()
      .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
      .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
      .build()
    val cb = object : ConnectivityManager.NetworkCallback() {
      override fun onAvailable(network: Network) {
        val lp = cm.getLinkProperties(network)
        val hasSameIp = lp?.linkAddresses?.any { it.address == route.localIp } == true
        if (hasSameIp || grantedRef.get() == null) {
          grantedRef.set(network)
          if (hasSameIp) latch.countDown()
        }
      }
    }
    var registered = false
    try {
      cm.requestNetwork(req, cb)
      registered = true
      latch.await(450, TimeUnit.MILLISECONDS)
    } catch (_: Exception) {
    }
    val cleanup: () -> Unit = {
      if (registered) {
        try {
          cm.unregisterNetworkCallback(cb)
        } catch (_: Exception) {
        }
      }
    }
    val granted = grantedRef.get()
    val chosen = if (granted != null && cm.getLinkProperties(granted)?.linkAddresses?.any { it.address == route.localIp } == true) {
      granted
    } else {
      route.network
    }
    return Pair(chosen, cleanup)
  }

  private fun isSameSubnet(route: RouteCandidate, targetIpStr: String): Boolean {
    return try {
      val target = InetAddress.getByName(targetIpStr) as? Inet4Address ?: return false
      val a = ipv4ToInt(route.localIp)
      val b = ipv4ToInt(target)
      val mask = if (route.prefixLength <= 0) 0 else (-1 shl (32 - route.prefixLength))
      (a and mask) == (b and mask)
    } catch (_: Exception) {
      false
    }
  }

  private fun computeDirectedBroadcast(addr: Inet4Address, prefixLen: Int): String? {
    if (prefixLen !in 1..30) return null
    val ipInt = ipv4ToInt(addr)
    val mask = -1 shl (32 - prefixLen)
    val bcast = ipInt or mask.inv()
    return "${(bcast ushr 24) and 0xFF}.${(bcast ushr 16) and 0xFF}.${(bcast ushr 8) and 0xFF}.${bcast and 0xFF}"
  }

  private fun ipv4ToInt(addr: Inet4Address): Int {
    val b = addr.address
    return ((b[0].toInt() and 0xFF) shl 24) or
      ((b[1].toInt() and 0xFF) shl 16) or
      ((b[2].toInt() and 0xFF) shl 8) or
      (b[3].toInt() and 0xFF)
  }

  private fun discoverBmwEnetUdp(route: RouteCandidate, targets: List<String>): List<String> {
    val found = linkedSetOf<String>()
    var sock: DatagramSocket? = null
    try {
      sock = DatagramSocket(InetSocketAddress(route.localIp, 0))
      route.network.bindSocket(sock)
      sock.broadcast = true
      sock.soTimeout = 450

      for (t in targets) {
        try {
          val pkt = DatagramPacket(
            BMW_ENET_DISCOVERY_PAYLOAD,
            BMW_ENET_DISCOVERY_PAYLOAD.size,
            InetAddress.getByName(t),
            6811
          )
          sock.send(pkt)
        } catch (_: Exception) {
        }
      }

      val deadline = System.currentTimeMillis() + 650
      val rxBuf = ByteArray(1024)
      while (System.currentTimeMillis() < deadline) {
        try {
          val rxPkt = DatagramPacket(rxBuf, rxBuf.size)
          sock.receive(rxPkt)
          val ip = rxPkt.address?.hostAddress
          if (!ip.isNullOrBlank() && ip != route.localIpStr) {
            found.add(ip)
          }
        } catch (_: Exception) {
          break
        }
      }
    } catch (_: Exception) {
    } finally {
      try {
        sock?.close()
      } catch (_: Exception) {
      }
    }
    return found.toList()
  }

  private fun connectSocketOverRoute(
    cm: ConnectivityManager,
    route: RouteCandidate,
    activeNet: Network,
    host: String,
    port: Int,
    timeoutMs: Int
  ): Socket {
    // Stage 1: Official Android Network.socketFactory WITHOUT explicit local IP bind
    // (matches CarLifeBridge.kt — routes cleanly over non-internet Wi-Fi while 4G/5G stays ON!)
    val stageTimeout = minOf(timeoutMs, 4500)
    var lastErr: Exception? = null
    try {
      val s = activeNet.socketFactory.createSocket()
      try {
        s.connect(InetSocketAddress(host, port), stageTimeout)
        return s
      } catch (e: Exception) {
        try { s.close() } catch (_: Exception) {}
        lastErr = e
      }
    } catch (e: Exception) {
      lastErr = e
    }

    // Stage 2: Scoped ConnectivityManager.bindProcessToNetwork() workaround for ColorOS / Android 13-15
    // when Network.bindSocket() returns EPERM on unvalidated Wi-Fi while 4G/5G is default.
    // Once connected, the socket keeps its Wi-Fi fwmark even after restoring prevNet!
    try {
      synchronized(PROCESS_BIND_LOCK) {
        val prevNet = cm.boundNetworkForProcess
        val bound = cm.bindProcessToNetwork(activeNet)
        try {
          if (bound) {
            val s = Socket()
            try {
              s.connect(InetSocketAddress(host, port), stageTimeout)
              return s
            } catch (e: Exception) {
              try { s.close() } catch (_: Exception) {}
              lastErr = e
            }
          }
        } finally {
          cm.bindProcessToNetwork(prevNet)
        }
      }
    } catch (e: Exception) {
      lastErr = e
    }

    // Stage 3: Fallback local-IP-bound Socket (works on Ethernet or when cellular is disabled)
    try {
      val s = Socket()
      try {
        s.bind(InetSocketAddress(route.localIp, 0))
        s.connect(InetSocketAddress(host, port), stageTimeout)
        return s
      } catch (e: Exception) {
        try { s.close() } catch (_: Exception) {}
        lastErr = e
      }
    } catch (e: Exception) {
      lastErr = e
    }

    // Stage 4: Final default Socket attempt
    val s = Socket()
    try {
      s.connect(InetSocketAddress(host, port), stageTimeout)
      return s
    } catch (e: Exception) {
      try { s.close() } catch (_: Exception) {}
      throw lastErr ?: e
    }
  }

  private fun probeSshBanner(route: RouteCandidate, host: String, port: Int, timeoutMs: Int): String? {
    var sock: Socket? = null
    return try {
      sock = connectSocketOverRoute(getConnectivityManager(), route, route.network, host, port, timeoutMs)
      sock.soTimeout = timeoutMs
      val reader = BufferedReader(InputStreamReader(sock.getInputStream()))
      val line = reader.readLine()?.trim() ?: ""
      if (line.startsWith("SSH-")) line else ""
    } catch (_: Exception) {
      null
    } finally {
      try {
        sock?.close()
      } catch (_: Exception) {
      }
    }
  }

  private fun probeTcpOpen(route: RouteCandidate, host: String, port: Int, timeoutMs: Int): Boolean {
    var sock: Socket? = null
    return try {
      sock = connectSocketOverRoute(getConnectivityManager(), route, route.network, host, port, timeoutMs)
      true
    } catch (_: Exception) {
      false
    } finally {
      try {
        sock?.close()
      } catch (_: Exception) {
      }
    }
  }

  private fun formatFriendlySshError(e: Exception): String {
    val msg = e.message ?: e.toString()
    return when {
      msg.contains("Auth fail", ignoreCase = true) || msg.contains("Auth cancel", ignoreCase = true) ->
        "SSH 认证失败，请核对公钥授权状态或车机 root 密码。\n$msg"
      msg.contains("ENETUNREACH", ignoreCase = true) ->
        "当前网卡网段与目标车机 IP 不在同一子网（网络不可达）。请确认已连上车机 Wi-Fi 或 ENET 网卡。"
      msg.contains("timed out", ignoreCase = true) || msg.contains("EHOSTUNREACH", ignoreCase = true) ->
        "连接车机超时。若走 Wi-Fi SSH 请确认已连车机热点且车机「Wi-Fi SSH 开关」已打开；若走 ENET 请确认网线与 IP 正确 ($msg)。"
      msg.contains("ECONNREFUSED", ignoreCase = true) ->
        "目标地址拒绝了 SSH 端口连接，请确认车机 SSH 或本机转发开关（Let other apps connect）已开启且端口号填写正确 ($msg)。"
      else -> msg
    }
  }

  private data class ParsedSshConfig(
    val host: String,
    val port: Int,
    val username: String,
    val password: String,
    val privateKeyPath: String,
    val timeoutMs: Int
  )

  private fun parseSshConfig(config: Map<String, Any?>): ParsedSshConfig = ParsedSshConfig(
    host = (config["host"] as? String) ?: "169.254.199.99",
    port = (config["port"] as? Number)?.toInt() ?: 22,
    username = (config["username"] as? String) ?: "root",
    password = (config["password"] as? String) ?: "",
    privateKeyPath = (config["privateKeyPath"] as? String) ?: "",
    timeoutMs = (config["timeoutMs"] as? Number)?.toInt() ?: 8000
  )

  private fun requireContext(): Context {
    return appContext.reactContext ?: throw IllegalStateException("应用上下文不可用")
  }

  private fun getConnectivityManager(): ConnectivityManager {
    return requireContext().getSystemService(Context.CONNECTIVITY_SERVICE) as ConnectivityManager
  }

  private data class SessionLease(
    val session: Session,
    val ifaceLabel: String,
    val cleanup: () -> Unit
  )

  private fun openBestSshSession(parsed: ParsedSshConfig): SessionLease {
    val cm = getConnectivityManager()
    val hostClean = parsed.host.trim()
    val isLoopback = hostClean == "127.0.0.1" ||
      hostClean.equals("localhost", ignoreCase = true) ||
      hostClean == "::1"
    val route: RouteCandidate? = if (isLoopback) null else selectBestRouteForHost(hostClean)
    var wifiLeaseRelease: (() -> Unit)? = null
    val activeNet: Network? = if (route != null && !route.isEthernet) {
      val (grantedNet, releaseFn) = acquireWifiNetworkLease(cm, route)
      wifiLeaseRelease = releaseFn
      grantedNet
    } else {
      route?.network
    }
    val authTrace = Collections.synchronizedList(mutableListOf<String>())

    JSch.setLogger(object : Logger {
      override fun isEnabled(level: Int): Boolean = level >= Logger.INFO
      override fun log(level: Int, message: String?) {
        val m = message ?: return
        if (m.contains("Authentication", ignoreCase = true) ||
          m.contains("auth", ignoreCase = true) ||
          m.contains("Disconnect", ignoreCase = true) ||
          m.contains("kex:", ignoreCase = true) ||
          m.contains("Host", ignoreCase = true)
        ) {
          if (authTrace.size < 16) authTrace.add(m)
        }
      }
    })

    JSch.setConfig("ssh-ed25519", "com.jcraft.jsch.bc.SignatureEd25519")
    JSch.setConfig("xdh", "com.jcraft.jsch.bc.XDH")
    JSch.setConfig("keypairgen.eddsa", "com.jcraft.jsch.bc.KeyPairGenEdDSA")
    JSch.setConfig("keypairgen_fromprivate.eddsa", "com.jcraft.jsch.bc.KeyPairGenEdDSA")
    JSch.setConfig("chacha20-poly1305@openssh.com", "com.jcraft.jsch.bc.ChaCha20Poly1305")

    val jsch = JSch()
    val keyPathClean = parsed.privateKeyPath.removePrefix("file://").trim()
    val usePrivateKey = keyPathClean.isNotEmpty() && File(keyPathClean).isFile
    if (usePrivateKey) {
      val kpCheck = KeyPair.load(jsch, keyPathClean)
      val isEncrypted = try {
        kpCheck.isEncrypted()
      } finally {
        kpCheck.dispose()
      }
      if (isEncrypted && parsed.password.isNotEmpty()) {
        jsch.addIdentity(keyPathClean, parsed.password)
      } else {
        jsch.addIdentity(keyPathClean)
      }
    }

    val session: Session = jsch.getSession(parsed.username, hostClean, parsed.port)
    if (!usePrivateKey) {
      session.setPassword(parsed.password)
      // QNX OpenSSH 5.2 uses keyboard-interactive/password; cap to 1 prompt to avoid MaxAuthTries disconnect
      session.setUserInfo(PasswordUserInfo(parsed.password))
    } else if (parsed.password.isNotEmpty()) {
      session.setPassword(parsed.password)
      session.setUserInfo(PasswordUserInfo(parsed.password))
    }

    if (route != null && activeNet != null) {
      session.setSocketFactory(RouteBoundSocketFactory(cm, route, activeNet, parsed.timeoutMs))
    } else {
      session.setSocketFactory(LocalSocketFactory(parsed.timeoutMs))
    }

    val cfg = Properties().apply {
      put("StrictHostKeyChecking", "no")
      put("MaxAuthTries", "3")
      // Force BouncyCastle implementations on Android for Ed25519 / X25519 / ChaCha20
      put("ssh-ed25519", "com.jcraft.jsch.bc.SignatureEd25519")
      put("xdh", "com.jcraft.jsch.bc.XDH")
      put("keypairgen.eddsa", "com.jcraft.jsch.bc.KeyPairGenEdDSA")
      put("keypairgen_fromprivate.eddsa", "com.jcraft.jsch.bc.KeyPairGenEdDSA")
      put("chacha20-poly1305@openssh.com", "com.jcraft.jsch.bc.ChaCha20Poly1305")
      put(
        "kex",
        "curve25519-sha256,curve25519-sha256@libssh.org,ecdh-sha2-nistp256,diffie-hellman-group14-sha256," +
          "diffie-hellman-group14-sha1,diffie-hellman-group1-sha1," +
          "diffie-hellman-group-exchange-sha256,diffie-hellman-group-exchange-sha1"
      )
      put(
        "server_host_key",
        "ssh-ed25519,ecdsa-sha2-nistp256,ecdsa-sha2-nistp384,ecdsa-sha2-nistp521,rsa-sha2-512,rsa-sha2-256,ssh-rsa,ssh-dss"
      )
      put(
        "PubkeyAcceptedAlgorithms",
        "ssh-ed25519,ecdsa-sha2-nistp256,ecdsa-sha2-nistp384,ecdsa-sha2-nistp521,rsa-sha2-512,rsa-sha2-256,ssh-rsa"
      )
      put(
        "cipher.c2s",
        "chacha20-poly1305@openssh.com,aes128-ctr,aes256-ctr,aes128-gcm@openssh.com,aes256-gcm@openssh.com,aes128-cbc,3des-cbc"
      )
      put(
        "cipher.s2c",
        "chacha20-poly1305@openssh.com,aes128-ctr,aes256-ctr,aes128-gcm@openssh.com,aes256-gcm@openssh.com,aes128-cbc,3des-cbc"
      )
      put(
        "mac.c2s",
        "hmac-sha2-256-etm@openssh.com,hmac-sha2-512-etm@openssh.com,hmac-sha2-256,hmac-sha2-512,hmac-sha1,hmac-md5"
      )
      put(
        "mac.s2c",
        "hmac-sha2-256-etm@openssh.com,hmac-sha2-512-etm@openssh.com,hmac-sha2-256,hmac-sha2-512,hmac-sha1,hmac-md5"
      )
      put(
        "PreferredAuthentications",
        if (usePrivateKey) {
          if (parsed.password.isNotEmpty()) "publickey,keyboard-interactive,password" else "publickey"
        } else {
          "keyboard-interactive,password"
        }
      )
    }
    session.setConfig(cfg)
    try {
      session.connect(parsed.timeoutMs)
    } catch (e: Exception) {
      wifiLeaseRelease?.invoke()
      val traceSummary = if (authTrace.isNotEmpty()) "\n[SSH协商明细]\n" + authTrace.joinToString("\n") else ""
      throw IllegalStateException("${e.message ?: e}$traceSummary", e)
    }

    val ifaceLabel = if (route != null) "${route.interfaceName}(${route.localIpStr})" else "本机转发($hostClean)"
    return SessionLease(session, ifaceLabel) {
      try {
        if (session.isConnected) session.disconnect()
      } catch (_: Exception) {
      }
      wifiLeaseRelease?.invoke()
    }
  }

  private fun runSshCommand(parsed: ParsedSshConfig, command: String): Map<String, Any?> {
    val lease = openBestSshSession(parsed)
    val session = lease.session
    val iface = lease.ifaceLabel
    var channel: ChannelExec? = null
    try {
      channel = session.openChannel("exec") as ChannelExec
      channel.setCommand(command)

      val stdoutBuf = ByteArrayOutputStream()
      val stderrBuf = ByteArrayOutputStream()
      channel.setOutputStream(stdoutBuf)
      channel.setErrStream(stderrBuf)
      channel.connect(parsed.timeoutMs)

      val deadline = System.currentTimeMillis() + parsed.timeoutMs
      while (!channel.isClosed && System.currentTimeMillis() < deadline) {
        Thread.sleep(50)
      }

      return mapOf(
        "exitStatus" to channel.exitStatus,
        "stdout" to stdoutBuf.toString("UTF-8"),
        "stderr" to stderrBuf.toString("UTF-8"),
        "interfaceName" to iface
      )
    } finally {
      channel?.disconnect()
      lease.cleanup()
    }
  }

  private fun parseKeyValueOutput(stdout: String): Map<String, String> {
    val map = mutableMapOf<String, String>()
    stdout.lines().forEach { line ->
      val idx = line.indexOf('=')
      if (idx > 0) {
        map[line.substring(0, idx).trim()] = line.substring(idx + 1).trim()
      }
    }
    return map
  }

  private fun wrapForHuOmap(innerScript: String): String {
    val delim = "NBT_CARLINK_EOF_9F3A"
    val pathHeader = "export PATH=\"/bin:/sbin:/usr/bin:/usr/sbin:/proc/boot:/opt/bin:/opt/sys/bin:\$PATH\""
    return """
      case "$(uname -n)" in
        hu-omap|hu-omap.*)
          /bin/sh -s <<'$delim'
$pathHeader
$innerScript
$delim
          ;;
        hu-jacinto|hu-jacinto.*)
          on -f /net/hu-omap /bin/sh -s <<'$delim'
$pathHeader
$innerScript
$delim
          ;;
        *)
          echo "ERROR: Unexpected QNX node $(uname -n)" >&2
          exit 1
          ;;
      esac
    """.trimIndent()
  }

  private fun readFullyBytes(ins: InputStream, buf: ByteArray, offset: Int, length: Int): Int {
    var total = 0
    while (total < length) {
      val n = ins.read(buf, offset + total, length - total)
      if (n < 0) break
      total += n
    }
    return total
  }

  private fun extractTarString(buf: ByteArray, offset: Int, maxLen: Int): String {
    var end = offset
    val limit = offset + maxLen
    while (end < limit && buf[end].toInt() != 0) {
      end++
    }
    return String(buf, offset, end - offset, Charsets.UTF_8)
  }

  private class PasswordUserInfo(
    private val pwd: String
  ) : UserInfo, UIKeyboardInteractive {
    private var passwordTried = false
    private var kbdTried = false

    override fun getPassphrase(): String? = null
    override fun getPassword(): String = pwd
    override fun promptPassword(message: String?): Boolean {
      if (passwordTried) return false
      passwordTried = true
      return true
    }
    override fun promptPassphrase(message: String?): Boolean = false
    override fun promptYesNo(message: String?): Boolean = true
    override fun showMessage(message: String?) {}
    override fun promptKeyboardInteractive(
      destination: String?,
      name: String?,
      instruction: String?,
      prompt: Array<String>?,
      echo: BooleanArray?
    ): Array<String>? {
      val count = prompt?.size ?: 0
      if (count == 0) return emptyArray()
      if (kbdTried) return null
      kbdTried = true
      return Array(count) { pwd }
    }
  }

  private class LocalSocketFactory(
    private val connectTimeoutMs: Int
  ) : SocketFactory {
    override fun createSocket(host: String, port: Int): Socket {
      val socket = Socket()
      socket.connect(InetSocketAddress(host, port), connectTimeoutMs)
      return socket
    }

    override fun getInputStream(socket: Socket): InputStream = socket.getInputStream()
    override fun getOutputStream(socket: Socket): OutputStream = socket.getOutputStream()
  }

  private inner class RouteBoundSocketFactory(
    private val cm: ConnectivityManager,
    private val route: RouteCandidate,
    private val activeNet: Network,
    private val connectTimeoutMs: Int
  ) : SocketFactory {
    override fun createSocket(host: String, port: Int): Socket {
      return connectSocketOverRoute(cm, route, activeNet, host, port, connectTimeoutMs)
    }

    override fun getInputStream(socket: Socket): InputStream = socket.getInputStream()
    override fun getOutputStream(socket: Socket): OutputStream = socket.getOutputStream()
  }
}
