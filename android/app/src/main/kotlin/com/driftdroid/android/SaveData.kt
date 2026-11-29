package com.driftdroid.android

import android.app.Activity
import android.content.Intent
import android.net.Uri
import com.driftdroid.android.ui.DriftSheet
import java.io.File
import java.io.InputStream
import java.nio.ByteBuffer
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors
import java.util.zip.CRC32

/**
 * Import and export of the game's save file, rksys.dat (GitHub issue #14: bring a profile over
 * from a Wii NAND backup or Dolphin, and take it back out again).
 *
 * Mario Kart Wii keeps its save in the emulated NAND. Retro Rewind is launched with a Riivolution
 * <savegame> redirect, so it has its own copy under riivolution/save/RetroWFC/RMCP (see
 * nand_fs.cpp's ResolveRiivolutionSaveHostPath); the two are separate saves.
 */
internal object SaveData {
    // The request code says what the open picker is for. Android can kill the app while the picker
    // is up, so nothing held in memory can be relied on when the answer comes back.
    const val REQUEST_CODE_BASE = 0x53560000 // "SV"

    internal data class Request(val import: Boolean, val game: Game)

    fun requestCode(import: Boolean, game: Game): Int = REQUEST_CODE_BASE + game.ordinal * 2 + (if (import) 1 else 0)

    /** Null when [code] is not one of this object's pickers. */
    fun decodeRequest(code: Int): Request? {
        val offset = code - REQUEST_CODE_BASE
        if (offset < 0 || offset >= Game.values().size * 2) return null
        return Request(offset % 2 == 1, Game.values()[offset / 2])
    }

    /** rksys.dat is always this size: 0x2BC000 bytes. */
    const val SAVE_BYTES = 0x2BC000
    /** "RKSD" header, then a CRC-32 of the first 0x27FFC bytes stored big-endian at 0x27FFC. */
    private const val CHECKSUM_OFFSET = 0x27FFC

    internal enum class Game(val label: String, val relativePath: String) {
        MarioKartWii("Mario Kart Wii", "WiiCompiled/NAND/title/00010004/524d4350/data/rksys.dat"),
        RetroRewind("Retro Rewind", "WiiCompiled/riivolution/save/RetroWFC/RMCP/rksys.dat"),
    }

    private fun saveFile(activity: Activity, game: Game): File = File(activity.filesDir, game.relativePath)

    fun showDialog(activity: Activity) {
        val sheet = DriftSheet(activity, "Save data", T("Licenses, unlocks and ghosts"))
        sheet.note(
            "Bring in a save (rksys.dat) from a Wii, Dolphin or another device, or copy yours out. " +
                "Mario Kart Wii and Retro Rewind keep separate saves. Importing keeps a backup of the " +
                "current save (rksys.dat.bak).",
        )
        for (game in Game.values()) {
            sheet.section(game.label)
            sheet.action("Export", "Save a copy where you choose") {
                sheet.dismiss()
                launchExport(activity, game)
            }
            sheet.action("Import", "Replace this save with a file") {
                sheet.dismiss()
                launchImport(activity, game)
            }
        }
        sheet.show()
    }

    private fun launchExport(activity: Activity, game: Game) {
        if (!saveFile(activity, game).isFile) {
            showResult(activity, T("No %s save yet - play it once first.").format(game.label))
            return
        }
        val stamp = SimpleDateFormat("yyyy-MM-dd_HHmmss", Locale.US).format(Date())
        val intent = Intent(Intent.ACTION_CREATE_DOCUMENT)
        intent.addCategory(Intent.CATEGORY_OPENABLE)
        intent.type = "application/octet-stream"
        val prefix = if (game == Game.RetroRewind) "RetroRewind" else "MarioKartWii"
        intent.putExtra(Intent.EXTRA_TITLE, "$prefix-rksys-$stamp.dat")
        activity.startActivityForResult(intent, requestCode(false, game))
    }

