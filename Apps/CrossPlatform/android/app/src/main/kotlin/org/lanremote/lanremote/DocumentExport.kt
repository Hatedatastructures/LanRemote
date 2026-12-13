package org.lanremote.lanremote

import android.app.Activity
import android.content.Intent
import android.os.Handler
import android.os.Looper
import android.webkit.MimeTypeMap
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel
import java.io.File
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

/** Exports one completed inbox file to a user-selected document provider. */
internal class DocumentExport(private val Owner: Activity) : MethodChannel.MethodCallHandler {
    private val AppContext = Owner.applicationContext
    private val Inbox = File(AppContext.filesDir, "Inbox")
    private val MainHandler = Handler(Looper.getMainLooper())
    private val Destroyed = AtomicBoolean(false)
    private var Pending: Pair<File, MethodChannel.Result>? = null

    fun Destroy() {
        Destroyed.set(true)
        Pending = null
        MainHandler.removeCallbacksAndMessages(null)
    }

    override fun onMethodCall(Call: MethodCall, Result: MethodChannel.Result) {
        if (Call.method == "inbox") { Result.success(Inbox.path); return }
        if (Call.method != "export") { Result.notImplemented(); return }
        if (Pending != null) { Result.error("busy", "正在导出另一份文件。", null); return }
        try {
            val Source = File(requireNotNull(Call.argument<String>("path"))).canonicalFile
            require(Source.isFile && Source.path.startsWith(Inbox.canonicalPath + File.separator))
            val Mime = MimeTypeMap.getSingleton().getMimeTypeFromExtension(Source.extension.lowercase())
            val IntentValue = Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE)
                type = Mime ?: "application/octet-stream"
                putExtra(Intent.EXTRA_TITLE, Source.name)
            }
            Pending = Source to Result
            Owner.startActivityForResult(IntentValue, Request)
        } catch (Failure: Exception) {
            Pending = null
            Result.error("export", "无法打开系统文件选择器。", null)
        }
    }

    fun Complete(Code: Int, Data: Intent?) {
        val (Source, Reply) = Pending ?: return
        Pending = null
        val Uri = Data?.data
        if (Code != Activity.RESULT_OK || Uri == null) { Reply.success(false); return }
        val Resolver = AppContext.contentResolver
        thread(name = "LanRemote document export") {
            try {
                requireNotNull(Resolver.openOutputStream(Uri, "wt")).use { Output ->
                    Source.inputStream().use { Input -> Input.copyTo(Output) }
                }
                if (!Destroyed.get()) MainHandler.post { if (!Destroyed.get()) Reply.success(true) }
            } catch (Failure: Exception) {
                if (!Destroyed.get()) MainHandler.post {
                    if (!Destroyed.get()) Reply.error("write", "保存失败，原文件仍在收件箱。", null)
                }
            }
        }
    }

    companion object { const val Request = 17042 }
}
