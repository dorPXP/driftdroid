package com.driftdroid.android

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import org.json.JSONObject
import java.io.File
import java.io.InputStream
import java.security.MessageDigest
import java.util.zip.ZipInputStream

/**
 * Mods that are a game of their own beside Mario Kart Wii and Retro Rewind (Item Fever, Mario Kart
 * Wii Deluxe). Two things make one playable, and the player brings both:
 *  - the mod pack DriftDroid Builder made (its translated game code, one library and a manifest),
 *    imported like a game pack ([GamePack.import] hands it over here);
 *  - the mod's own download, whose files the game reads. DriftDroid neither ships nor downloads it.
 */
internal object ModGames {
    /** What the mod pack's manifest says (tools/pc-builder/DriftDroidBuilder/Mods.cs). */
    data class ModGame(
        val id: String,
        val name: String,
        val release: String,
        val library: String,
        /** The mod's folder on a Wii's SD card, and its file in the riivolution folder beside it. */
        val folder: String,
        val xml: String,
        val codeSha256: String,
        /** Made with the builder that matches this app. */
        val usable: Boolean,
    )

    private const val PRODUCT_PREFIX = "mod:"

    private fun codeRoot(context: Context) = File(context.filesDir, "gamepack-mods")

    /** Stands in for a Wii's SD card: the mod's folder and the riivolution folder go in here. */
    private fun cardRoot(context: Context, id: String) = File(context.filesDir, "WiiCompiled/packs/$id")

    fun installed(context: Context): List<ModGame> {
        val expected = GamePack.expectedToolkitId(context)
        return codeRoot(context).listFiles().orEmpty().sortedBy { it.name }.mapNotNull { dir ->
            val manifest = runCatching { JSONObject(File(dir, GamePack.MANIFEST).readText()) }.getOrNull()
            val mod = manifest?.let { parse(it, expected) } ?: return@mapNotNull null
            mod.takeIf { it.id == dir.name && File(dir, it.library).isFile }
        }
    }

    /** The mod a pack's manifest describes, or null when it is not a mod pack or makes no sense. */
    fun parse(manifest: JSONObject, expectedToolkit: String?): ModGame? {
        val mod = manifest.optJSONObject("mod") ?: return null
        // These become file names.
        fun name(key: String, pattern: String) = mod.optString(key).takeIf { Regex(pattern).matches(it) }
        return ModGame(
            id = name("id", "[a-z0-9][a-z0-9-]*") ?: return null,
            name = mod.optString("name").ifBlank { return null },
            release = mod.optString("release"),
            library = name("library", "lib[A-Za-z0-9]+\\.so") ?: return null,
            folder = name("folder", "[A-Za-z0-9][A-Za-z0-9 _-]*") ?: return null,
            xml = name("xml", "[A-Za-z0-9][A-Za-z0-9 _-]*\\.xml") ?: return null,
            codeSha256 = name("codeSha256", "[0-9a-f]{64}") ?: return null,
            usable = expectedToolkit == null || manifest.optString("toolkit") == expectedToolkit,
        )
    }

    /** Puts an unpacked mod pack in place. Returns null on success, otherwise what went wrong. */
    fun storeCode(context: Context, mod: ModGame, staging: File): String? {
        val dir = File(codeRoot(context), mod.id)
        codeRoot(context).mkdirs()
        dir.deleteRecursively()
        return if (staging.renameTo(dir)) null else "couldn't store the mod pack"
    }

    fun product(mod: ModGame) = PRODUCT_PREFIX + mod.id

    fun isModProduct(product: String) = product.startsWith(PRODUCT_PREFIX)

    fun forProduct(context: Context, product: String): ModGame? =
        if (isModProduct(product)) installed(context).firstOrNull { product(it) == product } else null

    fun library(context: Context, mod: ModGame) = File(File(codeRoot(context), mod.id), mod.library)

    /** The mod's own folder: what the game looks for its files in. */
    fun packRoot(context: Context, mod: ModGame) = File(cardRoot(context, mod.id), mod.folder)