    private fun launchImport(activity: Activity, game: Game) {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT)
        intent.addCategory(Intent.CATEGORY_OPENABLE)
        intent.type = "*/*"
        activity.startActivityForResult(intent, requestCode(true, game))
    }

    fun onPicked(activity: Activity, request: Request, uri: Uri?) {
        if (uri == null) return
        if (request.import) importFrom(activity, request.game, uri) else exportTo(activity, request.game, uri)
    }

    private fun exportTo(activity: Activity, game: Game, destination: Uri) {
        inBackground(activity, "Export failed: %s") {
            activity.contentResolver.openOutputStream(destination)?.use { output ->
                saveFile(activity, game).inputStream().use { it.copyTo(output) }
            } ?: throw IllegalStateException("couldn't open the chosen destination")
            return@inBackground { showResult(activity, "${game.label} save exported.") }
        }
    }

    private fun importFrom(activity: Activity, game: Game, source: Uri) {
        inBackground(activity, "Import failed: %s") {
            val picked =
                activity.contentResolver.openInputStream(source)?.use { readPicked(it) }
                    ?: throw IllegalStateException("couldn't open the picked file")
            validate(picked)?.let { throw IllegalStateException(it) }
            return@inBackground {
                DriftSheet.confirm(
                    activity,
                    T("Replace the %s save?").format(game.label),
                    T("Your %s save (licenses, unlocks, ghosts) is replaced with the picked file. The current save is kept as rksys.dat.bak.").format(game.label),
                    "Replace",
                    danger = true,
                ) { writeImport(activity, game, picked) }
            }
        }
    }

    private fun writeImport(activity: Activity, game: Game, bytes: ByteArray) {
        inBackground(activity, "Import failed: %s") {
            val dest = saveFile(activity, game)
            dest.parentFile?.mkdirs()
            if (dest.isFile) dest.copyTo(File(dest.parentFile, "rksys.dat.bak"), overwrite = true)
            val temporary = File(dest.parentFile, "rksys.dat.importing")
            temporary.writeBytes(bytes)
            if (!temporary.renameTo(dest)) {
                temporary.delete()
                throw IllegalStateException("couldn't replace the save file")
            }
            return@inBackground { showResult(activity, "${game.label} save imported.") }
        }
    }

    // One file job at a time, off the UI thread: the picked file can come from a slow cloud app.
    private val worker = Executors.newSingleThreadExecutor { r -> Thread(r, "save-data").apply { isDaemon = true } }

    /** Runs [work] on the worker, then what it returns (or the failure message) on the UI thread. */
    private fun inBackground(activity: Activity, failure: String, work: () -> (() -> Unit)) {
        worker.execute {
            val then =
                try {
                    work()
                } catch (e: Exception) {
                    { showResult(activity, T(failure).format(e.message ?: "unknown error")) }
                }
            activity.runOnUiThread { if (!activity.isFinishing && !activity.isDestroyed) then() }
        }
    }

    /** Reads the picked file, but never more than one byte past a save: enough to know it is too
     * big without loading it. */
    fun readPicked(input: InputStream): ByteArray {
        val buffer = ByteArray(SAVE_BYTES + 1)
        var total = 0
        while (total < buffer.size) {
            val n = input.read(buffer, total, buffer.size - total)
            if (n < 0) break
            total += n
        }
        return buffer.copyOf(total)
    }

    /** Null when [bytes] is a real Mario Kart Wii save, otherwise what is wrong with it. */
    internal fun validate(bytes: ByteArray): String? {
        if (bytes.size > SAVE_BYTES) {
            return "that isn't a Mario Kart Wii save (rksys.dat is $SAVE_BYTES bytes, this file is bigger)"
        }
        if (bytes.size != SAVE_BYTES) {
            return "that isn't a Mario Kart Wii save (rksys.dat is $SAVE_BYTES bytes, this file is ${bytes.size})"
        }
        if (String(bytes, 0, 4, Charsets.US_ASCII) != "RKSD") {
            return "that isn't a Mario Kart Wii save (no RKSD header)"
        }
        val crc = CRC32()
        crc.update(bytes, 0, CHECKSUM_OFFSET)
        val stored = ByteBuffer.wrap(bytes, CHECKSUM_OFFSET, 4).int.toLong() and 0xFFFFFFFFL
        if (crc.value != stored) {
            return "the save is damaged (its checksum doesn't match)"
        }
        return null
    }

    private fun showResult(activity: Activity, text: String) {
        DriftSheet.message(activity, "Save data", text)
    }
}
