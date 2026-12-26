package com.driftdroid.android

import android.content.Context
import android.net.Uri
import org.json.JSONObject
import java.io.File
import java.util.zip.ZipInputStream

/**
 * The game code, which this app does not ship: DriftDroid Builder (tools/pc-builder) makes it on
 * the player's PC from their own disc and packs it as a zip with libWiiCompiled.so,
 * libGameCombined.so (left out when the player builds without Retro Rewind) and
 * driftdroid-pack.json. The player imports that zip here; MainActivity loads
 * the libraries from [directory] instead of from the APK.
 *
 * A pack fits exactly one app build: the libraries contain the app's own JNI glue, so the pack's
 * toolkit id (a hash of everything the builder links against) must equal the one this APK was built
 * with (assets/toolkit-id.txt, written by the release build).
 */
internal object GamePack {
    private val LIBRARY_NAME = Regex("lib[A-Za-z0-9]+\\.so")
    private const val BASE_LIBRARY = "libWiiCompiled.so"
    private const val RETRO_REWIND_LIBRARY = "libGameCombined.so"
    const val MANIFEST = "driftdroid-pack.json"
    const val BUILDER_URL = "https://github.com/dorPXP/driftdroid/releases/latest"

    fun directory(context: Context) = File(context.filesDir, "gamepack")

    fun library(context: Context, name: String) = File(directory(context), name)

    fun expectedToolkitId(context: Context): String? =
        runCatching { context.assets.open("toolkit-id.txt").bufferedReader().readText().trim() }.getOrNull()

    private fun installedToolkitId(context: Context): String? =
        runCatching { JSONObject(File(directory(context), MANIFEST).readText()).getString("toolkit") }.getOrNull()

    enum class State { Missing, WrongVersion, Ready }

    fun state(context: Context): State {
        val dir = directory(context)
        if (!File(dir, BASE_LIBRARY).isFile) return State.Missing
        val expected = expectedToolkitId(context) ?: return State.Ready
        return if (installedToolkitId(context) == expected) State.Ready else State.WrongVersion
    }

    /** Tells the Retro Rewind checks which Code.pul the game code in use was built for: the pack's
     * (driftdroid-pack.json, retroRewindCodeSha256) when a pack with Retro Rewind is in use, else
     * the APK's own. Call when the app starts and after an import. */
    fun refreshSupportedCode(context: Context) {
        RetroRewindCatalog.gamePackCodePulSha256 =
            if (state(context) == State.Ready && File(directory(context), RETRO_REWIND_LIBRARY).isFile) {
                runCatching {
                    JSONObject(File(directory(context), MANIFEST).readText()).optString("retroRewindCodeSha256")
                }.getOrNull()?.takeIf { it.length == 64 }
            } else {
                null
            }
    }

    /** Whether the game code is inside the APK itself (a release that bundles it, or a development
     * build). Then the game starts without a pack, and a matching pack made by DriftDroid Builder still
     * takes over (it can carry a newer Retro Rewind). */
    fun hasBundledCode(context: Context): Boolean =
        runCatching {
            java.util.zip.ZipFile(context.applicationInfo.sourceDir).use {
                it.getEntry("lib/arm64-v8a/$BASE_LIBRARY") != null
            }
        }.getOrDefault(false)

    /** False when the pack in use was built without Retro Rewind. Without a usable pack the game code
     * in the APK is used, and that carries both libraries. */
    fun hasRetroRewind(context: Context): Boolean =
        if (state(context) == State.Ready) File(directory(context), RETRO_REWIND_LIBRARY).isFile
        else hasBundledCode(context)

    /** Copies the picked zip in. Returns null on success, otherwise what went wrong. Slow (a few
     * hundred MB): call from a background thread. */
    fun import(context: Context, source: Uri, progress: (Long) -> Unit): String? {
        val staging = File(context.filesDir, "gamepack.importing")
        staging.deleteRecursively()
        staging.mkdirs()
        var manifest: JSONObject? = null
        try {
            val input = context.contentResolver.openInputStream(source) ?: return "couldn't open the picked file"
            var copied = 0L
            ZipInputStream(input.buffered()).use { zip ->
                var entry = zip.nextEntry
                while (entry != null) {
                    val name = entry.name.substringAfterLast('/')
                    if (!entry.isDirectory && (LIBRARY_NAME.matches(name) || name == MANIFEST)) {
                        File(staging, name).outputStream().use { out ->
                            val buffer = ByteArray(1 shl 20)
                            while (true) {
                                val n = zip.read(buffer)
                                if (n < 0) break
                                out.write(buffer, 0, n)
                                copied += n
                                progress(copied)
                            }
                        }
                        if (name == MANIFEST) manifest = runCatching { JSONObject(File(staging, name).readText()) }.getOrNull()
                    }
                    entry = zip.nextEntry
                }
            }
            // A mod pack is imported the same way, and leaves the game pack alone.
            val mod = manifest?.let { ModGames.parse(it, expectedToolkitId(context)) }
            if (manifest == null || !File(staging, mod?.library ?: BASE_LIBRARY).isFile) {
                staging.deleteRecursively()
                return "that isn't a DriftDroid game pack (make one with DriftDroid Builder on a PC)"
            }
            val expected = expectedToolkitId(context)
            val packToolkit = manifest!!.optString("toolkit")
            if (expected != null && packToolkit != expected) {
                staging.deleteRecursively()
                val packVersion = manifest!!.optString("version", "another version")
                return "this game pack was made for DriftDroid $packVersion. Make a new one with the DriftDroid Builder " +
                    "that matches this version of the app."
            }
            if (mod != null) return ModGames.storeCode(context, mod, staging)
            val dir = directory(context)
            val old = File(context.filesDir, "gamepack.old")
            old.deleteRecursively()
            if (dir.exists() && !dir.renameTo(old)) return "couldn't replace the old game pack"
            if (!staging.renameTo(dir)) {
                old.renameTo(dir)
                return "couldn't store the game pack"
            }
            old.deleteRecursively()
            refreshSupportedCode(context)
            return null
        } catch (e: Exception) {
            staging.deleteRecursively()
            return e.message ?: "unknown error"
        }
    }
}