    fun hasFiles(context: Context, mod: ModGame) = File(packRoot(context, mod), "Binaries/Code.pul").isFile

    /** Removes the game code and the mod's files. Its save stays (WiiCompiled/riivolution/save). */
    fun delete(context: Context, mod: ModGame) {
        cardRoot(context, mod.id).deleteRecursively()
        File(codeRoot(context), mod.id).deleteRecursively()
    }

    /**
     * Unpacks the mod's own download (a .zip laid out as for a Wii's SD card, possibly inside another
     * folder). Slow: these are up to several GB. Returns null on success, otherwise what went wrong;
     * files from an earlier install are only replaced once the new ones are complete.
     */
    fun installFiles(context: Context, mod: ModGame, source: Uri, progress: (Long) -> Unit): String? {
        val size = context.contentResolver.query(source, arrayOf(OpenableColumns.SIZE), null, null, null)?.use {
            if (it.moveToFirst() && !it.isNull(0)) it.getLong(0) else null
        } ?: 0L
        val target = cardRoot(context, mod.id)
        val staging = File(target.parentFile, "${mod.id}.importing")
        staging.deleteRecursively()
        staging.mkdirs()
        // The download is barely compressed, so it needs about its own size again.
        if (staging.usableSpace < size + size / 10) {
            staging.deleteRecursively()
            return T("not enough free space: it needs about %s").format("%.1f GB".format((size + size / 10) / 1e9))
        }
        val error = try {
            val input = context.contentResolver.openInputStream(source)
            if (input == null) "couldn't open the picked file" else input.use { unpack(it, mod, staging, progress) }
        } catch (e: Exception) {
            e.message ?: "unknown error"
        }
        if (error != null) {
            staging.deleteRecursively()
            return error
        }
        target.deleteRecursively()
        if (!staging.renameTo(target)) {
            staging.deleteRecursively()
            return "couldn't store the mod's files"
        }
        return null
    }

    private fun unpack(input: InputStream, mod: ModGame, staging: File, progress: (Long) -> Unit): String? {
        val root = staging.canonicalPath + File.separator
        val buffer = ByteArray(1 shl 20)
        var copied = 0L
        var code = false
        var xml = false
        ZipInputStream(input.buffered(1 shl 20)).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                if (entry.isDirectory) continue
                val relative = relativePath(entry.name.replace('\\', '/'), mod) ?: continue
                val file = File(staging, relative)
                if (!file.canonicalPath.startsWith(root)) return "the .zip has unsafe file names in it"
                file.parentFile?.mkdirs()
                val digest = if (relative == "${mod.folder}/Binaries/Code.pul") MessageDigest.getInstance("SHA-256") else null
                file.outputStream().use { out ->
                    while (true) {
                        val n = zip.read(buffer)
                        if (n < 0) break
                        out.write(buffer, 0, n)
                        digest?.update(buffer, 0, n)
                        copied += n
                        progress(copied)
                    }
                }
                if (digest != null) {
                    if (digest.digest().joinToString("") { "%02x".format(it) } != mod.codeSha256) {
                        return T("this is another release of %s. Your mod pack was made for %s").format(mod.name, mod.release)
                    }
                    code = true
                }
                xml = xml || relative == "riivolution/${mod.xml}"
            }
        }
        return if (code && xml) null else T("that isn't the %s download (the .zip from the mod's own page)").format(mod.name)
    }

    /** Where a file of the download goes, or null for one the game does not need. */
    internal fun relativePath(entry: String, mod: ModGame): String? {
        if (entry == "riivolution/${mod.xml}" || entry.endsWith("/riivolution/${mod.xml}")) return "riivolution/${mod.xml}"
        val at = if (entry.startsWith("${mod.folder}/")) 0 else entry.indexOf("/${mod.folder}/") + 1
        return if (at == 0 && !entry.startsWith("${mod.folder}/")) null else entry.substring(at)
    }
}
