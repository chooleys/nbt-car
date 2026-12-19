# Keep JSch dynamic reflection classes (JCE Random, KEX, Ciphers, MACs, Compression, BC Ed25519/X25519)
-keep class com.jcraft.jsch.** { *; }
-dontwarn com.jcraft.jsch.**
-keep class org.bouncycastle.crypto.** { *; }
-dontwarn org.bouncycastle.**
-keep class com.nbtcarlink.enetssh.** { *; }
