package org.lanremote.lanremote

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel
import java.security.KeyStore
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

/** Encrypts the mobile device identity and trust list with an app-scoped Keystore key. */
internal class MobileStore(ContextValue: Context) : MethodChannel.MethodCallHandler {
    private val Preferences = ContextValue.getSharedPreferences("LanRemote", Context.MODE_PRIVATE)
    private val Alias = "LanRemote.MobileStore.v1"

    private fun DeviceKey(): SecretKey {
        val Store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        val Saved = Store.getKey(Alias, null)
        if (Saved != null) return Saved as SecretKey
        val Generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore")
        val Spec = KeyGenParameterSpec.Builder(Alias, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
            .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
            .build()
        Generator.init(Spec)
        return Generator.generateKey()
    }

    override fun onMethodCall(Call: MethodCall, Result: MethodChannel.Result) {
        val Key = Call.argument<String>("key")
        if (Key == null || Key !in Keys) {
            Result.error("key", "无效的存储项。", null)
            return
        }
        try {
            val Crypto = Cipher.getInstance("AES/GCM/NoPadding")
            when (Call.method) {
                "read" -> {
                    val Stored = Preferences.getString(Key, null)
                    if (Stored == null) {
                        Result.success(null)
                        return
                    }
                    val Bytes = Base64.decode(Stored, Base64.NO_WRAP)
                    require(Bytes.size >= 28)
                    Crypto.init(Cipher.DECRYPT_MODE, DeviceKey(), GCMParameterSpec(128, Bytes, 0, 12))
                    Crypto.updateAAD(Key.toByteArray())
                    Result.success(String(Crypto.doFinal(Bytes, 12, Bytes.size - 12), Charsets.UTF_8))
                }
                "write" -> {
                    val Value = requireNotNull(Call.argument<String>("value"))
                    Crypto.init(Cipher.ENCRYPT_MODE, DeviceKey())
                    Crypto.updateAAD(Key.toByteArray())
                    val Bytes = Crypto.iv + Crypto.doFinal(Value.toByteArray())
                    check(Preferences.edit().putString(Key, Base64.encodeToString(Bytes, Base64.NO_WRAP)).commit())
                    Result.success(null)
                }
                else -> Result.notImplemented()
            }
        } catch (Failure: Exception) {
            Result.error("storage", "无法访问设备安全存储，请解锁后重试。", null)
        }
    }

    private companion object {
        val Keys = setOf("identity", "devices", "terminals", "relay", "projects", "directory",
            "lock", "recent", "viewports", "games", "tasks", "transfers", "preferences", "account",
            "appearance", "wallpapers_v2", "host_specs")
    }
}
